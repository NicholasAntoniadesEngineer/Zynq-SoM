#include "route_guard_internal.hpp"

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;
using Pin = GuardDetail::Pin;
using Join = GuardDetail::Join;
using CutKind = GuardDetail::CutKind;

struct CandidateLoad {
    const PourLoad* load = nullptr;
    CutKind kind = CutKind::draw;
    std::size_t pin_pad = 0;
    std::vector<std::size_t> cells;
};

struct LoadSpec {
    CutKind kind = CutKind::draw;
    std::size_t pin_pad = 0;
    double amps = 0.0;
    Nm full_need = 0;
    std::size_t need = 0, cap = 0;
    std::vector<std::size_t> cells, opposite_pins;
};

void share_side_room(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& side, std::vector<std::size_t>& room) {
    room.clear();
    if (side.empty()) {
        if (!judge.merged_cells.empty()) room.push_back(judge.cap);
        return;
    }
    double whole = 0;
    for (const std::size_t pin : side) whole += std::abs(pour.pins[pin].amps);
    for (const std::size_t pin : side)
        room.push_back(pour.pins[pin].landed ? judge.cap
                                             : std::max<std::size_t>(1, static_cast<std::size_t>(std::ceil(static_cast<double>(judge.cap) * std::abs(pour.pins[pin].amps) / whole))));
}

bool reland_pins(const Islands& islands, const std::map<std::size_t, const PourLoad*>& holding,
                 const ViaKind& kind, Nm coarse, Pour& pour, std::vector<char>& moved, std::vector<char>& pin_changed) {
    bool changed = false;
    for (std::size_t pin_idx = 0; pin_idx < pour.pins.size(); ++pin_idx) {
        Pin& pin = pour.pins[pin_idx];
        std::vector<std::size_t> landed;
        double landed_amps = 0.0;
        double target_amps = std::abs(pin.amps);
        const auto found = pin.pads.empty() ? holding.end() : holding.find(pin.pads.front());
        if (found != holding.end()) {
            target_amps = std::max(target_amps, std::abs(found->second->amps));
            for (const Item* item : found->second->drills) {
                if (item->first > pour.layer || pour.layer > item->last) continue;
                const std::vector<std::size_t> under = islands.under(*item);
                if (std::find(under.begin(), under.end(), pour.island) == under.end()) continue;
                landed_amps += drill_amps(*item, kind.drill);
                const std::vector<std::size_t> cells = GuardDetail::marked(pour.picture, item->shape, coarse);
                landed.insert(landed.end(), cells.begin(), cells.end());
            }
        }
        const bool whole = pin.settled || (!landed.empty() && landed_amps >= target_amps);
        if (landed.empty()) {
            if (pin.settled) continue;
            landed.insert(landed.end(), pin.band.begin(), pin.band.end());
        }
        std::sort(landed.begin(), landed.end());
        landed.erase(std::unique(landed.begin(), landed.end()), landed.end());
        if (landed == pin.cells && whole == pin.landed) continue;
        pin.landed = whole;
        for (const std::size_t at : pin.cells) moved[at] = 1;
        for (const std::size_t at : landed) moved[at] = 1;
        pin.cells = std::move(landed);
        pin_changed[pin_idx] = 1;
        changed = true;
    }
    return changed;
}

bool reland_anchors(const World& world, const Islands& islands, Nm coarse, Pour& pour, std::vector<char>& moved) {
    std::vector<std::vector<std::size_t>> new_anchors;
    for (const Join& join : pour.joins) {
        if (!join.applied) continue;
        const Item& item = world.item(join.id);
        if (!drilled_item(item) || item.first > pour.layer || pour.layer > item.last) continue;
        const std::vector<std::size_t> under = islands.under(item);
        if (std::find(under.begin(), under.end(), pour.island) == under.end()) continue;
        std::vector<std::size_t> cells = GuardDetail::marked(pour.picture, item.shape, coarse);
        if (cells.empty()) continue;
        std::sort(cells.begin(), cells.end());
        cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
        new_anchors.push_back(std::move(cells));
    }
    if (new_anchors == pour.anchors) return false;
    for (const std::vector<std::size_t>& anchor : pour.anchors)
        for (const std::size_t at : anchor) moved[at] = 1;
    for (const std::vector<std::size_t>& anchor : new_anchors)
        for (const std::size_t at : anchor) moved[at] = 1;
    pour.anchors = std::move(new_anchors);
    return true;
}

