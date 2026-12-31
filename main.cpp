// Guard before any Windows headers
#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
    #if defined(_MSC_VER)
        #pragma comment(lib, "advapi32.lib")
    #endif
#else
    #include <sys/mman.h>
    #include <unistd.h>
#endif

// Standard C++ / C headers
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

// Architecture / intrinsics
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    #include <intrin.h>
#elif defined(__x86_64__) || defined(__i386__)
    #include <cpuid.h>
    #include <immintrin.h>
#endif

// Turns on the vector-register XORs in measure_fanout. Without this line everything still
// compiles and gives the same sink, but fan-out runs 10-25% slower on Zen 5.
#if defined(__x86_64__) || defined(_M_X64)
    #define MLP_SSE2 1
#endif

#include "mlp_report.h"

static inline void prefetch_line(const void* p) {
#if defined(_MSC_VER) && !defined(__clang__)
#if defined(_M_X64) || defined(_M_IX86)
    _mm_prefetch(static_cast<const char*>(p), _MM_HINT_T0);
#else
    __prefetch(p);
#endif
#else
    __builtin_prefetch(p);
#endif
}

#if defined(_WIN32)
static bool enable_lock_memory_privilege(DWORD& out_err) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY,
                          &token)) {
        out_err = GetLastError();
        return false;
    }

    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    if (!LookupPrivilegeValueA(nullptr, "SeLockMemoryPrivilege", &tp.Privileges[0].Luid)) {
        out_err = GetLastError();
        CloseHandle(token);
        return false;
    }

    AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr);
    out_err = GetLastError();
    CloseHandle(token);
    return out_err == ERROR_SUCCESS;
}
#endif

#if defined(__linux__)
// Size of one large page in bytes, or 0 if this kernel has none. Usually 2 MiB, but 32 MiB on
// ARM systems with 16 KiB pages, such as a Raspberry Pi 5.
static size_t linux_large_page_bytes() {
    size_t bytes = 0;
    if (std::FILE* f = std::fopen("/sys/kernel/mm/transparent_hugepage/hpage_pmd_size", "r")) {
        if (std::fscanf(f, "%zu", &bytes) != 1) bytes = 0;
        std::fclose(f);
    }
    return bytes;
}
#endif

