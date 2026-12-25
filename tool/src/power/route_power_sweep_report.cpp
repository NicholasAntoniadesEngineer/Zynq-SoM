#include "route_power_sweep_internal.hpp"

#include <cmath>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace schgen::route::power_sweep_detail {
namespace {

std::string build_outcome_headline(const SweepContext& ctx, const Sweep& last, const TrackLaying& laying,
                                   const std::string& where) {
    const PowerSeedChoice& choice = last.choice;
    const PowerSeedTrial& chosen = choice.tried[choice.kept];
    const std::optional<Readiness>& readiness = last.ready[choice.kept];
    const std::string& own_fault_kept = last.faults[choice.kept];
    std::ostringstream text;
    text << std::fixed << std::setprecision(3);
    if (chosen.ample && chosen.held)
        text << "POWER SEEDS: kept power seed " << chosen.seed << ", the first of the " << ctx.power_seeds
             << " asked for whose plane is wide enough everywhere, whose rails left to tracks are laid and whose board is route ready ("
             << choice.tried.size() << " tried)";
    else if (!own_fault_kept.empty())
        text << "POWER SEEDS: FAILED: kept power seed " << chosen.seed << " of the " << ctx.power_seeds
             << " asked for, whose own planned copper breaks a rule, so that copper is not handed on: " << own_fault_kept;
    else if (laying.refused != no_net && laying.sensed.count(laying.refused) != 0)
        text << "POWER SEEDS: FAILED: kept power seed " << chosen.seed << " of the " << ctx.power_seeds
             << " asked for, and the sense tracks of " << net_name(ctx.board, laying.refused) << where << laying.why;
    else if (laying.refused != no_net)
        text << "POWER SEEDS: FAILED: kept power seed " << chosen.seed << " of the " << ctx.power_seeds
             << " asked for, and the copper of the rail " << net_name(ctx.board, laying.refused) << where << laying.why
             << "; nor can it have a pour";
    else if (chosen.ample && readiness)
        text << "POWER SEEDS: FAILED: no power seed of the " << ctx.power_seeds
             << " asked for leaves its planned board route ready with its rails' copper in place; kept power seed "
             << chosen.seed << ", whose route readiness check finds " << readiness->findings() << " findings: "
             << unready_text(*readiness);
    else
        text << "POWER SEEDS: none of the " << ctx.power_seeds
             << " power seeds asked for gives a plane wide enough everywhere; kept power seed " << chosen.seed
             << ", the one with the least copper missing (" << layout::to_mm(chosen.missing) << " mm in all)";
    if (!last.moved.empty())
        text << ", after " << last.moved.size() << " rails the power layer could not carry were moved to tracks on outer copper";
    if (!last.poured.empty())
        text << ", after " << last.poured.size() << " rails whose tracks could not be laid were given a pour";
    return text.str();
}

void format_sweep_tables(const SweepContext& ctx, const std::vector<Sweep>& sweeps, std::ostringstream& text,
                         std::ostringstream& timing) {
    for (std::size_t round = 0; round < sweeps.size(); ++round) {
        const Sweep& sweep = sweeps[round];
        if (sweeps.size() > 1)
            text << "sweep " << round << (round == 0 ? ": every rail on the power layer but those left to tracks\n"
                                                     : ": with the rails moved to tracks and given a pour in the sweeps before\n");
        text << "power seed | sharing growth | tight cell | copper missing mm | outcome | rails left to tracks | route ready\n";
        for (std::size_t index = 0; index < sweep.choice.tried.size(); ++index) {
            const PowerSeedTrial& trial = sweep.choice.tried[index];
            const TrackLaying& tracks = sweep.tracks[index];
            text << trial.seed << " | " << sweep.variants[index].press << " | " << sweep.variants[index].pinch << " | "
                 << layout::to_mm(trial.missing) << " | "
                 << (trial.ample ? std::string("wide enough everywhere") : "TOO NARROW: " + narrow_rails(ctx.board, sweep.laid[index]))
                 << " | ";
            if (!sweep.faults[index].empty()) text << "ITS OWN COPPER BREAKS A RULE, " << sweep.faults[index];
            else if (!tracks.tried) text << "not laid, as the plane is too narrow";
            else if (tracks.nets.empty() && tracks.refused == no_net) text << "none";
            else if (tracks.refused != no_net) text << "NOT LAID: " << net_name(ctx.board, tracks.refused) << ": " << tracks.why;
            else text << "laid";
            text << " | ";
            if (!sweep.ready[index]) text << "not checked";
            else if (sweep.ready[index]->ready()) text << "ready";
            else text << "NOT READY: " << sweep.ready[index]->findings() << " findings: " << unready_text(*sweep.ready[index]);
            text << (index == sweep.choice.kept ? " (kept)" : "") << "\n";
            timing << (sweeps.size() > 1 ? "sweep " + std::to_string(round) + " " : std::string())
                   << "power seed " << trial.seed << ": " << std::fixed << std::setprecision(1) << sweep.planning[index]
                   << " s planning the pours, " << sweep.tracks[index].seconds << " s laying the tracks, "
                   << sweep.judging[index] << " s checking readiness" << (index == sweep.choice.kept ? " (kept)" : "") << "\n";
        }
    }
}

void format_rail_sections(const SweepContext& ctx, const Sweep& last, const TrackLaying& laying, bool hopeless,
                          std::ostringstream& text) {
    if (!ctx.tracked.empty())
        text << "RAILS LEFT TO TRACKS: a rail whose stated current is all drawn at one pin carries it along one path, where a pour divides nothing; where its pour would have to be wider than a "
                "track sized for the same current by the same IPC-2221 table on outer copper, or than its class width, it gets no power layer and its tracks are laid here, on the planned board, "
                "before any other net, and kept as planned copper the router does not move; a rail whose tracks cannot be laid is given a pour\n";
    for (const auto& [net, rail] : ctx.tracked)
        text << "  " << net_name(ctx.board, net) << ": " << rail.amps << " A drawn at " << rail.pin << ", " << layout::to_mm(rail.pour)
             << " mm of pour against a " << layout::to_mm(rail.track) << " mm track"
             << (last.poured.count(net) != 0 ? "; given a pour, as its tracks could not be laid: " + last.poured.at(net) : std::string()) << "\n";
    if (!last.moved.empty())
        text << "RAILS MOVED TO OUTER COPPER: of the rails that the kept power seed of a sweep leaves narrower on their power layer than their current needs there, the one with the most width missing, if its whole current, the larger of what "
                "its pins feed and what they draw, which bounds the current along any stretch of a track tree between them, needs a narrower track on outer copper by the same IPC-2221 table (or its "
                "class width, when wider), gets no power layer; its tracks are laid here with the rails left to tracks, the route check measures them, and the power seeds are planned again without it\n";
    for (const auto& [net, rail] : last.moved)
        text << "  " << net_name(ctx.board, net) << " (sweep " << rail.sweep << "): " << layout::to_mm(rail.room) << " mm on "
             << ctx.board.rules.layers[rail.layer].name << " where " << layout::to_mm(rail.rail.pour) << " mm is needed; "
             << rail.rail.amps << " A from " << rail.rail.pin << " needs a " << layout::to_mm(rail.rail.track) << " mm track on outer copper\n";
    if (hopeless)
        text << "LAID BEFORE ANY POWER PLAN: the same rails and sense tracks laid on the board as it was handed to the planner, with no pour and no pin drop, which every power seed only adds copper to: "
             << net_name(ctx.board, laying.refused) << ": " << laying.why << "\n";
    const TrackLaying& planned_laying = last.tracks[last.choice.kept];
    if (!planned_laying.nets.empty()) {
        text << "PLANNED RAIL COPPER: the tracks and vias of the rails off the power layer, with their sense tracks, then the sense tracks of every other net, each taken on its own track to the pad it senses at, "
                "laid by the router on the planned board of the kept power seed with its pours and pin drops in place, before any other net, the rails needing the widest track first, each track as wide as its current needs; "
                "the router keeps this copper as it is, and the route check finds no fault in it, open nets aside, that the bare planned board does not have\n";
        for (const NetOutcome& net : planned_laying.nets)
            text << "  " << net_name(ctx.board, net.net) << ": "
                 << (planned_laying.sensed.count(net.net) != 0 ? std::to_string(net.joined) + " of " + std::to_string(net.links) + " sense tracks, its other connections left to the router"
                                                               : std::to_string(net.joined) + " of " + std::to_string(net.links) + " connections")
                 << ", " << std::setprecision(1) << net.length / layout::constants::nano_scale.value << " mm of track, "
                 << net.vias << " vias" << std::setprecision(3) << (net.failure.empty() ? std::string() : ", " + net.failure) << "\n";
    }
}

}

