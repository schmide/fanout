#pragma once

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#elif defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif

struct MlpSample {
    size_t lanes;
    double min_ns;
    double median_ns;
};

struct MlpSummary {
    std::string name;
    double hinge_est;
    bool hinge_about;
    double floor_est;
    bool floor_about;
    double floor_ns;
};

struct MlpSeriesRef {
    std::string_view name;
    const std::vector<MlpSample>* samples;
};

struct MlpRunMeta {
    std::string cpu;
    std::string compiler;
    std::string simd;
    std::string build;
    std::string page_info;
    int reps;
    double t1_ns;
};

static inline std::string mlp_utc_timestamp() {
    std::time_t now = std::time(nullptr);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return buf;
}

static inline std::string mlp_detect_cpu_brand() {
#if (defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))) || defined(__x86_64__) || defined(__i386__)
    char brand[49] = {};
    unsigned int regs[4] = {};

#if defined(_MSC_VER)
    __cpuid(reinterpret_cast<int*>(regs), 0x80000000);
#else
    __get_cpuid(0x80000000, &regs[0], &regs[1], &regs[2], &regs[3]);
#endif
    if (regs[0] >= 0x80000004u) {
        for (unsigned int i = 0; i < 3; ++i) {
#if defined(_MSC_VER)
            __cpuid(reinterpret_cast<int*>(regs), 0x80000002u + i);
#else
            __get_cpuid(0x80000002u + i, &regs[0], &regs[1], &regs[2], &regs[3]);
#endif
            std::memcpy(brand + i * 16, regs, 16);
        }
        std::string s(brand);
        auto first = s.find_first_not_of(" \t");
        auto last  = s.find_last_not_of(" \t");
        if (first != std::string::npos) return s.substr(first, last - first + 1);
    }
#elif defined(__linux__)
    std::ifstream f("/proc/cpuinfo");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("model name", 0) == 0 || line.rfind("Model", 0) == 0) {
            auto colon = line.find(':');
            if (colon != std::string::npos) {
                std::string val = line.substr(colon + 1);
                auto first = val.find_first_not_of(" \t");
                if (first != std::string::npos) return val.substr(first);
            }
        }
    }
#endif
    return "unknown";
}

// Lowercases, maps separators to '_', strips unsafe chars, collapses '_',
// truncates to max_len, and trims any leading/trailing '_' or '-'.
static inline std::string mlp_sanitize_token(std::string_view in, size_t max_len = 32) {
    std::string out;
    out.reserve(std::min(in.size(), max_len));
    bool prev_sep = true;

    for (char ch : in) {
        unsigned char uc = static_cast<unsigned char>(ch);
        if (std::isalnum(uc)) {
            out.push_back(static_cast<char>(std::tolower(uc)));
            prev_sep = false;
        } else if (ch == '-' && !prev_sep) {
            out.push_back('-');
            prev_sep = true;
        } else if (ch == ' ' || ch == '_' || ch == '.' || ch == '/' || ch == '\\') {
            if (!prev_sep) {
                out.push_back('_');
                prev_sep = true;
            }
        }
    }

    if (out.size() > max_len) out.resize(max_len);
    while (!out.empty() && (out.back() == '_' || out.back() == '-')) out.pop_back();
    while (!out.empty() && (out.front() == '_' || out.front() == '-')) out.erase(out.begin());
    return out;
}

static inline std::string mlp_short_cpu_slug(std::string_view raw) {
    std::string lower;
    lower.reserve(raw.size());
    for (char ch : raw) lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));

    // Strip integrated GPU suffix or clock suffix ("w/ radeon...", "with ...", "@ 3.40ghz")
    for (const char* cut : {" w/", " with ", " @"}) {
        auto pos = lower.find(cut);
        if (pos != std::string::npos) lower.resize(pos);
    }

    // Tokenize and drop boilerplate words
    std::string filtered;
    size_t i = 0;
    while (i < lower.size()) {
        while (i < lower.size() && (lower[i] == ' ' || lower[i] == '\t')) ++i;
        size_t j = i;
        while (j < lower.size() && lower[j] != ' ' && lower[j] != '\t') ++j;
        std::string tok = lower.substr(i, j - i);
        i = j;

        // Strip (r) / (tm) / (c)
        for (const char* mark : {"(r)", "(tm)", "(c)"}) {
            size_t p;
            while ((p = tok.find(mark)) != std::string::npos) tok.erase(p, std::strlen(mark));
        }

        if (tok.empty() || tok == "amd" || tok == "intel" || tok == "ryzen" ||
            tok == "core" || tok == "processor" || tok == "cpu" || tok == "series" ||
            tok.find("-core") != std::string::npos) {
            continue;
        }
        if (!filtered.empty()) filtered.push_back(' ');
        filtered += tok;
    }

    std::string slug = mlp_sanitize_token(filtered.empty() ? raw : std::string_view(filtered), 24);
    return slug.empty() ? "cpu" : slug;
}