static uint64_t* alloc_huge_array(size_t count, bool allow_large_pages, std::string& page_info) {
    size_t raw_bytes = count * sizeof(uint64_t);

#if defined(_WIN32)
    if (allow_large_pages) {
        SIZE_T large_min = GetLargePageMinimum();
        DWORD priv_err = ERROR_SUCCESS;
        if (large_min > 0 && enable_lock_memory_privilege(priv_err)) {
            size_t alloc_bytes = ((raw_bytes + large_min - 1) / large_min) * large_min;
            void* ptr = VirtualAlloc(nullptr,
                                     alloc_bytes,
                                     MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES,
                                     PAGE_READWRITE);
            if (ptr) {
                page_info = std::to_string(static_cast<size_t>(large_min) / 1024) +
                            " KiB (Windows MEM_LARGE_PAGES)";
                std::printf("Page size: %s\n", page_info.c_str());
                return static_cast<uint64_t*>(ptr);
            }
            std::printf("Large-page VirtualAlloc failed (Win32 error %lu); falling back to 4 KiB.\n",
                        static_cast<unsigned long>(GetLastError()));
        } else {
            std::printf("SeLockMemoryPrivilege unavailable (Win32 error %lu); falling back to 4 KiB.\n",
                        static_cast<unsigned long>(priv_err));
        }
    }

    void* ptr = VirtualAlloc(nullptr, raw_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    page_info = allow_large_pages
        ? "4 KiB (Windows standard VirtualAlloc fallback)"
        : "4 KiB (Windows standard VirtualAlloc, forced via --4k)";
    std::printf("Page size: %s\n", page_info.c_str());
    return static_cast<uint64_t*>(ptr);

#elif defined(__linux__)
    const size_t small_page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    const size_t large_page = linux_large_page_bytes();
    const size_t align = std::max<size_t>(2ULL * 1024 * 1024, large_page);
    size_t alloc_bytes = ((raw_bytes + align - 1) / align) * align;
    void* ptr = nullptr;
    if (posix_memalign(&ptr, align, alloc_bytes) != 0) return nullptr;

    if (large_page == 0) {
        std::printf("This kernel has no large pages.\n");
    } else if (allow_large_pages) {
        if (madvise(ptr, alloc_bytes, MADV_HUGEPAGE) != 0) std::perror("madvise(MADV_HUGEPAGE)");
    } else {
        if (madvise(ptr, alloc_bytes, MADV_NOHUGEPAGE) != 0) std::perror("madvise(MADV_NOHUGEPAGE)");
    }

    // Large pages are only a request. check_large_pages() corrects this once the array is filled.
    page_info = std::to_string(small_page / 1024) + " KiB (Linux)";
    return static_cast<uint64_t*>(ptr);

#else
    constexpr size_t align = 2ULL * 1024 * 1024;
    size_t alloc_bytes = ((raw_bytes + align - 1) / align) * align;
    page_info = "OS default";
    std::printf("Page size: %s\n", page_info.c_str());
    return static_cast<uint64_t*>(std::aligned_alloc(align, alloc_bytes));
#endif
}

static void free_huge_array(uint64_t* ptr) {
    if (!ptr) return;
#if defined(_WIN32)
    VirtualFree(ptr, 0, MEM_RELEASE);
#else
    std::free(ptr);
#endif
}

// Call after the array is filled. Names the run by the pages it got, not the ones it asked for.
static void check_large_pages(size_t count, std::string& page_info) {
#if defined(__linux__)
    unsigned long large_kb = 0;
    if (std::FILE* f = std::fopen("/proc/self/smaps_rollup", "r")) {
        char line[256];
        while (std::fgets(line, sizeof line, f)) {
            if (std::sscanf(line, "AnonHugePages: %lu kB", &large_kb) == 1) break;
        }
        std::fclose(f);
    }

    const size_t array_kb = count * sizeof(uint64_t) / 1024;
    if (large_kb >= array_kb / 10 * 9) {
        page_info = std::to_string(linux_large_page_bytes() / 1024) + " KiB (Linux large pages)";
    }
    std::printf("Page size: %s, large pages in use: %lu of %zu MiB\n",
                page_info.c_str(), large_kb / 1024, array_kb / 1024);
#else
    (void)count;
    (void)page_info;
#endif
}

// Sattolo's algorithm: single Hamiltonian cycle of length `count`.
static void init_sattolo_cycle(uint64_t* a, size_t count, uint64_t seed) {
    for (size_t i = 0; i < count; ++i) a[i] = i;
    std::mt19937_64 rng(seed);
    for (size_t i = count; i > 1; --i) {
        size_t j = rng() % (i - 1);
        std::swap(a[i - 1], a[j]);
    }
}

// 1. Lemire's baseline: `Lanes` independent serial pointer chases.
template <size_t Lanes>
static double measure_lemire(const uint64_t* __restrict a,
                             size_t count,
                             uint64_t total_loads,
                             uint64_t seed,
                             uint64_t& sink) {
    std::array<uint64_t, Lanes> idx{};
    std::mt19937_64 rng(12345 + Lanes + seed * 1000003);
    for (size_t c = 0; c < Lanes; ++c) idx[c] = rng() % count;

    uint64_t steps = total_loads / Lanes;
    auto t0 = std::chrono::steady_clock::now();

    // volatile: exactly one load and one store of the pointer per lane.
    volatile uint64_t* p = idx.data();
    for (uint64_t s = 0; s < steps; ++s) {
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC unroll 8
#endif
        for (size_t c = 0; c < Lanes; ++c)
            p[c] = a[p[c]];
        // Compiler only: stops GCC from running a lane two steps in a row.
        std::atomic_signal_fence(std::memory_order_seq_cst);
    }

    auto t1 = std::chrono::steady_clock::now();

    uint64_t acc = 0;
    for (size_t c = 0; c < Lanes; ++c) acc ^= idx[c];
    sink ^= acc;

    double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    return ns / static_cast<double>(steps * Lanes);
}

// 2. Block fan-out: `Chains` live pointers, each fanning out `Width` random misses per cache line.
// PrefetchPair (Width 16 only) fetches the other 64B half of the next 128B block early, so its
// back-half loads are not stuck waiting a full extra miss latency.
template <size_t Chains, size_t Width, bool PrefetchPair = false>
static double measure_fanout(const uint64_t* __restrict a,
                             size_t count,
                             uint64_t total_loads,
                             uint64_t seed,
                             uint64_t& sink) {
    static_assert(Width >= 1 && (Width & (Width - 1)) == 0, "Width must be a power of 2");
    static_assert(!PrefetchPair || Width == 16, "PrefetchPair is for Width == 16");
    constexpr uint64_t mask = ~(uint64_t{Width} - 1ULL);

    std::array<uint64_t, Chains> idx{};
    std::mt19937_64 rng(67890 + Chains * 100 + Width + seed * 1000003);
    for (size_t c = 0; c < Chains; ++c) idx[c] = rng() % count;

    uint64_t steps = total_loads / (Chains * Width);
    auto t0 = std::chrono::steady_clock::now();
#if defined(MLP_SSE2)
    // Keep the missed values and their XORs in vector registers. On Zen 5 this is faster than
    // integer registers (likely because waiting XORs stop crowding the integer scheduler), and
    // it makes every compiler do the same thing.
    __m128i acc_v = _mm_setzero_si128();
#else
    uint64_t acc = 0;
#endif

    for (uint64_t s = 0; s < steps; ++s) {
        for (size_t c = 0; c < Chains; ++c) {
            uint64_t base = idx[c] & mask;
            uint64_t next = idx[c] = a[idx[c]];
            if constexpr (PrefetchPair) prefetch_line(&a[next ^ 8]);
            for (size_t i = 0; i < Width; ++i) {
                uint64_t target = a[base + i];
#if defined(MLP_SSE2)
                acc_v = _mm_xor_si128(
                    acc_v,
                    _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&a[target]))
                );
#else
                acc ^= a[target];
#endif
            }
        }
    }

    auto t1 = std::chrono::steady_clock::now();