std::string drop_summary(const Board& board, const std::vector<PinDrop>& drops) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    out << "PLANNED PIN DROPS: " << drops.size()
        << " pins whose vias, dropped beside the pad, would leave their pour too narrow or could not land on it at all take their current along outer copper sized for it to vias "
           "within the width that current needs of the pad, where the pour has more room; the router keeps this copper as it is, and the plan above is measured from these vias\n";
    for (const PinDrop& drop : drops) {
        const Point first = drop.vias.front(), last = drop.vias.back();
        const double across = static_cast<double>(last.x - drop.from.x), down = static_cast<double>(last.y - drop.from.y);
        out << "  " << drop.pin << " (" << board.nets.at(static_cast<std::size_t>(drop.net)).name << "): " << drop.vias.size() << " vias from " << layout::to_mm(first.x) << ", "
            << layout::to_mm(first.y) << " along " << layout::to_mm(static_cast<Nm>(std::llround(std::hypot(across, down)))) << " mm of " << board.rules.layers.at(drop.face).name << " copper "
            << layout::to_mm(drop.width) << " mm wide; when chosen, " << layout::to_mm(drop.has) << " mm of the power layer around them where " << layout::to_mm(drop.needs) << " mm is needed\n";
    }
    return out.str();
}

std::string narrow_rails(const Board& board, const LaidPower& laid) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    for (const PowerPlan& plan : laid.plans)
        for (const RailReport& rail : plan.rails)
            if (rail.needed > 0)
                out << (out.tellp() > 0 ? "; " : "") << board.nets[static_cast<std::size_t>(rail.net)].name << " on " << board.rules.layers[plan.layer].name << " " << layout::to_mm(rail.corridor)
                    << " mm where " << layout::to_mm(rail.needed) << " mm is needed at " << layout::to_mm(rail.weakest.x) << ", " << layout::to_mm(rail.weakest.y);
    return out.str();
}

