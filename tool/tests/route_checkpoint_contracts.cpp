#include "schgen/route_board.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_checkpoint.hpp"
#include "schgen/route_run.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace schgen::route;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

bool items_equal(const Item& a, const Item& b) {
    if (a.kind != b.kind || a.net != b.net || a.first != b.first || a.last != b.last ||
        a.shape.count != b.shape.count || a.shape.radius != b.shape.radius ||
        a.drill != b.drill || a.owner != b.owner || a.clearance != b.clearance ||
        a.sense != b.sense || a.guard != b.guard) {
        return false;
    }
    for (std::uint8_t i = 0; i < a.shape.count; ++i) {
        if (a.shape.core[i] != b.shape.core[i]) return false;
    }
    return true;
}

bool routed_equal(const std::vector<Item>& a, const std::vector<Item>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!items_equal(a[i], b[i])) return false;
    }
    return true;
}

bool outcomes_equal(const NetOutcome& a, const NetOutcome& b) {
    return a.net == b.net && a.links == b.links && a.joined == b.joined &&
           a.vias == b.vias && a.length == b.length && a.least_width == b.least_width &&
           a.failure == b.failure && a.spent == b.spent;
}

bool reports_equal(const RunReport& a, const RunReport& b) {
    if (a.nets.size() != b.nets.size()) return false;
    for (std::size_t i = 0; i < a.nets.size(); ++i) {
        if (!outcomes_equal(a.nets[i], b.nets[i])) return false;
    }
    return a.links == b.links && a.joined == b.joined && a.vias == b.vias &&
           a.passes == b.passes && a.opened == b.opened && a.ripped == b.ripped &&
           a.first_joined == b.first_joined && a.stubs == b.stubs && a.inward == b.inward &&
           a.drilled_stubs == b.drilled_stubs && a.tidied == b.tidied &&
           a.tidy_saved == b.tidy_saved && a.pairs == b.pairs &&
           a.coupled_pairs == b.coupled_pairs && a.pair_rounds == b.pair_rounds &&
           a.guarded == b.guarded && a.returns == b.returns &&
           a.bound_returns == b.bound_returns && a.signal_returns == b.signal_returns &&
           a.unmatched_pairs == b.unmatched_pairs && a.held == b.held &&
           a.kept_opened == b.kept_opened && a.kelvin_pairs == b.kelvin_pairs &&
           a.kelvin_coupled == b.kelvin_coupled && a.bare_changes == b.bare_changes &&
           a.coupled_length == b.coupled_length && a.breakout_length == b.breakout_length &&
           a.loose_pairs == b.loose_pairs && a.global == b.global &&
           a.shut_pins == b.shut_pins && a.held_pins == b.held_pins &&
           a.resumed == b.resumed && a.resumed_nets == b.resumed_nets &&
           a.kept_pairs == b.kept_pairs && a.lifted == b.lifted &&
           a.pair_skews == b.pair_skews && a.bus_groups == b.bus_groups &&
           a.matched_bus_groups == b.matched_bus_groups &&
           a.meander_waves == b.meander_waves && a.meander_length == b.meander_length &&
           a.bus_skews == b.bus_skews && a.length == b.length &&
           a.pass_failures == b.pass_failures && a.coupled_nets == b.coupled_nets &&
           a.global_overuse == b.global_overuse && a.stopped == b.stopped &&
           a.crowded_cells == b.crowded_cells;
}

