#include "schgen/conflict_suite.hpp"
#include "schgen/json.hpp"
#include "schgen/pcb_checks.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/sexpr.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

using namespace schgen;
namespace fs = std::filesystem;

std::size_t checks = 0;

void require(bool condition, const std::string& message) {
    ++checks;
    if (!condition) throw std::runtime_error("conflict_suite_contracts FAIL: " + message);
}

struct TempDir {
    fs::path path;
    TempDir() {
        std::string templ = (fs::temp_directory_path() / "schgen_conflict_test_XXXXXX").string();
        if (!::mkdtemp(templ.data())) throw std::runtime_error("mkdtemp failed");
        path = templ;
    }
    ~TempDir() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
};

std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path.string());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void write_file(const fs::path& path, const std::string& content) {
    if (path.has_parent_path()) fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    if (!out) throw std::runtime_error("cannot write " + path.string());
    out << content;
}

int invoke_cli(const std::vector<std::string>& args) {
    std::vector<std::string> owned = args;
    std::vector<char*> argv;
    argv.reserve(owned.size());
    for (std::string& s : owned) argv.push_back(s.data());
    const auto status = run_conflict_command(static_cast<int>(argv.size()), argv.data());
    require(status.has_value(), "run_conflict_command did not claim " + args.at(1));
    return *status;
}

std::string sample_project_json() {
    return R"json({
  "board": {
    "design_settings": {
      "rules": {
        "min_copper_edge_clearance": 0.3,
        "min_hole_clearance": 0.2,
        "min_hole_to_hole": 0.25,
        "min_track_width": 0.1,
        "min_silk_clearance": 0.15
      }
    }
  },
  "net_settings": {
    "classes": [
      {"name": "Default", "track_width": 0.15, "clearance": 0.15, "via_diameter": 0.45, "via_drill": 0.2},
      {"name": "DIFF90", "track_width": 0.15, "clearance": 0.15, "via_diameter": 0.45, "via_drill": 0.2, "diff_pair_width": 0.15, "diff_pair_gap": 0.15},
      {"name": "POWER", "track_width": 0.3, "clearance": 0.15, "via_diameter": 0.45, "via_drill": 0.2}
    ],
    "netclass_patterns": [
      {"pattern": "DP_P", "netclass": "DIFF90"},
      {"pattern": "DP_N", "netclass": "DIFF90"},
      {"pattern": "FAR_P", "netclass": "DIFF90"},
      {"pattern": "FAR_N", "netclass": "DIFF90"},
      {"pattern": "+3V3", "netclass": "POWER"},
      {"pattern": "FAR_PWR", "netclass": "POWER"}
    ]
  }
})json";
}

std::string sample_setup_json() {
    return R"json({
  "schema": "schgen.route.setup/1",
  "pitch_mm": 0.2,
  "passes": 4,
  "search_budget": 20000,
  "route_seeds": 1,
  "pairs_only": false,
  "via_in_pad": true,
  "reference_nets": ["GND"],
  "class_layers": {},
  "pin_current_a": {
    "U1.4": 0.5,
    "U2.4": -0.5,
    "U3.4": 0.5,
    "U4.4": -0.5
  },
  "pair_skew_mm": {
    "DP_P": 0.5,
    "FAR_P": 0.5
  },
  "pairs": [
    ["DP_P", "DP_N"],
    ["FAR_P", "FAR_N"]
  ],
  "continuous_reference": ["DP_P", "DP_N", "FAR_P", "FAR_N"],
  "taps": {
    "U2.3": "U1.3",
    "U4.3": "U3.3"
  },
  "bus_match": [
    {"name": "MIXED_BUS", "tolerance_mm": 1.0, "members": [["DP_P", "DP_N"], ["FAR_P", "FAR_N"]]},
    {"name": "LOCAL_BUS", "tolerance_mm": 1.0, "members": [["DP_P", "DP_N"], ["SIG_A"]]}
  ],
  "net_layers": {
    "SIG_A": ["F.Cu", "In2.Cu"],
    "FAR_SIG": ["F.Cu"]
  },
  "net_min_track_mm": {
    "+3V3": 0.3,
    "FAR_PWR": 0.3
  },
  "bulk_rails": ["+3V3", "FAR_PWR"]
})json";
}