#if defined(MLP_SSE2)
    uint64_t acc = static_cast<uint64_t>(_mm_cvtsi128_si64(acc_v));
#endif
    for (size_t c = 0; c < Chains; ++c) acc ^= idx[c];
    sink ^= acc;

    double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    return ns / static_cast<double>(steps * Chains * Width);
}

// Each repeat uses fresh starting points so no run replays lines a previous one left in L3.
constexpr int kReps = 11;

struct Stats {
    double min;
    double median;
};

template <typename F>
static Stats repeat(F&& f) {
    std::array<double, kReps> t{};
    for (int r = 0; r < kReps; ++r) t[r] = f(static_cast<uint64_t>(r));
    std::sort(t.begin(), t.end());
    return {t[0], t[kReps / 2]};
}

// One odd sample out of three neighbors is ignored.
static double middle_of_3(double a, double b, double c) {
    return std::max(std::min(a, b), std::min(std::max(a, b), c));
}

// Best fit of "perfect scaling up to k, then flat". Works on uneven lane counts.
static double fit_hinge_sparse(const std::vector<MlpSample>& s, double t1_ns) {
    if (s.empty() || t1_ns <= 0.0) return 0.0;

    size_t max_x = s.back().lanes;
    double best_k = 1.0;
    double best_err = 1e300;

    for (size_t k10 = 10; k10 <= max_x * 10; ++k10) {
        double k = k10 * 0.1;
        double err = 0.0;
        for (const auto& pt : s) {
            double actual = t1_ns / pt.min_ns;
            double pred   = std::min(static_cast<double>(pt.lanes), k);
            double d      = actual - pred;
            err += d * d;
        }
        if (err < best_err) {
            best_err = err;
            best_k = k;
        }
    }
    return best_k;
}

static MlpSummary print_mlp_summary(const char* name,
                                    const std::vector<MlpSample>& s,
                                    double t1_ns) {
    if (s.size() < 3 || t1_ns <= 0.0) return {name, 0.0, false, 0.0, false, 0.0};

    double floor_ns = middle_of_3(s[0].min_ns, s[1].min_ns, s[2].min_ns);
    for (size_t i = 3; i < s.size(); ++i) {
        floor_ns = std::min(floor_ns,
            middle_of_3(s[i - 2].min_ns, s[i - 1].min_ns, s[i].min_ns));
    }

    double max_x     = static_cast<double>(s.back().lanes);
    double floor_est = t1_ns / floor_ns;
    double hinge_est = fit_hinge_sparse(s, t1_ns);
    bool hinge_about = (max_x >= 1.5 * hinge_est);
    bool floor_about = (max_x >= 1.5 * floor_est);

    std::printf("%-24s | Hinge: %s%5.1f | 3-pt floor: %s%5.1f (%.2f ns/load)\n",
                name,
                hinge_about ? "About " : "At least ", hinge_est,
                floor_about ? "About " : "At least ", floor_est,
                floor_ns);
    return {name, hinge_est, hinge_about, floor_est, floor_about, floor_ns};
}

template <size_t Lanes>
static void run_lemire(const uint64_t* a, size_t count, uint64_t total_loads,
                       uint64_t& sink, std::vector<MlpSample>& samples) {
    Stats s = repeat([&](uint64_t seed) {
        return measure_lemire<Lanes>(a, count, total_loads, seed, sink);
    });
    samples.push_back({Lanes, s.min, s.median});
    std::printf("Lemire  lanes=%3zu                     -> %6.2f ns/load  (median %6.2f)\n",
                Lanes, s.min, s.median);
}

