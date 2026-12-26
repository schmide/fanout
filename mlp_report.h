#pragma once

#include <cstdio>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>
#include <filesystem>
#include <system_error>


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

static inline void mlp_fprint_escaped(std::FILE* f, std::string_view s) {
    for (char c : s) {
        if (c == '"' || c == '\\') std::fputc('\\', f);
        std::fputc(c, f);
    }
}

static inline bool write_mlp_run_js(const char* filepath,
                                    const MlpRunMeta& meta,
                                    const std::vector<MlpSummary>& summary,
                                    const std::vector<MlpSeriesRef>& series) {
    std::filesystem::path p(filepath);
    if (p.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        if (ec) {
            std::fprintf(stderr, "Failed to create directory '%s': %s\n",
                         p.parent_path().string().c_str(), ec.message().c_str());
            return false;
        }
    }

    std::FILE* f = std::fopen(filepath, "w");
    if (!f) {
        std::perror(filepath);
        return false;
    }

    std::string ts = mlp_utc_timestamp();

    std::fprintf(f, "const mlpRun = {\n");
    std::fprintf(f, "  \"meta\": {\n");
    std::fprintf(f, "    \"timestamp\": \"%s\",\n", ts.c_str());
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
    std::fprintf(f, "};\n");

    std::fclose(f);
    return true;
}