std::string sample_pcb(bool with_extra_copper) {
    std::string body =
        "(kicad_pcb\n"
        "\t(version 20241229)\n"
        "\t(generator \"schgen_test\")\n"
        "\t(general (thickness 1.6))\n"
        "\t(layers\n"
        "\t\t(0 \"F.Cu\" signal)\n"
        "\t\t(1 \"In1.Cu\" power)\n"
        "\t\t(2 \"In2.Cu\" signal)\n"
        "\t\t(31 \"B.Cu\" signal)\n"
        "\t\t(37 \"F.SilkS\" user)\n"
        "\t\t(39 \"F.Mask\" user)\n"
        "\t\t(44 \"Edge.Cuts\" user)\n"
        "\t)\n"
        "\t(setup\n"
        "\t\t(stackup\n"
        "\t\t\t(layer \"F.Cu\" (type \"copper\") (thickness 0.035))\n"
        "\t\t\t(layer \"dielectric 1\" (type \"prepreg\") (thickness 0.12))\n"
        "\t\t\t(layer \"In1.Cu\" (type \"copper\") (thickness 0.0152))\n"
        "\t\t\t(layer \"dielectric 2\" (type \"core\") (thickness 0.2))\n"
        "\t\t\t(layer \"In2.Cu\" (type \"copper\") (thickness 0.0152))\n"
        "\t\t\t(layer \"dielectric 3\" (type \"prepreg\") (thickness 0.12))\n"
        "\t\t\t(layer \"B.Cu\" (type \"copper\") (thickness 0.035))\n"
        "\t\t)\n"
        "\t)\n"
        "\t(net 0 \"\")\n"
        "\t(net 1 \"GND\")\n"
        "\t(net 2 \"DP_P\")\n"
        "\t(net 3 \"DP_N\")\n"
        "\t(net 4 \"SIG_A\")\n"
        "\t(net 5 \"+3V3\")\n"
        "\t(net 6 \"FAR_P\")\n"
        "\t(net 7 \"FAR_N\")\n"
        "\t(net 8 \"FAR_SIG\")\n"
        "\t(net 9 \"FAR_PWR\")\n"
        "\t(gr_rect (start 0 0) (end 100 80) (stroke (width 0.1) (type default)) (layer \"Edge.Cuts\"))\n"
        "\t(zone\n"
        "\t\t(net 1)\n"
        "\t\t(net_name \"GND\")\n"
        "\t\t(layer \"In1.Cu\")\n"
        "\t\t(uuid \"00000000-0000-0000-0000-000000000001\")\n"
        "\t\t(connect_pads (clearance 0.15))\n"
        "\t\t(min_thickness 0.2)\n"
        "\t\t(fill yes (thermal_gap 0.3) (thermal_bridge_width 0.3))\n"
        "\t\t(polygon (pts (xy 0.5 0.5) (xy 99.5 0.5) (xy 99.5 79.5) (xy 0.5 79.5)))\n"
        "\t)\n"
        "\t(zone\n"
        "\t\t(net 0)\n"
        "\t\t(net_name \"\")\n"
        "\t\t(layer \"F.Cu\")\n"
        "\t\t(uuid \"00000000-0000-0000-0000-000000000002\")\n"
        "\t\t(name \"near_keepout\")\n"
        "\t\t(keepout (tracks not_allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))\n"
        "\t\t(polygon (pts (xy 24 11.5) (xy 28 11.5) (xy 28 15.0) (xy 24 15.0)))\n"
        "\t)\n"
        "\t(zone\n"
        "\t\t(net 0)\n"
        "\t\t(net_name \"\")\n"
        "\t\t(layer \"F.Cu\")\n"
        "\t\t(uuid \"00000000-0000-0000-0000-000000000003\")\n"
        "\t\t(name \"far_keepout\")\n"
        "\t\t(keepout (tracks not_allowed) (vias allowed) (pads allowed) (copperpour allowed) (footprints allowed))\n"
        "\t\t(polygon (pts (xy 80 60) (xy 90 60) (xy 90 70) (xy 80 70)))\n"
        "\t)\n"
        "\t(footprint \"Test:Chip\" (at 20 20)\n"
        "\t\t(property \"Reference\" \"U1\" (at 0 -5 0) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15))))\n"
        "\t\t(pad \"1\" smd rect (at 0 -1 0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\") (net 2 \"DP_P\"))\n"
        "\t\t(pad \"2\" smd rect (at 0 1 0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\") (net 3 \"DP_N\"))\n"
        "\t\t(pad \"3\" smd rect (at 0 3 0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\") (net 4 \"SIG_A\"))\n"
        "\t\t(pad \"4\" smd rect (at 0 5 0) (size 0.8 0.8) (layers \"F.Cu\" \"F.Mask\") (net 5 \"+3V3\"))\n"
        "\t\t(pad \"5\" thru_hole circle (at 0 -3 0) (size 0.8 0.8) (drill 0.3) (layers \"*.Cu\" \"*.Mask\") (net 1 \"GND\"))\n"
        "\t)\n"
        "\t(footprint \"Test:Chip\" (at 32 20)\n"
        "\t\t(property \"Reference\" \"U2\" (at 0 -5 0) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15))))\n"
        "\t\t(pad \"1\" smd rect (at 0 -1 0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\") (net 2 \"DP_P\"))\n"
        "\t\t(pad \"2\" smd rect (at 0 1 0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\") (net 3 \"DP_N\"))\n"
        "\t\t(pad \"3\" smd rect (at 0 3 0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\") (net 4 \"SIG_A\"))\n"
        "\t\t(pad \"4\" smd rect (at 0 5 0) (size 0.8 0.8) (layers \"F.Cu\" \"F.Mask\") (net 5 \"+3V3\"))\n"
        "\t\t(pad \"5\" thru_hole circle (at 0 -3 0) (size 0.8 0.8) (drill 0.3) (layers \"*.Cu\" \"*.Mask\") (net 1 \"GND\"))\n"
        "\t)\n"
        "\t(footprint \"Test:Chip\" (at 85 65)\n"
        "\t\t(property \"Reference\" \"U3\" (at 0 -5 0) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15))))\n"
        "\t\t(pad \"1\" smd rect (at 0 -1 0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\") (net 6 \"FAR_P\"))\n"
        "\t\t(pad \"2\" smd rect (at 0 1 0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\") (net 7 \"FAR_N\"))\n"
        "\t\t(pad \"3\" smd rect (at 0 3 0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\") (net 8 \"FAR_SIG\"))\n"
        "\t\t(pad \"4\" smd rect (at 0 5 0) (size 0.8 0.8) (layers \"F.Cu\" \"F.Mask\") (net 9 \"FAR_PWR\"))\n"
        "\t\t(pad \"5\" thru_hole circle (at 0 -3 0) (size 0.8 0.8) (drill 0.3) (layers \"*.Cu\" \"*.Mask\") (net 1 \"GND\"))\n"
        "\t)\n"
        "\t(footprint \"Test:Chip\" (at 92 65)\n"
        "\t\t(property \"Reference\" \"U4\" (at 0 -5 0) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15))))\n"
        "\t\t(pad \"1\" smd rect (at 0 -1 0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\") (net 6 \"FAR_P\"))\n"
        "\t\t(pad \"2\" smd rect (at 0 1 0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\") (net 7 \"FAR_N\"))\n"
        "\t\t(pad \"3\" smd rect (at 0 3 0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\") (net 8 \"FAR_SIG\"))\n"
        "\t\t(pad \"4\" smd rect (at 0 5 0) (size 0.8 0.8) (layers \"F.Cu\" \"F.Mask\") (net 9 \"FAR_PWR\"))\n"
        "\t\t(pad \"5\" thru_hole circle (at 0 -3 0) (size 0.8 0.8) (drill 0.3) (layers \"*.Cu\" \"*.Mask\") (net 1 \"GND\"))\n"
        "\t)\n";
    if (with_extra_copper) {
        body +=
            "\t(segment (start 26 23) (end 55 23) (width 0.15) (layer \"In2.Cu\") (net 4))\n"
            "\t(segment (start 85 68) (end 92 68) (width 0.15) (layer \"F.Cu\") (net 8))\n"
            "\t(via (at 26 17) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n"
            "\t(via (at 88 62) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    }
    body += ")\n";
    return body;
}

std::string dfm_fault_pcb() {
    return "(kicad_pcb (version 20241229) (generator \"schgen_test\")\n"
           "\t(net 0 \"\")\n"
           "\t(net 1 \"GND\")\n"
           "\t(net 2 \"SIG_CLK\")\n"
           "\t(gr_rect (start 0 0) (end 40 40) (stroke (width 0.1) (type default)) (layer \"Edge.Cuts\"))\n"
           "\t(footprint \"Test:P\" (at 10 10)\n"
           "\t\t(pad \"1\" smd rect (at 0 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\"))\n"
           "\t\t(pad \"2\" smd rect (at 2 3 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\"))\n"
           "\t)\n"
           "\t(segment (start 10 10) (end 15 10) (width 0.2) (layer \"F.Cu\") (net 2))\n"
           "\t(segment (start 15 10) (end 12 13) (width 0.2) (layer \"F.Cu\") (net 2))\n"
           ")\n";
}

void test_crop_pcb_conflict() {
    CropRequest req;
    req.pcb_text = sample_pcb(true);
    req.project = parse_json_text(sample_project_json(), "test_pro");
    req.setup_json = sample_setup_json();
    req.target_nets = {"DP_P", "DP_N"};
    req.margin_mm = 6.0;

    const CropResult res = crop_pcb_conflict(req);
    require(res.width_mm > 15.0 && res.width_mm < 35.0, "cropped width should shrink dramatically");
    require(res.height_mm > 10.0 && res.height_mm < 25.0, "cropped height should shrink dramatically");
    require(res.footprints_kept == 2, "only U1 and U2 should remain after cropping");
    require(res.nets_kept == 5, "only GND, DP_P, DP_N, SIG_A, +3V3 should remain");

    route::ReadNotes notes;
    route::Board board = route::board_from_pcb(sexpr_loads(res.pcb_text), req.project, &notes);
    require(notes.footprints == 2, "parsed cropped PCB should have 2 footprints");
    require(notes.planes == 1, "parsed cropped PCB should preserve In1.Cu GND plane");
    require(notes.keepouts == 1, "only overlapping near_keepout should remain, not far_keepout");
    require(notes.tracks == 1, "crossing segment kept and distant segment dropped");
    require(notes.vias == 1, "near via kept and distant via dropped");

    const route::Layer& in1 = board.rules.layers.at(1);
    require(in1.kind == route::LayerKind::plane && in1.regions.size() == 1, "GND zone preserved");
    for (const route::Point& pt : in1.regions.front().outline) {
        require(pt.x >= board.outline.x0 - 10 && pt.x <= board.outline.x1 + 10 &&
                pt.y >= board.outline.y0 - 10 && pt.y <= board.outline.y1 + 10,
                "clamped GND plane polygon vertices must lie inside cropped outline");
    }

    const route::RunSetup filtered = route::read_setup(parse_json_text(res.setup_json, "cropped_setup"));
    route::keep_to_layers(board, filtered);
    route::state_currents(board, filtered.pin_current);
    route::state_references(board, filtered.references);
    board.validate();

    require(filtered.pairs.size() == 1 && filtered.pairs.front().first == "DP_P" && filtered.pairs.front().second == "DP_N",
            "only DP_P/DP_N pair should survive filtering");
    require(filtered.pair_skew.size() == 1 && filtered.pair_skew.count("DP_P") == 1,
            "pair_skew should keep DP_P and drop FAR_P");
    require(filtered.pin_current.size() == 2 && filtered.pin_current.count("U1.4") == 1 &&
            filtered.pin_current.count("U3.4") == 0,
            "pin_current should keep U1.4/U2.4 and drop U3.4/U4.4");
    require(filtered.taps.size() == 1 && filtered.taps.at("U2.3") == "U1.3",
            "taps should keep U2.3->U1.3 and drop U4.3->U3.3");
    require(filtered.bus_match.size() == 1 && filtered.bus_match.front().name == "LOCAL_BUS",
            "bus_match should drop MIXED_BUS and keep LOCAL_BUS");
    require(filtered.net_layers.size() == 1 && filtered.net_layers.count("SIG_A") == 1,
            "net_layers should drop FAR_SIG");
    require(filtered.net_min_track.size() == 1 && filtered.net_min_track.count("+3V3") == 1,
            "net_min_track should drop FAR_PWR");
    require(filtered.bulk_rails.size() == 1 && filtered.bulk_rails.count("+3V3") == 1,
            "bulk_rails should drop FAR_PWR");

    CropRequest pin_req = req;
    pin_req.target_nets.clear();
    pin_req.target_pins = {"U1.1", "U2.1"};
    const CropResult pin_res = crop_pcb_conflict(pin_req);
    require(pin_res.footprints_kept == 2, "pin-targeted crop should keep U1 and U2");
}

void test_gzip_roundtrip() {
    const std::string empty_gz = gzip_compress("");
    require(empty_gz.size() >= 2 &&
            static_cast<unsigned char>(empty_gz[0]) == 0x1f &&
            static_cast<unsigned char>(empty_gz[1]) == 0x8b,
            "gzip stream must start with RFC 1952 magic bytes");
    require(gzip_decompress(empty_gz).empty(), "empty gzip round-trip failed");

    std::string big;
    const std::string seed = sample_pcb(true);
    while (big.size() < 150000) big += seed;
    const std::string compressed = gzip_compress(big);
    require(compressed.size() < big.size() / 4, "gzip should strongly compress repetitive PCB text");
    require(gzip_decompress(compressed) == big, "large multi-chunk gzip round-trip failed");

    bool threw = false;
    try {
        (void)gzip_decompress("not-valid-gzip-bytes");
    } catch (const std::exception&) {
        threw = true;
    }
    require(threw, "corrupted gzip input must throw");
}

void test_capture_promote_and_suite() {
    TempDir tmp;
    const fs::path cap_root = tmp.path / "captures";
    const fs::path suite_dir = tmp.path / "conflicts";

    ::setenv("SCHGEN_NO_CONFLICT_CAPTURE", "1", 1);
    capture_conflict_bundle(cap_root, "demo", "suppressed", {{"a.txt", "hello"}}, "{}");
    require(!fs::exists(cap_root / "demo" / "suppressed"), "SCHGEN_NO_CONFLICT_CAPTURE=1 must suppress capture");
    ::unsetenv("SCHGEN_NO_CONFLICT_CAPTURE");

    capture_conflict_bundle(
        cap_root, "demo", "route_seed_0",
        {{"planned.kicad_pcb", sample_pcb(false)},
         {"board.kicad_pro", sample_project_json()},
         {"route_setup.json", sample_setup_json()}},
        "{\"board\": \"demo\"}");
    const fs::path cap_dir = cap_root / "demo" / "route_seed_0";
    require(fs::is_regular_file(cap_dir / "planned.kicad_pcb"), "capture wrote planned.kicad_pcb");
    require(fs::is_regular_file(cap_dir / "meta.json"), "capture wrote meta.json");

    require(invoke_cli({"schgen", "conflict-promote",
                        "--from", cap_dir.string(),
                        "--id", "demo_pairs",
                        "--kind", "pairs",
                        "--nets", "DP_P,DP_N",
                        "--margin-mm", "6",
                        "--out-dir", suite_dir.string()}) == 0,
            "conflict-promote pairs failed");
    require(fs::is_regular_file(suite_dir / "demo_pairs" / "board.kicad_pcb.gz"), "gzipped PCB created");
    const std::string promoted_pcb = gzip_decompress(slurp(suite_dir / "demo_pairs" / "board.kicad_pcb.gz"));
    require(promoted_pcb.find("DP_P") != std::string::npos && promoted_pcb.find("FAR_P") == std::string::npos,
            "promoted cropped gzipped PCB should preserve DP_P and drop FAR_P");
    require(fs::is_regular_file(suite_dir / "demo_pairs" / "manifest.json"), "manifest.json created");
    require(fs::is_regular_file(suite_dir / "demo_pairs" / "baseline.json"), "baseline.json created");

    require(invoke_cli({"schgen", "conflict-promote",
                        "--from", cap_dir.string(),
                        "--id", "demo_negotiate",
                        "--kind", "negotiate",
                        "--nets", "DP_P,DP_N",
                        "--margin-mm", "6",
                        "--out-dir", suite_dir.string()}) == 0,
            "conflict-promote negotiate failed");

    const fs::path dfm_pcb_path = tmp.path / "dfm_bad.kicad_pcb";
    write_file(dfm_pcb_path, dfm_fault_pcb());
    require(invoke_cli({"schgen", "conflict-promote",
                        "--pcb", dfm_pcb_path.string(),
                        "--id", "demo_dfm",
                        "--kind", "dfm",
                        "--allow-fail",
                        "--out-dir", suite_dir.string()}) == 0,
            "conflict-promote dfm failed");

    const JsonNode neg_base = parse_json_file((suite_dir / "demo_negotiate" / "baseline.json").string());
    require(object_field(neg_base, "passed") && object_field(neg_base, "passed")->bool_value,
            "demo_negotiate should route completely and pass");
    const JsonNode dfm_base = parse_json_file((suite_dir / "demo_dfm" / "baseline.json").string());
    require(object_field(dfm_base, "dfm_errors") && object_field(dfm_base, "dfm_errors")->number_value >= 1.0,
            "demo_dfm baseline should record DFM errors");

    SuiteOptions suite_opts;
    suite_opts.dir = suite_dir;
    const SuiteReport pass_report = run_conflict_suite(suite_opts);
    require(pass_report.passed, "conflict-test should pass when matching baselines: " + pass_report.scorecard);
    require(pass_report.cases.size() == 3, "conflict-test should discover all 3 cases");
    require(pass_report.scorecard.find("demo_pairs") != std::string::npos &&
            pass_report.scorecard.find("demo_negotiate") != std::string::npos &&
            pass_report.scorecard.find("demo_dfm") != std::string::npos,
            "scorecard must list all promoted cases");

    write_file(suite_dir / "demo_dfm" / "baseline.json",
               "{\"passed\": true, \"runtime_s\": 0.01, \"coupled\": 0, \"pairs\": 0, "
               "\"open\": 0, \"faults\": 0, \"dfm_errors\": 0, \"missing_mm\": 0, \"area_mm2\": 0, \"detail\": \"ok\"}\n");
    require(invoke_cli({"schgen", "conflict-test", "--dir", suite_dir.string(), "--update-baseline"}) != 0,
            "conflict-test must return non-zero on regression");
    const JsonNode still_strict = parse_json_file((suite_dir / "demo_dfm" / "baseline.json").string());
    require(object_field(still_strict, "dfm_errors")->number_value == 0.0,
            "--update-baseline must NOT worsen baseline on regression");

    write_file(suite_dir / "demo_dfm" / "baseline.json",
               "{\"passed\": false, \"runtime_s\": 0.01, \"coupled\": 0, \"pairs\": 0, "
               "\"open\": 0, \"faults\": 0, \"dfm_errors\": 5, \"missing_mm\": 0, \"area_mm2\": 0, \"detail\": \"old\"}\n");
    require(invoke_cli({"schgen", "conflict-test", "--dir", suite_dir.string(),
                        "--only", "demo_dfm", "--update-baseline"}) == 0,
            "conflict-test should pass and update improved baseline");
    const JsonNode ratcheted = parse_json_file((suite_dir / "demo_dfm" / "baseline.json").string());
    require(object_field(ratcheted, "dfm_errors")->number_value < 5.0,
            "--update-baseline should ratchet down dfm_errors on improvement");

    const fs::path crop_cli_out = tmp.path / "cli_crop_out";
    require(invoke_cli({"schgen", "conflict-crop",
                        "--pcb", (cap_dir / "planned.kicad_pcb").string(),
                        "--pro", (cap_dir / "board.kicad_pro").string(),
                        "--setup", (cap_dir / "route_setup.json").string(),
                        "--nets", "DP_P,DP_N",
                        "--margin-mm", "6",
                        "-o", crop_cli_out.string()}) == 0,
            "conflict-crop CLI should succeed");
    require(fs::is_regular_file(crop_cli_out / "board.kicad_pcb"), "conflict-crop wrote board.kicad_pcb");
    require(fs::is_regular_file(crop_cli_out / "route_setup.json"), "conflict-crop wrote route_setup.json");
}

}

int main() {
    try {
        test_crop_pcb_conflict();
        test_gzip_roundtrip();
        test_capture_promote_and_suite();
        std::cout << checks << " conflict suite contracts PASS\n";
        return 0;
    } catch (const std::exception& exc) {
        std::cerr << exc.what() << "\n";
        return 1;
    }
}