std::vector<CandidateLoad> collect_merged_candidates(const World& world, const Islands& islands, const std::vector<PourLoad>& loads,
                                                     Nm coarse, const Pour& pour, double& live_fed, double& live_drawn) {
    std::unordered_map<std::size_t, std::size_t> pin_by_pad;
    for (std::size_t pin_idx = 0; pin_idx < pour.pins.size(); ++pin_idx)
        for (const std::size_t pad_id : pour.pins[pin_idx].pads) pin_by_pad[pad_id] = pin_idx;
    std::vector<CandidateLoad> candidates;
    live_fed = 0.0;
    live_drawn = 0.0;
    const double eps = constants::parallel_ratio_eps.value;
    for (const PourLoad& load : loads) {
        if (load.amps == 0) continue;
        std::vector<std::size_t> real_cells;
        for (const Item* item : load.drills) {
            if (item->first > pour.layer || pour.layer > item->last) continue;
            const std::vector<std::size_t> under = islands.under(*item);
            if (std::find(under.begin(), under.end(), pour.island) == under.end()) continue;
            const std::vector<std::size_t> cells = GuardDetail::marked(pour.picture, item->shape, coarse);
            real_cells.insert(real_cells.end(), cells.begin(), cells.end());
        }
        double max_member_amps = 0.0;
        bool touches_pour_pins = false;
        std::size_t min_pad_id = std::numeric_limits<std::size_t>::max();
        for (const Item* pad : load.pads) {
            const std::size_t pad_id = static_cast<std::size_t>(pad - &world.item(0));
            min_pad_id = std::min(min_pad_id, pad_id);
            const auto it = pin_by_pad.find(pad_id);
            if (it != pin_by_pad.end()) {
                touches_pour_pins = true;
                max_member_amps = std::max(max_member_amps, std::abs(pour.pins[it->second].amps));
            }
        }
        if (!real_cells.empty() || touches_pour_pins) {
            if (load.amps > 0) live_fed += load.amps;
            else live_drawn += std::abs(load.amps);
        }
        if (real_cells.empty() || min_pad_id == std::numeric_limits<std::size_t>::max()) continue;
        if (std::abs(load.amps) <= max_member_amps * (1.0 + eps)) continue;
        std::sort(real_cells.begin(), real_cells.end());
        real_cells.erase(std::unique(real_cells.begin(), real_cells.end()), real_cells.end());
        candidates.push_back({&load, load.amps < 0 ? CutKind::draw : CutKind::feed, min_pad_id, std::move(real_cells)});
    }
    return candidates;
}

std::vector<LoadSpec> collect_merged_load_specs(const World& world, const Islands& islands, const std::vector<PourLoad>& loads,
                                              const std::map<std::size_t, const PourLoad*>& holding, Nm coarse, const Pour& pour) {
    double live_fed = 0.0, live_drawn = 0.0;
    std::vector<CandidateLoad> candidates = collect_merged_candidates(world, islands, loads, coarse, pour, live_fed, live_drawn);
    std::vector<LoadSpec> specs;
    for (CandidateLoad& cand : candidates) {
        const double opp = cand.kind == CutKind::draw ? live_fed : live_drawn;
        const double amps = std::min(std::abs(cand.load->amps), opp);
        const Nm full = width_for(amps, pour.copper, pour.inner);
        const Nm needs = pour.share_ratio < 1.0 ? static_cast<Nm>(std::ceil(static_cast<double>(full) * pour.share_ratio)) : full;
        if (needs <= pour.least) continue;
        const std::vector<std::size_t>& raw_opp = cand.kind == CutKind::draw ? pour.feed_pins : pour.draw_pins;
        std::vector<std::size_t> opp_pins;
        opp_pins.reserve(raw_opp.size());
        for (const std::size_t p : raw_opp) {
            if (pour.pins[p].pads.empty()) continue;
            const auto found = holding.find(pour.pins[p].pads.front());
            if (found != holding.end() && found->second == cand.load) continue;
            opp_pins.push_back(p);
        }
        if (opp_pins.empty()) continue;
        const std::size_t need = cells_for(needs, coarse);
        specs.push_back({cand.kind, cand.pin_pad, amps, full, need, need + pour.slack, std::move(cand.cells), std::move(opp_pins)});
    }
    std::sort(specs.begin(), specs.end(), [](const LoadSpec& a, const LoadSpec& b) {
        return std::tie(a.kind, a.pin_pad) < std::tie(b.kind, b.pin_pad);
    });
    return specs;
}

bool merged_specs_match(const std::vector<LoadSpec>& specs, const std::vector<Judge>& merged_judges) {
    if (specs.size() != merged_judges.size()) return false;
    for (std::size_t i = 0; i < specs.size(); ++i) {
        const LoadSpec& s = specs[i];
        const Judge& j = merged_judges[i];
        const std::vector<std::size_t>& opp = s.kind == CutKind::draw ? j.from : j.to;
        const std::vector<std::size_t>& empty_side = s.kind == CutKind::draw ? j.to : j.from;
        if (j.kind != s.kind || j.pin_pad != s.pin_pad || j.need != s.need || j.cap != s.cap ||
            j.full_need != s.full_need || !empty_side.empty() || opp != s.opposite_pins || j.merged_cells != s.cells)
            return false;
    }
    return true;
}