std::string planned_text(const std::string& board_text, const Board& board, const LaidPower& laid, bool with_drops) {
    std::string text = board_text;
    std::vector<PinDrop> drops;
    for (const PowerPlan& plan : laid.plans) {
        if (!plan.regions.empty() || !plan.voids.empty()) text = with_regions(text, board, plan);
        drops.insert(drops.end(), plan.drops.begin(), plan.drops.end());
    }
    drops.insert(drops.end(), laid.extra_drops.begin(), laid.extra_drops.end());
    if (with_drops && !drops.empty()) text = copper_into(text, board, drop_items(board, drops), dropped_family);
    if (with_drops && !laid.stitches.empty()) text = copper_into(text, board, laid.stitches, stitched_family);
    return text;
}

std::string unready_text(const Readiness& ready) {
    std::ostringstream out;
    for (const SplitPair& pair : ready.split)
        if (pair.hard()) out << (out.tellp() > 0 ? "; " : "") << "pair " << pair.pair << " split on " << pair.part;
    for (const ShutPad& shut : ready.shut) {
        std::vector<std::string> planned;
        for (const std::string& blocker : shut.blockers)
            if (blocker.find(planned_track) != std::string::npos || blocker.find(planned_sense) != std::string::npos ||
                blocker.find(planned_drop) != std::string::npos || blocker.find(planned_stitch) != std::string::npos)
                planned.push_back(blocker);
        out << (out.tellp() > 0 ? "; " : "") << shut.pin << " on " << shut.net << " shut in";
        for (std::size_t index = 0; index < planned.size(); ++index) out << (index == 0 ? " by " : ", ") << planned[index];
        if (planned.empty()) out << " with no planned copper among what it meets";
    }
    out << "; a pin shut in by planned copper needs exit room beside it in the layout";
    return out.str();
}

void populate_rail_lists(const Board& board, const std::map<int, TrackedRail>& tracked, RailPours& dst,
                         const std::map<int, MovedRail>& moved, const std::map<int, std::string>& poured,
                         const std::map<int, TrackedRail>& off) {
    dst.tracked_rails.clear();
    dst.moved_rails.clear();
    dst.poured_rails.clear();
    dst.off_rails.clear();
    for (const auto& [net, rail] : tracked) {
        (void)rail;
        dst.tracked_rails.push_back(net_name(board, net));
    }
    for (const auto& [net, rail] : moved) {
        (void)rail;
        dst.moved_rails.push_back(net_name(board, net));
    }
    for (const auto& [net, why] : poured) {
        (void)why;
        dst.poured_rails.push_back(net_name(board, net));
    }
    for (const auto& [net, rail] : off) {
        (void)rail;
        dst.off_rails.push_back(net_name(board, net));
    }
}