Board make_test_board() {
    constexpr Nm mm = 1000000;
    Board board;
    board.outline = {0, 0, 26 * mm, 18 * mm};

    Layer top{"F.Cu", LayerKind::signal, no_net, {}, {}, 35000, 100000};
    Layer gnd{"In1.Cu", LayerKind::plane, 0, {}, {}, 17500, 100000};
    Layer inner{"In2.Cu", LayerKind::signal, no_net, {}, {}, 17500, 100000};
    Layer bot{"B.Cu", LayerKind::signal, no_net, {}, {}, 35000, 0};
    gnd.regions.push_back({0, {{mm / 2, mm / 2}, {25 * mm + mm / 2, mm / 2}, {25 * mm + mm / 2, 17 * mm + mm / 2}, {mm / 2, 17 * mm + mm / 2}}, 0, 200000, 200000, 200000});
    board.rules.layers = {top, gnd, inner, bot};
    board.rules.vias.push_back({"std", 450000, 300000, 0, 3});
    board.rules.classes.push_back({"default", 150000, 150000, 0, 0, 0, {}});
    board.rules.classes.push_back({"diff", 150000, 150000, 0, 150000, 150000, {}});
    board.rules.edge_clearance = 300000;
    board.rules.hole_clearance = 200000;
    board.rules.hole_spacing = 200000;
    board.rules.least_track = 100000;
    board.rules.pad_vias = true;

    board.nets.push_back({"GND", 0, false, {}, 0, false});
    board.nets.push_back({"DP_P", 1, true, {}, 0, false});
    board.nets.push_back({"DP_N", 1, true, {}, 0, false});
    board.nets.push_back({"SIG_A", 0, false, {}, 0, false});
    board.nets.push_back({"SIG_B", 0, false, {}, 0, false});
    board.nets.push_back({"PWR_SENSE", 0, false, {}, 0, false});
    board.nets.push_back({"SIG_C", 0, false, {}, 0, false});
    board.nets.push_back({"SIG_D", 0, false, {}, 0, false});
    board.nets.push_back({"SIG_E", 0, false, {}, 0, false});

    board.references.insert(0);
    board.pairs.insert({1, 2});

    const auto add_smd_pad = [&](int net, Nm cx, Nm cy, Nm hx, Nm hy, std::size_t layer, const std::string& owner) {
        Item pad;
        pad.kind = ItemKind::pad;
        pad.net = net;
        pad.first = layer;
        pad.last = layer;
        pad.shape = rectangle({cx - hx, cy - hy, cx + hx, cy + hy});
        pad.owner = owner;
        board.fixed.push_back(pad);
    };

    const std::array<int, 8> conn_nets{3, 4, 1, 2, 6, 7, 8, 0};
    for (std::size_t i = 0; i < conn_nets.size(); ++i) {
        const Nm px = 4 * mm + static_cast<Nm>(i) * 400000;
        add_smd_pad(conn_nets[i], px, 3 * mm, 100000, 400000, 0, "J1." + std::to_string(i + 1));
    }

    add_smd_pad(1, 18 * mm, 13 * mm, 250000, 250000, 0, "U2.1");
    add_smd_pad(2, 18 * mm + 600000, 13 * mm, 250000, 250000, 0, "U2.2");
    add_smd_pad(3, 21 * mm, 11 * mm, 250000, 250000, 0, "U2.3");
    add_smd_pad(4, 3 * mm, 13 * mm, 250000, 250000, 0, "U2.4");
    add_smd_pad(6, 12 * mm, 14 * mm, 250000, 250000, 0, "U2.5");
    add_smd_pad(7, 15 * mm, 14 * mm, 250000, 250000, 0, "U2.6");
    add_smd_pad(8, 22 * mm, 14 * mm, 250000, 250000, 0, "U2.7");
    add_smd_pad(0, 20 * mm, 5 * mm, 300000, 300000, 0, "U2.8");

    add_smd_pad(5, 4 * mm, 9 * mm, 300000, 300000, 0, "U3.1");
    add_smd_pad(5, 11 * mm, 9 * mm, 300000, 300000, 0, "U3.2");
    add_smd_pad(5, 4 * mm, 11 * mm, 250000, 250000, 0, "U3.3");
    board.taps["U3.3"] = "U3.2";

    board.validate();
    return board;
}

