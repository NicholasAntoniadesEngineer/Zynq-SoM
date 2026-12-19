#include "audit/board_build_metrics_internal.hpp"
#include "pcb/render_dimensions_internal.hpp"
#include "schgen/board_files.hpp"

#include <chrono>
#include <cmath>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace schgen::board_pipeline_detail {
namespace {

struct EnvelopeMetrics {
    double width_mm = 0.0;
    double depth_mm = 0.0;
    double thickness_mm = 0.0;
    double area_mm2 = 0.0;
};

struct GateStatusEntry {
    std::string name;
    bool mandatory = true;
    std::string status;
};

struct BuildMetrics {
    std::string board;
    std::string verdict;
    double total_seconds = 0.0;
    std::vector<std::pair<std::string, double>> stages_seconds;
    std::size_t passed = 0;
    std::size_t failed = 0;
    std::size_t skipped = 0;
    std::vector<GateStatusEntry> gates;
    std::optional<EnvelopeMetrics> envelope;
    std::size_t views_3d = 0;
    std::size_t layer_pngs = 0;
};

double round3(double value) {
    if (!std::isfinite(value)) return 0.0;
    return std::round(value * 1000.0) / 1000.0;
}

std::string fmt3(double value) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(3) << round3(value);
    return out.str();
}

std::string board_name(const Context& c) {
    const std::string dir_name = c.paths.project_root.filename().string();
    if (!dir_name.empty()) return dir_name;
    if (!c.paths.file_stem.empty()) return c.paths.file_stem;
    return "unknown";
}

std::string gate_status_text(BoardGateStatus status) {
    switch (status) {
    case BoardGateStatus::passed: return "PASS";
    case BoardGateStatus::failed: return "FAIL";
    case BoardGateStatus::skipped: return "SKIP";
    case BoardGateStatus::unavailable: return "UNAVAILABLE";
    }
    return "UNAVAILABLE";
}