template <size_t Chains, size_t Width, bool PrefetchPair = false>
static void run_fanout(const uint64_t* a, size_t count, uint64_t total_loads,
                       uint64_t& sink, std::vector<MlpSample>& samples) {
    Stats s = repeat([&](uint64_t seed) {
        return measure_fanout<Chains, Width, PrefetchPair>(a, count, total_loads, seed, sink);
    });
    samples.push_back({Chains * Width, s.min, s.median});
    std::printf("Fanout  chains=%2zu  width=%2zu (%3zu) %s  -> %6.2f ns/load  (median %6.2f)\n",
                Chains, Width, Chains * Width, PrefetchPair ? "pf" : "  ", s.min, s.median);
}

static void print_build_info(MlpRunMeta& meta) {
    char comp[64];
#if defined(__clang__)
    std::snprintf(comp, sizeof(comp), "Clang %d.%d", __clang_major__, __clang_minor__);
#elif defined(_MSC_VER)
    std::snprintf(comp, sizeof(comp), "MSVC %d", _MSC_VER);
#elif defined(__GNUC__)
    std::snprintf(comp, sizeof(comp), "GCC %d.%d", __GNUC__, __GNUC_MINOR__);
#else
    std::snprintf(comp, sizeof(comp), "unknown");
#endif
    meta.compiler = comp;

#if defined(__AVX512F__)
    meta.simd = "AVX-512";
#elif defined(__AVX2__)
    meta.simd = "AVX2";
#elif defined(__ARM_NEON) || defined(__aarch64__) || defined(_M_ARM64)
    meta.simd = "NEON";
#else
    meta.simd = "baseline SIMD";
#endif

#if defined(NDEBUG)
    meta.build = "Release";
    std::printf("Compiler: %s | %s | Release\n", meta.compiler.c_str(), meta.simd.c_str());
#else
    meta.build = "Debug";
    std::printf("Compiler: %s | %s | NOT A RELEASE BUILD, ignore these timings\n",
                meta.compiler.c_str(), meta.simd.c_str());
#endif
}

// Runs every lane count: 1, 2, 3 ... up to N.
template <size_t... Is>
static void sweep_lanes(std::index_sequence<Is...>, const uint64_t* a, size_t count,
                        uint64_t total_loads, uint64_t& sink, std::vector<MlpSample>& samples) {
    (run_lemire<Is + 1>(a, count, total_loads, sink, samples), ...);
}