void apply_merged_load_specs(const PourGuard& guard, std::vector<LoadSpec>& specs, Pour& pour, std::vector<char>& moved) {
    const std::size_t cell_count = pour.picture.copper.size();
    for (const Judge& old_mj : pour.merged_judges)
        for (std::size_t at = 0; at < cell_count; ++at)
            if (old_mj.used[at] || old_mj.source_of[at] != none || old_mj.sink_of[at] != none) moved[at] = 1;
    pour.merged_judges.clear();
    for (LoadSpec& s : specs) {
        Judge one;
        one.full_need = s.full_need;
        one.amps = s.amps;
        one.kind = s.kind;
        one.pin_pad = s.pin_pad;
        one.need = s.need;
        one.cap = s.cap;
        if (s.kind == CutKind::draw) one.from = std::move(s.opposite_pins);
        else one.to = std::move(s.opposite_pins);
        one.merged_cells = std::move(s.cells);
        one.used.assign(cell_count, 0);
        one.feeder.assign(cell_count, none);
        one.outlet.assign(cell_count, none);
        one.path.assign(cell_count, none);
        one.after.assign(cell_count, none);
        GuardDetail::share_judge(guard, pour, one);
        GuardDetail::place_judge(guard, pour, one);
        one.emitted.assign(one.from.empty() ? std::size_t{1} : one.from.size(), 0);
        one.absorbed.assign(one.to.empty() ? std::size_t{1} : one.to.size(), 0);
        for (const std::size_t at : one.merged_cells) moved[at] = 1;
        pour.merged_judges.push_back(std::move(one));
    }
}

}

void GuardDetail::update_pin_roles(Pour& pour) {
    pour.pin_role.assign(pour.picture.copper.size(), 0);
    for (const Pin& pin : pour.pins) {
        const std::uint8_t bit = pin.amps > 0 ? role_feed : (pin.amps < 0 ? role_draw : std::uint8_t{0});
        if (bit == 0) continue;
        for (const std::size_t at : pin.cells) pour.pin_role[at] |= bit;
    }
    for (const Judge& mj : pour.merged_judges) {
        const std::uint8_t bit = mj.kind == CutKind::feed ? role_feed : role_draw;
        for (const std::size_t at : mj.merged_cells) pour.pin_role[at] |= bit;
    }
    for (const std::vector<std::size_t>& anchor : pour.anchors)
        for (const std::size_t at : anchor) pour.pin_role[at] |= role_anchor;
}

void PourGuard::place(const Pour& pour, Judge& judge) const {
    judge.source_of.assign(pour.picture.copper.size(), none);
    judge.sink_of.assign(pour.picture.copper.size(), none);
    if (judge.from.empty() && !judge.merged_cells.empty()) {
        for (const std::size_t at : judge.merged_cells) judge.source_of[at] = 0;
    } else {
        for (std::size_t slot = 0; slot < judge.from.size(); ++slot)
            for (const std::size_t at : pour.pins[judge.from[slot]].cells) judge.source_of[at] = static_cast<std::int32_t>(slot);
    }
    if (judge.to.empty() && !judge.merged_cells.empty()) {
        for (const std::size_t at : judge.merged_cells)
            if (judge.source_of[at] == none) judge.sink_of[at] = 0;
    } else {
        for (std::size_t slot = 0; slot < judge.to.size(); ++slot)
            for (const std::size_t at : pour.pins[judge.to[slot]].cells)
                if (judge.source_of[at] == none) judge.sink_of[at] = static_cast<std::int32_t>(slot);
    }
}

void PourGuard::share(const Pour& pour, Judge& judge) const {
    share_side_room(pour, judge, judge.from, judge.source_room);
    share_side_room(pour, judge, judge.to, judge.sink_room);
}

bool PourGuard::reland(Pour& pour, std::vector<char>& moved, std::vector<char>& pin_changed, bool& anchors_changed, bool& merged_changed) const {
    pin_changed.assign(pour.pins.size(), 0);
    anchors_changed = false;
    merged_changed = false;
    const Board& board = world_.board();
    const std::vector<PourLoad> loads = loads_of(pour.net, true);
    std::map<std::size_t, const PourLoad*> holding;
    for (const PourLoad& load : loads)
        for (const Item* pad : load.pads) holding[static_cast<std::size_t>(pad - &world_.item(0))] = &load;
    const Islands& islands = *island_refs_.at(pour.layer);
    const Nm coarse = static_cast<Nm>(constants::current_cell.value);
    const ViaKind& kind = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(pour.net)].net_class].via];
    bool changed = reland_pins(islands, holding, kind, coarse, pour, moved, pin_changed);
    if (reland_anchors(world_, islands, coarse, pour, moved)) {
        anchors_changed = true;
        changed = true;
    }
    std::vector<LoadSpec> specs = collect_merged_load_specs(world_, islands, loads, holding, coarse, pour);
    if (!merged_specs_match(specs, pour.merged_judges)) {
        apply_merged_load_specs(*this, specs, pour, moved);
        merged_changed = true;
        changed = true;
    }
    if (changed) GuardDetail::update_pin_roles(pour);
    return changed;
}

}