struct TempDir {
    std::filesystem::path dir;
    TempDir() {
        dir = std::filesystem::temp_directory_path() / ("schgen_ckpt_test_" + std::to_string(::getpid()));
        std::filesystem::create_directories(dir);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

void test_stage_names() {
    const std::vector<std::pair<RouteStage, std::string>> expected{
        {RouteStage::start, "start"},
        {RouteStage::stubs, "stubs"},
        {RouteStage::pairs, "pairs"},
        {RouteStage::senses, "senses"},
        {RouteStage::first_pass, "first-pass"},
        {RouteStage::negotiate, "negotiate"},
        {RouteStage::pre_cleanup, "pre-cleanup"},
        {RouteStage::complete, "complete"},
    };
    for (const auto& [stage, name] : expected) {
        require(route_stage_name(stage) == name, "route_stage_name mismatch for " + name);
        const std::optional<RouteStage> parsed = parse_route_stage(name);
        require(parsed.has_value() && *parsed == stage, "parse_route_stage round-trip failed for " + name);
    }
    require(!parse_route_stage("nonexistent-stage").has_value(), "parse_route_stage must reject unknown stage");
    require(!parse_route_stage("").has_value(), "parse_route_stage must reject empty stage");
}

void test_monolithic_vs_staged(const TempDir& tmp) {
    const Board board = make_test_board();
    RunSetup mono_setup;
    mono_setup.search.pitch = 100000;
    World mono_world(board);
    const RunReport mono_report = route_all(mono_world, mono_setup);
    require(mono_report.complete(), "monolithic test board must route completely: " + mono_report.summary(board));
    const std::vector<Item> mono_routed = mono_world.routed();
    const CheckReport mono_check = verify(board, mono_routed);
    require(mono_check.ok(), "monolithic test board must pass verify");

    const std::array<RouteStage, 7> stages{
        RouteStage::stubs,
        RouteStage::pairs,
        RouteStage::senses,
        RouteStage::first_pass,
        RouteStage::negotiate,
        RouteStage::pre_cleanup,
        RouteStage::complete,
    };

    std::string prev_ckpt;
    RunReport final_report;
    std::vector<Item> final_routed;

    for (std::size_t i = 0; i < stages.size(); ++i) {
        const RouteStage stage = stages[i];
        const std::string out_ckpt = (stage == RouteStage::complete)
            ? std::string{}
            : (tmp.dir / ("stage_" + route_stage_name(stage) + ".sgrc")).string();

        World staged_world(board);
        RunSetup setup;
        setup.search.pitch = 100000;
        setup.stop_after = stage;
        setup.checkpoint_in = prev_ckpt;
        setup.checkpoint_out = out_ckpt;
        const RunReport rep = route_all(staged_world, setup);

        for (const NetOutcome& o : rep.nets) {
            require(o.net != no_net, "staged report outcome must always have valid net");
        }

        if (stage != RouteStage::complete) {
            const auto [peek_stage, peek_order] = peek_route_checkpoint_header(out_ckpt);
            require(peek_stage == stage, "peek_route_checkpoint_header stage mismatch for " + route_stage_name(stage));
            require(peek_order == setup.order, "peek_route_checkpoint_header order mismatch");
            require(!staged_world.routed().empty(), "intermediate stage world should retain routed copper");
        } else {
            final_report = rep;
            final_routed = staged_world.routed();
        }
        prev_ckpt = out_ckpt;
    }

    require(final_report.complete(), "staged complete run must finish");
    require(routed_equal(mono_routed, final_routed), "staged routed items must be bit-identical to monolithic");
    require(reports_equal(mono_report, final_report), "staged RunReport must match monolithic RunReport");
    const CheckReport staged_check = verify(board, final_routed);
    require(staged_check.ok() == mono_check.ok(), "staged verify() result must match monolithic");
}

void test_cleanup_only() {
    const Board board = make_test_board();
    World world(board);
    RunSetup setup;
    setup.search.pitch = 100000;
    const RunReport initial = route_all(world, setup);
    require(initial.complete(), "initial route must complete");

    const std::vector<Item> base_routed = world.routed();
    World clean_world(board);
    for (const Item& it : base_routed) clean_world.add(it);

    Item dangling = track(board, 3, 0, {21000000, 11000000}, {21000000, 12500000});
    clean_world.add(dangling);

    RunSetup clean_setup;
    clean_setup.search.pitch = 100000;
    clean_setup.cleanup_only = true;
    const RunReport clean_report = route_all(clean_world, clean_setup);
    require(clean_report.complete(), "cleanup_only run must complete cleanly: " + clean_report.summary(board));
    const CheckReport check = verify(board, clean_world.routed());
    require(check.ok(), "cleanup_only output must pass verify");
}

void test_corrupt_and_mismatched_checkpoints(const TempDir& tmp) {
    const Board board = make_test_board();
    const std::string valid_path = (tmp.dir / "valid.sgrc").string();
    {
        World world(board);
        RunSetup setup;
        setup.search.pitch = 100000;
        setup.stop_after = RouteStage::pairs;
        setup.checkpoint_out = valid_path;
        (void)route_all(world, setup);
    }

    const auto expect_route_error = [](auto&& fn, const std::string& label) {
        bool threw = false;
        try {
            fn();
        } catch (const RouteError&) {
            threw = true;
        }
        require(threw, label + " must throw RouteError");
    };

    expect_route_error([&] { (void)peek_route_checkpoint_header((tmp.dir / "missing.sgrc").string()); },
                       "peek on missing file");
    expect_route_error([&] { (void)load_route_checkpoint((tmp.dir / "missing.sgrc").string()); },
                       "load on missing file");

    std::vector<std::uint8_t> raw;
    {
        std::ifstream in(valid_path, std::ios::binary | std::ios::ate);
        const auto sz = static_cast<std::size_t>(in.tellg());
        raw.resize(sz);
        in.seekg(0, std::ios::beg);
        in.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(sz));
    }
    require(raw.size() > 32, "valid checkpoint must have substantive payload");

    const std::string bad_magic_path = (tmp.dir / "bad_magic.sgrc").string();
    {
        std::vector<std::uint8_t> bad = raw;
        bad[0] = 'X';
        std::ofstream out(bad_magic_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bad.data()), static_cast<std::streamsize>(bad.size()));
    }
    expect_route_error([&] { (void)peek_route_checkpoint_header(bad_magic_path); }, "peek on bad magic");
    expect_route_error([&] { (void)load_route_checkpoint(bad_magic_path); }, "load on bad magic");

