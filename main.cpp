#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <type_traits>
#include <utility>
#include <atomic>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#if defined(__linux__)
#include <sys/mman.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#pragma comment(lib, "advapi32.lib")
#endif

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

struct HugeBuffer {
    uint64_t* data = nullptr;
    size_t page_bytes = 4096;
    bool large_pages = false;
};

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

HugeBuffer alloc_huge_array(size_t count, bool allow_large_pages) {
    HugeBuffer buf{};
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
                buf.data = static_cast<uint64_t*>(ptr);
                buf.page_bytes = static_cast<size_t>(large_min);
                buf.large_pages = true;
                std::printf("Page size: %zu KiB (Windows MEM_LARGE_PAGES)\n",
                            buf.page_bytes / 1024);
                return buf;
            }
            std::printf("Large-page VirtualAlloc failed (Win32 error %lu); falling back to 4 KiB.\n",
                        static_cast<unsigned long>(GetLastError()));
        } else {
            std::printf("SeLockMemoryPrivilege unavailable (Win32 error %lu); falling back to 4 KiB.\n",
                        static_cast<unsigned long>(priv_err));
        }
    }

    void* ptr = VirtualAlloc(nullptr, raw_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    buf.data = static_cast<uint64_t*>(ptr);
    buf.page_bytes = 4096;
    buf.large_pages = false;
    std::printf("Page size: 4 KiB (Windows standard VirtualAlloc%s)\n",
                allow_large_pages ? " fallback" : ", forced via --4k");
    return buf;

#elif defined(__linux__)
    constexpr size_t align = 2ULL * 1024 * 1024;
    size_t alloc_bytes = ((raw_bytes + align - 1) / align) * align;
    void* ptr = nullptr;
    if (posix_memalign(&ptr, align, alloc_bytes) != 0) return buf;

    if (allow_large_pages) {
        if (madvise(ptr, alloc_bytes, MADV_HUGEPAGE) != 0) std::perror("madvise(MADV_HUGEPAGE)");
        buf.page_bytes = align;
        buf.large_pages = true;
        std::printf("Page size: 2048 KiB (Linux MADV_HUGEPAGE hint)\n");
    } else {
        if (madvise(ptr, alloc_bytes, MADV_NOHUGEPAGE) != 0) std::perror("madvise(MADV_NOHUGEPAGE)");
        buf.page_bytes = 4096;
        buf.large_pages = false;
        std::printf("Page size: 4 KiB (Linux MADV_NOHUGEPAGE, forced via --4k)\n");
    }
    buf.data = static_cast<uint64_t*>(ptr);
    return buf;

#else
    constexpr size_t align = 2ULL * 1024 * 1024;
    size_t alloc_bytes = ((raw_bytes + align - 1) / align) * align;
    buf.data = static_cast<uint64_t*>(std::aligned_alloc(align, alloc_bytes));
    buf.page_bytes = 4096;
    std::printf("Page size: OS default\n");
    return buf;
#endif
}

void free_huge_array(HugeBuffer& buf) {
    if (!buf.data) return;
#if defined(_WIN32)
    VirtualFree(buf.data, 0, MEM_RELEASE);
#else
    std::free(buf.data);
#endif
    buf.data = nullptr;
}

// Report what the kernel actually backed the array with (MADV_HUGEPAGE is only a hint).
void report_huge_backing() {
#if defined(__linux__)
    if (std::FILE* f = std::fopen("/proc/self/smaps_rollup", "r")) {
        char line[256];
        unsigned long kb = 0;
        while (std::fgets(line, sizeof line, f)) {
            if (std::sscanf(line, "AnonHugePages: %lu kB", &kb) == 1) {
                std::printf("Huge-page backing in use: %lu MiB\n", kb / 1024);
            }
        }
        std::fclose(f);
    }
#endif
}

// Sattolo's algorithm: single Hamiltonian cycle of length `count`.
void init_sattolo_cycle(uint64_t* a, size_t count, uint64_t seed) {
    for (size_t i = 0; i < count; ++i) a[i] = i;
    std::mt19937_64 rng(seed);
    for (size_t i = count; i > 1; --i) {
        size_t j = rng() % (i - 1);
        std::swap(a[i - 1], a[j]);
    }
}

#if defined(__clang__)
#define CLANG_UNROLL _Pragma("clang loop unroll(full)")
#else
#define CLANG_UNROLL
#endif