static inline std::string mlp_build_slug(const MlpRunMeta& meta, std::string_view runname) {
    std::vector<std::string> parts;

    std::string prefix = mlp_sanitize_token(runname, 32);
    if (!prefix.empty()) parts.push_back(prefix);

    parts.push_back(mlp_short_cpu_slug(meta.cpu));

#if defined(_WIN32)
    parts.push_back("win");
#elif defined(__APPLE__)
    parts.push_back("mac");
#else
    parts.push_back("linux");
#endif

    std::string comp = mlp_sanitize_token(meta.compiler, 16);
    if (!comp.empty()) parts.push_back(comp);

    std::string simd = mlp_sanitize_token(meta.simd, 16);
    if (!simd.empty()) parts.push_back(simd);

    std::string pg = mlp_sanitize_token(meta.page_info, 16);
    if (pg.find("2m") != std::string::npos || pg.find("huge") != std::string::npos || pg.find("large") != std::string::npos) {
        parts.push_back("2m");
    } else if (pg.find("1g") != std::string::npos) {
        parts.push_back("1g");
    } else {
        parts.push_back("4k");
    }

    std::string slug;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) slug.push_back('_');
        slug += parts[i];
    }
    return slug;
}

static inline void mlp_fprint_escaped(std::FILE* f, std::string_view s) {
    for (char c : s) {
        if (c == '"' || c == '\\') std::fputc('\\', f);
        std::fputc(c, f);
    }
}

static inline bool write_mlp_run(const char* outdir,
                                 std::string_view runname,
                                 const MlpRunMeta& meta,
                                 const std::vector<MlpSummary>& summary,
                                 const std::vector<MlpSeriesRef>& series,
                                 std::string* out_slug = nullptr) {
    std::filesystem::path dir(outdir && outdir[0] ? outdir : "web");
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        std::fprintf(stderr, "Failed to create directory '%s': %s\n",
                     dir.string().c_str(), ec.message().c_str());
        return false;
    }

    std::string slug = mlp_build_slug(meta, runname);
    if (out_slug) *out_slug = slug;

    std::filesystem::path js_path   = dir / (slug + ".js");
    std::filesystem::path html_path = dir / (slug + ".html");

    std::FILE* f = std::fopen(js_path.string().c_str(), "w");
    if (!f) {
        std::perror(js_path.string().c_str());
        return false;
    }

    std::string ts = mlp_utc_timestamp();

    std::fprintf(f, "(window.mlpRuns = window.mlpRuns || []).push({\n");
    std::fprintf(f, "  \"meta\": {\n");
    std::fprintf(f, "    \"timestamp\": \"%s\",\n", ts.c_str());
    std::fprintf(f, "    \"cpu\": \"");       mlp_fprint_escaped(f, meta.cpu);       std::fprintf(f, "\",\n");
    std::fprintf(f, "    \"compiler\": \"");  mlp_fprint_escaped(f, meta.compiler);  std::fprintf(f, "\",\n");
    std::fprintf(f, "    \"simd\": \"");      mlp_fprint_escaped(f, meta.simd);      std::fprintf(f, "\",\n");
    std::fprintf(f, "    \"build\": \"");     mlp_fprint_escaped(f, meta.build);     std::fprintf(f, "\",\n");
    std::fprintf(f, "    \"page_info\": \""); mlp_fprint_escaped(f, meta.page_info); std::fprintf(f, "\",\n");
    std::fprintf(f, "    \"reps\": %d,\n", meta.reps);
    std::fprintf(f, "    \"t1_ns\": %.4f\n", meta.t1_ns);
    std::fprintf(f, "  },\n\n");

    std::fprintf(f, "  \"summary\": [\n");
    for (size_t i = 0; i < summary.size(); ++i) {
        const auto& r = summary[i];
        std::fprintf(f,
            "    { \"name\": \"%s\", \"hinge\": %.2f, \"hinge_qual\": \"%s\", "
            "\"floor_mlp\": %.2f, \"floor_qual\": \"%s\", \"floor_ns\": %.4f }%s\n",
            r.name.c_str(),
            r.hinge_est, r.hinge_about ? "About" : "At least",
            r.floor_est, r.floor_about ? "About" : "At least",
            r.floor_ns,
            (i + 1 < summary.size()) ? "," : "");
    }
    std::fprintf(f, "  ],\n\n");

    std::fprintf(f, "  \"series\": [\n");
    for (size_t s = 0; s < series.size(); ++s) {
        const auto& ref = series[s];
        const auto& pts = *ref.samples;
        std::fprintf(f, "    {\n");
        std::fprintf(f, "      \"name\": \"%.*s\",\n",
                     static_cast<int>(ref.name.size()), ref.name.data());
        std::fprintf(f, "      \"data\": [\n");
        for (size_t i = 0; i < pts.size(); ++i) {
            std::fprintf(f, "        [%zu, %.4f, %.4f]%s\n",
                         pts[i].lanes, pts[i].min_ns, pts[i].median_ns,
                         (i + 1 < pts.size()) ? "," : "");
        }
        std::fprintf(f, "      ]\n");
        std::fprintf(f, "    }%s\n", (s + 1 < series.size()) ? "," : "");
    }
    std::fprintf(f, "  ]\n");
    std::fprintf(f, "});\n");
    std::fclose(f);

    // 1-line double-clickable stub in the same web/ folder
    std::FILE* hf = std::fopen(html_path.string().c_str(), "w");
    if (!hf) {
        std::perror(html_path.string().c_str());
        return false;
    }
    std::fprintf(hf, "<meta http-equiv=\"refresh\" content=\"0; url=metrics.html?run=%s\">\n",
                 slug.c_str());
    std::fclose(hf);

    return true;
}