bool starts_with(const std::string& text, const std::string& prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

bool ends_with(const std::string& text, const std::string& suffix) {
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::optional<fs::path> resolve_metrics_pcb(const Context& c) {
    std::error_code ec;
    if (c.routed_board && fs::is_regular_file(*c.routed_board, ec)) return *c.routed_board;
    if (c.paths.file_stem.empty()) return std::nullopt;
    const std::string file = board_file_name(c.paths.file_stem, BoardFileKind::Pcb);
    const fs::path routed = c.out / "routed" / file;
    if (fs::is_regular_file(routed, ec)) return routed;
    const fs::path emitted = c.out / file;
    if (fs::is_regular_file(emitted, ec)) return emitted;
    return std::nullopt;
}

std::pair<std::size_t, std::size_t> count_renders(const Context& c) {
    std::size_t views_3d = 0;
    std::size_t layer_pngs = 0;
    std::error_code ec;
    if (fs::is_directory(c.renders, ec)) {
        for (const auto& entry : fs::directory_iterator(c.renders, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const std::string name = entry.path().filename().string();
            if (starts_with(name, "3d_") && ends_with(name, ".png")) ++views_3d;
        }
    }
    const fs::path layers_dir = c.renders / "layers";
    if (fs::is_directory(layers_dir, ec)) {
        for (const auto& entry : fs::directory_iterator(layers_dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (ends_with(entry.path().filename().string(), ".png")) ++layer_pngs;
        }
    }
    return {views_3d, layer_pngs};
}

BuildMetrics collect_metrics(const Context& c) {
    BuildMetrics m;
    m.board = board_name(c);
    m.verdict = c.result.ok() ? "PASS" : "FAIL";
    m.total_seconds = round3(std::chrono::duration<double>(std::chrono::steady_clock::now() - c.started_at).count());
    for (const auto& [stage, seconds] : c.result.timing_seconds) m.stages_seconds.emplace_back(stage, round3(seconds));
    for (const auto& g : c.result.gates) {
        if (g.status == BoardGateStatus::passed) ++m.passed;
        else if (g.status == BoardGateStatus::skipped) ++m.skipped;
        else ++m.failed;
        m.gates.push_back({g.name, g.mandatory, gate_status_text(g.status)});
    }
    if (const auto pcb = resolve_metrics_pcb(c)) {
        const auto env = render_dimensions_detail::parse_board_envelope(*pcb);
        if (env.width_mm > 0.0 && env.depth_mm > 0.0) {
            m.envelope = EnvelopeMetrics{round3(env.width_mm), round3(env.depth_mm), round3(env.thickness_mm),
                                         round3(env.width_mm * env.depth_mm)};
        }
    }
    std::tie(m.views_3d, m.layer_pngs) = count_renders(c);
    return m;
}

std::string build_metrics_json(const BuildMetrics& m) {
    std::ostringstream out;
    out << "{\n"
        << "  \"schema\": \"schgen.build_metrics/1\",\n"
        << "  \"board\": " << quote(m.board) << ",\n"
        << "  \"verdict\": " << quote(m.verdict) << ",\n"
        << "  \"total_seconds\": " << fmt3(m.total_seconds) << ",\n"
        << "  \"stages_seconds\": {";
    for (std::size_t i = 0; i < m.stages_seconds.size(); ++i) {
        out << (i == 0 ? "\n" : ",\n") << "    " << quote(m.stages_seconds[i].first) << ": "
            << fmt3(m.stages_seconds[i].second);
    }
    out << (m.stages_seconds.empty() ? "},\n" : "\n  },\n")
        << "  \"gates\": {\n"
        << "    \"passed\": " << m.passed << ",\n"
        << "    \"failed\": " << m.failed << ",\n"
        << "    \"skipped\": " << m.skipped << ",\n"
        << "    \"statuses\": {";
    for (std::size_t i = 0; i < m.gates.size(); ++i) {
        out << (i == 0 ? "\n" : ",\n") << "      " << quote(m.gates[i].name) << ": " << quote(m.gates[i].status);
    }
    out << (m.gates.empty() ? "}\n  },\n" : "\n    }\n  },\n");
    if (m.envelope) {
        out << "  \"envelope_mm\": {\n"
            << "    \"width_mm\": " << fmt3(m.envelope->width_mm) << ",\n"
            << "    \"depth_mm\": " << fmt3(m.envelope->depth_mm) << ",\n"
            << "    \"thickness_mm\": " << fmt3(m.envelope->thickness_mm) << ",\n"
            << "    \"area_mm2\": " << fmt3(m.envelope->area_mm2) << "\n"
            << "  },\n";
    } else {
        out << "  \"envelope_mm\": null,\n";
    }
    out << "  \"renders\": {\n"
        << "    \"views_3d\": " << m.views_3d << ",\n"
        << "    \"layers\": " << m.layer_pngs << "\n"
        << "  }\n"
        << "}\n";
    return out.str();
}

std::string build_metrics_markdown(const BuildMetrics& m) {
    std::ostringstream out;
    out << "# Build Metrics: " << m.board << "\n\n"
        << "| Metric | Value |\n"
        << "| --- | --- |\n"
        << "| Verdict | " << m.verdict << " |\n"
        << "| Total Wall Time (s) | " << fmt3(m.total_seconds) << " |\n"
        << "| Gates (pass / fail / skip) | " << m.passed << " / " << m.failed << " / " << m.skipped << " |\n";
    if (m.envelope) {
        out << "| Envelope (W x D x T mm) | " << fmt3(m.envelope->width_mm) << " x " << fmt3(m.envelope->depth_mm)
            << " x " << fmt3(m.envelope->thickness_mm) << " |\n"
            << "| Area (mm^2) | " << fmt3(m.envelope->area_mm2) << " |\n";
    }
    out << "| Renders (3D views / layers) | " << m.views_3d << " / " << m.layer_pngs << " |\n\n";
    if (!m.stages_seconds.empty()) {
        out << "## Stage Timings\n\n| Stage | Seconds |\n| --- | ---: |\n";
        for (const auto& [stage, seconds] : m.stages_seconds) out << "| " << stage << " | " << fmt3(seconds) << " |\n";
        out << "\n";
    }
    if (!m.gates.empty()) {
        out << "## Gate Statuses\n\n| Gate | Mandatory | Status |\n| --- | --- | --- |\n";
        for (const auto& g : m.gates) {
            out << "| " << g.name << " | " << (g.mandatory ? "yes" : "no") << " | " << g.status << " |\n";
        }
    }
    return out.str();
}

}

void write_build_metrics(const Context& c) {
    const BuildMetrics metrics = collect_metrics(c);
    publish_text(c.reports / "build_metrics.json", build_metrics_json(metrics));
    publish_text(c.reports / "build_metrics.md", build_metrics_markdown(metrics));
}

}