// 1. Lemire's baseline: `Lanes` independent serial pointer chases (fold-unrolled to block MSVC loop interchange).
template <size_t Lanes>
double measure_lemire(const uint64_t* __restrict a,
                      size_t count,
                      uint64_t total_loads,
                      uint64_t seed,
                      uint64_t& sink) {
    std::array<uint64_t, Lanes> idx{};
    std::mt19937_64 rng(12345 + Lanes + seed * 1000003);
    for (size_t c = 0; c < Lanes; ++c) idx[c] = rng() % count;

    uint64_t steps = total_loads / Lanes;
    auto t0 = std::chrono::steady_clock::now();


#if 1
    //defined(_MSC_VER) && !defined(__clang__)

#if 1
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
#else
    // MSVC measured slower with the volatile version below, so it keeps the original loop.
    [&]<size_t... Is>(std::index_sequence<Is...>) {
        for (uint64_t s = 0; s < steps; ++s) {
            ((idx[Is] = a[idx[Is]]), ...);
        }
    }(std::make_index_sequence<Lanes>{});
#endif

#else
    // Past ~12 lanes the pointers cannot all stay in registers. GCC then stores many of them twice
    // (array slot plus its own spill slot), which costs throughput. volatile forces exactly one
    // load and one store per lane, so every compiler runs the same loop.
    using Slot = std::conditional_t<(Lanes > 12), volatile uint64_t, uint64_t>;
    Slot* p = idx.data();
    auto step = [a](Slot& x) { x = a[x]; };
    [&]<size_t... Is>(std::index_sequence<Is...>) {
        for (uint64_t s = 0; s < steps; ++s) {
            (step(p[Is]), ...);
        }
    }(std::make_index_sequence<Lanes>{});
#endif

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
double measure_fanout(const uint64_t* __restrict a,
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
#if defined(__SSE2__) || defined(_M_X64)
    // Explicitly offload sink loads/XORs to the FP/Vector pipe
    // so the Integer Scheduler stays free for address generation.
    __m128i acc_v = _mm_setzero_si128();
#else
    uint64_t acc = 0;
#endif

    for (uint64_t s = 0; s < steps; ++s) {
        CLANG_UNROLL
        for (size_t c = 0; c < Chains; ++c) {
            uint64_t base = idx[c] & mask;
            uint64_t next = idx[c] = a[idx[c]];
            if constexpr (PrefetchPair) prefetch_line(&a[next ^ 8]);
            for (size_t i = 0; i < Width; ++i) {
                uint64_t target = a[base + i];
#if defined(__SSE2__) || defined(_M_X64)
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

#if defined(__SSE2__) || defined(_M_X64)
    uint64_t acc = static_cast<uint64_t>(_mm_cvtsi128_si64(acc_v));
    for (size_t c = 0; c < Chains; ++c) acc ^= idx[c];
    sink ^= acc;
#else
    for (size_t c = 0; c < Chains; ++c) acc ^= idx[c];
    sink ^= acc;
#endif

    double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    return ns / static_cast<double>(steps * Chains * Width);
}

// Each repeat uses fresh starting points so no run replays lines a previous one left in L3.
constexpr int kReps = 11;

struct Stats {
    double median;
    double min;
};

template <typename F>
Stats repeat(F&& f) {
    std::array<double, kReps> t{};
    for (int r = 0; r < kReps; ++r) t[r] = f(static_cast<uint64_t>(r));
    std::sort(t.begin(), t.end());
    return {t[kReps / 2], t[0]};
}

struct MlpSample {
    size_t lanes;
    double median_ns;
    double min_ns;
};

static double middle_of_3(double a, double b, double c) {
    return std::max(std::min(a, b), std::min(std::max(a, b), c));
}

static double fit_hinge_sparse(const std::vector<MlpSample>& s, double t1_ns) {
    if (s.empty() || t1_ns <= 0.0) return 0.0;

    size_t max_x = s.back().lanes;
    double best_k = 1.0;
    double best_err = 1e300;

    for (size_t k10 = 10; k10 <= max_x * 10; ++k10) {
        double k = k10 * 0.1;
        double err = 0.0;
        for (const auto& pt : s) {
            double actual = t1_ns / pt.median_ns;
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

static void print_mlp_summary(const char* name,
                              const std::vector<MlpSample>& s,
                              double t1_ns) {
    if (s.size() < 3 || t1_ns <= 0.0) return;

    double floor_ns = s[0].median_ns;
    for (size_t i = 2; i < s.size(); ++i) {
        floor_ns = std::min(floor_ns,
            middle_of_3(s[i - 2].median_ns, s[i - 1].median_ns, s[i].median_ns));
    }

    double max_x      = static_cast<double>(s.back().lanes);
    double median_est = t1_ns / floor_ns;
    double hinge_est  = fit_hinge_sparse(s, t1_ns);

    std::printf("%-24s | Hinge: %s%5.1f | 3-pt floor: %s%5.1f (%.2f ns/load)\n",
                name,
                (max_x >= 1.5 * hinge_est  ? "About " : "At least "), hinge_est,
                (max_x >= 1.5 * median_est ? "About " : "At least "), median_est,
                floor_ns);
}


template <size_t Lanes>
void run_lemire(const uint64_t* a, size_t count, uint64_t total_loads, uint64_t& sink, std::vector<MlpSample> &samples) {
    Stats s = repeat([&](uint64_t seed) {
        return measure_lemire<Lanes>(a, count, total_loads, seed, sink);
    });
    samples.push_back({Lanes, s.median, s.min});
    std::printf("Lemire  lanes=%3zu                     -> %6.2f ns/load  (min %6.2f)\n",
                Lanes, s.median, s.min);
}

template <size_t Chains, size_t Width, bool PrefetchPair = false>
void run_fanout(const uint64_t* a, size_t count, uint64_t total_loads, uint64_t& sink, std::vector<MlpSample> &samples) {
    Stats s = repeat([&](uint64_t seed) {
        return measure_fanout<Chains, Width, PrefetchPair>(a, count, total_loads, seed, sink);
    });
    samples.push_back({Chains * Width, s.median, s.min});
    std::printf("Fanout  chains=%2zu  width=%2zu (%3zu) %s  -> %6.2f ns/load  (min %6.2f)\n",
                Chains, Width, Chains * Width, PrefetchPair ? "pf" : "  ", s.median, s.min);
}

// Print what this binary really is, so results cannot be attributed to the wrong profile.
void print_build_info() {
#if defined(__clang__)
    std::printf("Compiler: Clang %d.%d", __clang_major__, __clang_minor__);
#elif defined(_MSC_VER)
    std::printf("Compiler: MSVC %d", _MSC_VER);
#elif defined(__GNUC__)
    std::printf("Compiler: GCC %d.%d", __GNUC__, __GNUC_MINOR__);
#else
    std::printf("Compiler: unknown");
#endif
#if defined(__AVX512F__)
    std::printf(" | AVX-512");
#elif defined(__AVX2__)
    std::printf(" | AVX2");
#else
    std::printf(" | baseline SIMD");
#endif
#if defined(NDEBUG)
    std::printf(" | Release\n");
#else
    std::printf(" | NOT A RELEASE BUILD, ignore these timings\n");
#endif
}


// Runs every lane count: 1, 2, 3 ... up to N.
template <size_t... Is>
void sweep_lanes(std::index_sequence<Is...>, const uint64_t* a, size_t count,
                 uint64_t total_loads, uint64_t& sink, std::vector<MlpSample> &samples) {
    (run_lemire<Is + 1>(a, count, total_loads, sink, samples), ...);
}

int main(int argc, char** argv) {
    print_build_info();
    bool allow_large_pages = true;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--4k") == 0) {
            allow_large_pages = false;
        }
    }

    // 1 GiB array (128M uint64_t elements) — blows past desktop L3 / X3D cache.
    constexpr size_t count = 1ULL << 27;
    constexpr uint64_t total_loads = 4'000'000;

    HugeBuffer buf = alloc_huge_array(count, allow_large_pages);
    if (!buf.data) {
        std::fprintf(stderr, "Allocation failed\n");
        return 1;
    }

    uint64_t* a = buf.data;
    std::printf("Initializing 1 GiB Sattolo cycle...\n");
    init_sattolo_cycle(a, count, 42);  // also serves as warmup
    report_huge_backing();
    std::printf("Median of %d runs per config\n", kReps);

    uint64_t sink = 0;

    std::vector<MlpSample> lemire_samples;
    std::vector<MlpSample> w8_samples;
    std::vector<MlpSample> w4_samples;
    std::vector<MlpSample> w16_samples;
    std::vector<MlpSample> w16_pf_samples;

    std::printf("\n--- Lemire Baseline (1D lane sweep) ---\n");
    sweep_lanes(std::make_index_sequence<128>{}, a, count, total_loads, sink, lemire_samples);
/*
    run_lemire<1>(a, count, total_loads, sink, lemire_samples);
    run_lemire<8>(a, count, total_loads, sink, lemire_samples);
    run_lemire<16>(a, count, total_loads, sink, lemire_samples);
    run_lemire<24>(a, count, total_loads, sink, lemire_samples);
    run_lemire<32>(a, count, total_loads, sink, lemire_samples);
    run_lemire<48>(a, count, total_loads, sink, lemire_samples);
    run_lemire<64>(a, count, total_loads, sink, lemire_samples);
    run_lemire<96>(a, count, total_loads, sink, lemire_samples);
    run_lemire<128>(a, count, total_loads, sink, lemire_samples);
*/

    std::printf("\n--- Block Fan-Out: width=8 (64B / 1 line per chain) ---\n");
    run_fanout<1, 8>(a, count, total_loads, sink, w8_samples);   //   8 in flight
    run_fanout<2, 8>(a, count, total_loads, sink, w8_samples);   //  16 in flight
    run_fanout<4, 8>(a, count, total_loads, sink, w8_samples);   //  32 in flight
    run_fanout<6, 8>(a, count, total_loads, sink, w8_samples);   //  48 in flight
    run_fanout<8, 8>(a, count, total_loads, sink, w8_samples);   //  64 in flight
    run_fanout<12, 8>(a, count, total_loads, sink, w8_samples);  //  96 in flight
    run_fanout<16, 8>(a, count, total_loads, sink, w8_samples);  // 128 in flight

    std::printf("\n--- Block Fan-Out: width=4 (32B / half-line, higher GPR pressure) ---\n");
    run_fanout<2, 4>(a, count, total_loads, sink, w4_samples);   //   8 in flight
    run_fanout<4, 4>(a, count, total_loads, sink, w4_samples);   //  16 in flight
    run_fanout<8, 4>(a, count, total_loads, sink, w4_samples);   //  32 in flight
    run_fanout<12, 4>(a, count, total_loads, sink, w4_samples);  //  48 in flight (width=4)
    run_fanout<16, 4>(a, count, total_loads, sink, w4_samples);  //  64 in flight
    run_fanout<24, 4>(a, count, total_loads, sink, w4_samples);  //  96 in flight
    run_fanout<32, 4>(a, count, total_loads, sink, w4_samples);  // 128 in flight

    std::printf("\n--- Block Fan-Out: width=16 (128B / 2x 64B lines or 1x 128B line) ---\n");
    run_fanout<1, 16>(a, count, total_loads, sink, w16_samples);  //  16 in flight
    run_fanout<2, 16>(a, count, total_loads, sink, w16_samples);  //  32 in flight
    run_fanout<3, 16>(a, count, total_loads, sink, w16_samples);  //  48 in flight (width=16)
    run_fanout<4, 16>(a, count, total_loads, sink, w16_samples);  //  64 in flight
    run_fanout<6, 16>(a, count, total_loads, sink, w16_samples);  //  96 in flight
    run_fanout<8, 16>(a, count, total_loads, sink, w16_samples);  // 128 in flight

    std::printf("\n--- Same, prefetching the second 64B line ---\n");
    run_fanout<1, 16, true>(a, count, total_loads, sink, w16_pf_samples);
    run_fanout<2, 16, true>(a, count, total_loads, sink, w16_pf_samples);
    run_fanout<3, 16, true>(a, count, total_loads, sink, w16_pf_samples);   // 48 in flight (width=16 pf)
    run_fanout<4, 16, true>(a, count, total_loads, sink, w16_pf_samples);
    run_fanout<6, 16, true>(a, count, total_loads, sink, w16_pf_samples);
    run_fanout<8, 16, true>(a, count, total_loads, sink, w16_pf_samples);

    std::printf("\n--- Sample Summary ---\n");


    double t1 = lemire_samples.front().median_ns;
    print_mlp_summary("Lemire 1D",         lemire_samples, t1);
    print_mlp_summary("Fanout w=8",        w8_samples,     t1);
    print_mlp_summary("Fanout w=4",        w4_samples,     t1);
    print_mlp_summary("Fanout w=16",       w16_samples,    t1);
    print_mlp_summary("Fanout w=16 + pf",  w16_pf_samples, t1);



    std::printf("\n(sink=%llu)\n", static_cast<unsigned long long>(sink));
    free_huge_array(buf);
    return 0;
}