RailPours build_bare_failure_result(const SweepContext& ctx, const std::map<int, MovedRail>& moved,
                                    const std::map<int, std::string>& poured, const std::map<int, TrackedRail>& off,
                                    const TrackLaying& bare, double elapsed_seconds) {
    const std::string named_net = net_name(ctx.board, bare.refused);
    RailPours out{ctx.board_text, {}, false, 0, 0, ctx.power_seeds, 0, {}, {}};
    out.outcome = "POWER SEEDS: FAILED before any power seed was planned: the " +
                  std::string(bare.sensed.count(bare.refused) != 0 ? "sense tracks of " : "copper of ") + named_net +
                  " cannot be laid even on the board before any power plan, so no power seed can lay it: " + bare.why;
    std::ostringstream text;
    text << std::fixed << std::setprecision(1);
    text << out.outcome << "\nLAID BEFORE ANY POWER PLAN: the rails left to tracks and every sense track, laid on the board as it was handed to the planner, with no pour and no pin drop, which every power seed only adds copper to\n";
    std::ostringstream spent;
    spent << std::fixed << std::setprecision(1) << elapsed_seconds << " s laying before any power plan\n";
    out.timing = spent.str();
    for (const auto& [net, why] : poured) text << "  " << net_name(ctx.board, net) << ": given a pour, as its tracks cannot be laid " << why << "\n";
    text << "  " << named_net << ": " << bare.why << "\n";
    for (const std::string& name : ctx.layer_names) text << "POWER LAYER " << name << ": not planned, as no power seed can lay the copper above\n";
    out.report = text.str();
    populate_rail_lists(ctx.board, ctx.tracked, out, moved, poured, off);
    return out;
}

RailPours build_final_sweep_report(const SweepContext& ctx, const std::vector<Sweep>& sweeps, std::size_t best_sweep_idx) {
    const Sweep& last = sweeps[best_sweep_idx];
    const PowerSeedChoice& choice = last.choice;
    const PowerSeedTrial& chosen = choice.tried[choice.kept];
    const LaidPower& kept = last.laid[choice.kept];
    const bool hopeless = last.bare && last.bare->refused != no_net;
    const TrackLaying& laying = hopeless ? *last.bare : last.tracks[choice.kept];
    const std::string where = hopeless
        ? " cannot be laid even on the board before any power plan, so no power seed can lay it: "
        : " cannot be laid on its planned board: ";
    const std::optional<Readiness>& readiness = last.ready[choice.kept];
    const std::string& own_fault_kept = last.faults[choice.kept];
    RailPours out{chosen.held ? last.planned[choice.kept] : planned_text(ctx.board_text, ctx.board, kept, own_fault_kept.empty()),
                  {}, chosen.ample && chosen.held, chosen.seed, choice.tried.size(), ctx.power_seeds, chosen.missing, {},
                  chosen.ample && chosen.held ? readiness : std::optional<Readiness>{}};
    out.outcome = build_outcome_headline(ctx, last, laying, where);
    std::ostringstream text;
    text << std::fixed << std::setprecision(3) << out.outcome
         << "\n  power seed 0 is the reference planner; a power seed above 0 draws the order the rails are laid and settled in (A9), the order they are given a power layer and offered another (A10), the growth of the "
            "sharing charge (A11) and how much dearer a tight cell is (A12), each a SplitMix64 draw of the power seed and the axis; seeds are tried from 0 up and the first plane wide enough everywhere, whose rails "
            "left to tracks are laid on it and whose board is then route ready, is kept; else the one with the least copper missing, one whose rails are laid and route ready before one that is not, the lower seed on a tie\n";
    for (const auto& constant : splitmix_registry) text << "  constant " << constant.name << " = " << constant.value << ": " << constant.basis << "\n";
    for (const auto& constant : constants::power_seed_registry) text << "  constant " << constant.name << " = " << constant.value << ": " << constant.basis << "\n";
    for (const NamedConstant& constant : {constants::press_spread, constants::pinch_spread})
        text << "  constant " << constant.name << " = " << constant.value << ": " << constant.basis << "\n";
    std::ostringstream timing;
    format_sweep_tables(ctx, sweeps, text, timing);
    format_rail_sections(ctx, last, laying, hopeless, text);
    out.report = text.str();
    for (const PowerPlan& plan : kept.plans) out.report += plan.summary(ctx.board);
    std::vector<PinDrop> drops;
    for (const PowerPlan& plan : kept.plans) drops.insert(drops.end(), plan.drops.begin(), plan.drops.end());
    drops.insert(drops.end(), kept.extra_drops.begin(), kept.extra_drops.end());
    if (!drops.empty()) out.report += drop_summary(ctx.board, drops);
    if (!kept.moves.empty())
        out.report += "RAILS MOVED BETWEEN POWER LAYERS: a rail whose pour came out too narrow, or a neighbour over the same ground, is tried on another power layer and stays there when less copper is missing\n" + kept.moves;
    if (!kept.splits.empty()) out.report += "RAILS SPLIT ACROSS PARALLEL POWER LAYERS:\n" + kept.splits;
    if (readiness)
        out.report += std::string("ROUTE READINESS OF THE KEPT POWER SEED, with its pours, pin drops and rail copper in place: ") +
                      (readiness->ready() ? "ROUTE READY: PASS" : "ROUTE READY: FAIL, " + unready_text(*readiness)) + "\n";
    out.timing = timing.str();
    populate_rail_lists(ctx.board, ctx.tracked, out, last.moved, last.poured, last.off);
    return out;
}

}