    const std::string trunc_hdr_path = (tmp.dir / "trunc_hdr.sgrc").string();
    {
        std::ofstream out(trunc_hdr_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(raw.data()), 6);
    }
    expect_route_error([&] { (void)peek_route_checkpoint_header(trunc_hdr_path); }, "peek on truncated header");
    expect_route_error([&] { (void)load_route_checkpoint(trunc_hdr_path); }, "load on truncated header");

    const std::string trunc_body_path = (tmp.dir / "trunc_body.sgrc").string();
    {
        std::ofstream out(trunc_body_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size() / 2));
    }
    expect_route_error([&] { (void)load_route_checkpoint(trunc_body_path); }, "load on truncated body");

    Board other_board = board;
    Item extra_pad = other_board.fixed.back();
    extra_pad.owner = "U9.9";
    extra_pad.shape = rectangle({23000000, 15000000, 23500000, 15500000});
    other_board.fixed.push_back(extra_pad);
    other_board.validate();

    expect_route_error([&] {
        World other_world(other_board);
        RunSetup setup;
        setup.search.pitch = 100000;
        setup.checkpoint_in = valid_path;
        (void)route_all(other_world, setup);
    }, "route_all with mismatched board checkpoint");
}

void test_prepare_readonly_and_parallel_guard_queries() {
    const Board board = make_test_board();
    World world(board);
    world.prepare_readonly();
    const Item probe = via(board, 3, {10000000, 8000000});
    const Item probe2 = via(board, 4, {12000000, 8000000});
    const bool ref_admit = world.pours_admit(probe);
    const bool ref_group = world.pours_admit_group({probe, probe2});
    const bool ref_quiet = world.guard_quiet(probe);
    const bool ref_hold = world.pour_holds(0);
    const bool ref_hold_added = world.pours_hold_added({probe});
    const bool ref_main = world.lands_on_main_plane(1, via(board, 0, {10000000, 8000000}));
    std::array<bool, 4> ok{true, true, true, true};
    std::vector<std::thread> threads;
    for (std::size_t t = 0; t < ok.size(); ++t) {
        threads.emplace_back([&, t] {
            for (int iter = 0; iter < 32; ++iter) {
                if (world.pours_admit(probe) != ref_admit ||
                    world.pours_admit_group({probe, probe2}) != ref_group ||
                    world.guard_quiet(probe) != ref_quiet ||
                    world.pour_holds(0) != ref_hold ||
                    world.pours_hold_added({probe}) != ref_hold_added ||
                    world.lands_on_main_plane(1, via(board, 0, {10000000, 8000000})) != ref_main) {
                    ok[t] = false;
                    return;
                }
            }
        });
    }
    for (std::thread& th : threads) th.join();
    for (const bool passed : ok) require(passed, "parallel readonly world/guard query mismatch");
}

}

int main() {
    const TempDir tmp;
    test_stage_names();
    test_monolithic_vs_staged(tmp);
    test_cleanup_only();
    test_corrupt_and_mismatched_checkpoints(tmp);
    test_prepare_readonly_and_parallel_guard_queries();
    std::cout << "route_checkpoint_contracts: ALL PASSED\n";
    return 0;
}