int main(int argc, char** argv) {

    MlpRunMeta meta{};
    meta.cpu  = mlp_detect_cpu_brand();
    meta.reps = kReps;
    print_build_info(meta);

#ifndef MLP_DEFAULT_OUT
#define MLP_DEFAULT_OUT "data/latest_run.js"
#endif

    const char* outdir  = "web";
    const char* runname = "";
    bool allow_large_pages = true;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--4k") == 0) {
            allow_large_pages = false;
        } else if (std::strcmp(argv[i], "--outdir") == 0 && i + 1 < argc) {
            outdir = argv[++i];
        } else if (std::strcmp(argv[i], "--runname") == 0 && i + 1 < argc) {
            runname = argv[++i];
        }
    }

    // 1 GiB array (128M uint64_t elements) — blows past desktop L3 / X3D cache.
    constexpr size_t count = 1ULL << 27;
    constexpr uint64_t total_loads = 4'000'000;

    uint64_t* a = alloc_huge_array(count, allow_large_pages, meta.page_info);
    if (!a) {
        std::fprintf(stderr, "Allocation failed\n");
        return 1;
    }

    std::printf("Initializing 1 GiB Sattolo cycle...\n");
    init_sattolo_cycle(a, count, 42);  // also serves as warmup
    check_large_pages(count, meta.page_info);
    std::printf("Minimum of %d runs per config\n", kReps);

    uint64_t sink = 0;

    std::vector<MlpSample> lemire_samples;
    std::vector<MlpSample> w8_samples;
    std::vector<MlpSample> w4_samples;
    std::vector<MlpSample> w16_samples;
    std::vector<MlpSample> w16_pf_samples;

    std::printf("\n--- Lemire Baseline (1D lane sweep) ---\n");
    sweep_lanes(std::make_index_sequence<128>{}, a, count, total_loads, sink, lemire_samples);

    std::printf("\n--- Block Fan-Out: width=8 (64B / 1 line per chain) ---\n");
    run_fanout<1, 8>(a, count, total_loads, sink, w8_samples);   //   8 offered
    run_fanout<2, 8>(a, count, total_loads, sink, w8_samples);   //  16 offered
    run_fanout<4, 8>(a, count, total_loads, sink, w8_samples);   //  32 offered
    run_fanout<6, 8>(a, count, total_loads, sink, w8_samples);   //  48 offered
    run_fanout<8, 8>(a, count, total_loads, sink, w8_samples);   //  64 offered
    run_fanout<12, 8>(a, count, total_loads, sink, w8_samples);  //  96 offered
    run_fanout<16, 8>(a, count, total_loads, sink, w8_samples);  // 128 offered

    std::printf("\n--- Block Fan-Out: width=4 (32B / half-line, higher GPR pressure) ---\n");
    run_fanout<2, 4>(a, count, total_loads, sink, w4_samples);   //   8 offered
    run_fanout<4, 4>(a, count, total_loads, sink, w4_samples);   //  16 offered
    run_fanout<8, 4>(a, count, total_loads, sink, w4_samples);   //  32 offered
    run_fanout<12, 4>(a, count, total_loads, sink, w4_samples);  //  48 offered
    run_fanout<16, 4>(a, count, total_loads, sink, w4_samples);  //  64 offered
    run_fanout<24, 4>(a, count, total_loads, sink, w4_samples);  //  96 offered
    run_fanout<32, 4>(a, count, total_loads, sink, w4_samples);  // 128 offered

    std::printf("\n--- Block Fan-Out: width=16 (128B / 2x 64B lines or 1x 128B line) ---\n");
    run_fanout<1, 16>(a, count, total_loads, sink, w16_samples);  //  16 offered
    run_fanout<2, 16>(a, count, total_loads, sink, w16_samples);  //  32 offered
    run_fanout<3, 16>(a, count, total_loads, sink, w16_samples);  //  48 offered
    run_fanout<4, 16>(a, count, total_loads, sink, w16_samples);  //  64 offered
    run_fanout<6, 16>(a, count, total_loads, sink, w16_samples);  //  96 offered
    run_fanout<8, 16>(a, count, total_loads, sink, w16_samples);  // 128 offered

    std::printf("\n--- Same, prefetching the second 64B line ---\n");
    run_fanout<1, 16, true>(a, count, total_loads, sink, w16_pf_samples);
    run_fanout<2, 16, true>(a, count, total_loads, sink, w16_pf_samples);
    run_fanout<3, 16, true>(a, count, total_loads, sink, w16_pf_samples);
    run_fanout<4, 16, true>(a, count, total_loads, sink, w16_pf_samples);
    run_fanout<6, 16, true>(a, count, total_loads, sink, w16_pf_samples);
    run_fanout<8, 16, true>(a, count, total_loads, sink, w16_pf_samples);

    // Every in-flight number is divided from the 1-lane time, and it has no neighbors to check it.
    // Measure it again at the far end of the run and keep the faster one.
    std::printf("\n--- One lane, second look ---\n");
    std::vector<MlpSample> second_look;
    run_lemire<1>(a, count, total_loads, sink, second_look);

    const double first_ns  = lemire_samples.front().min_ns;
    const double second_ns = second_look.front().min_ns;
    if (second_ns < first_ns) lemire_samples.front() = second_look.front();
    if (std::max(first_ns, second_ns) > 1.03 * std::min(first_ns, second_ns)) {
        std::printf("The two differ by more than 3%%. Something else may be using this machine.\n");
    }

    std::printf("\n--- Sample Summary ---\n");
    double t1 = lemire_samples.front().min_ns;
    meta.t1_ns = t1;

    std::vector<MlpSummary> summary_rows = {
        print_mlp_summary("Lemire 1D",        lemire_samples, t1),
        print_mlp_summary("Fanout w=8",       w8_samples,     t1),
        print_mlp_summary("Fanout w=4",       w4_samples,     t1),
        print_mlp_summary("Fanout w=16",      w16_samples,    t1),
        print_mlp_summary("Fanout w=16 + pf", w16_pf_samples, t1),
    };

    std::vector<MlpSeriesRef> series = {
        {"Lemire 1D",        &lemire_samples},
        {"Fanout w=8",       &w8_samples},
        {"Fanout w=4",       &w4_samples},
        {"Fanout w=16",      &w16_samples},
        {"Fanout w=16 + pf", &w16_pf_samples},
    };

    std::string slug;
    if (write_mlp_run(outdir, runname, meta, summary_rows, series, &slug)) {
        std::printf("\nWrote %s/%s.js and %s/%s.html\n",
                    outdir, slug.c_str(), outdir, slug.c_str());
    }

    std::printf("\n(sink=%llu)\n", static_cast<unsigned long long>(sink));

    free_huge_array(a);
    return 0;
}