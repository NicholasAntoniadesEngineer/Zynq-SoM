#include "route_guard_internal.hpp"

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;
using Tile = GuardDetail::Tile;
using Site = GuardDetail::Site;
using CutDigest = GuardDetail::CutDigest;
using DigestCut = GuardDetail::DigestCut;
using BlockVerdict = GuardDetail::BlockVerdict;
using ParallelLeg = GuardDetail::ParallelLeg;
using ParallelSiteKey = GuardDetail::ParallelSiteKey;

}

PourGuard::Tile& PourGuard::tile_of(Pour& pour, const Site& key) const {
    const Nm side = static_cast<Nm>(constants::verdict_tile.value) * pour.picture.step;
    if (pour.tiles.empty()) {
        pour.tile_columns = (pour.picture.columns * pour.picture.step + side - 1) / side;
        pour.tile_rows = (pour.picture.rows * pour.picture.step + side - 1) / side;
        pour.tiles.resize(static_cast<std::size_t>(pour.tile_columns * pour.tile_rows));
    }
    const Nm column = std::clamp<Nm>(floor_of(key.x - pour.picture.origin.x, side), 0, pour.tile_columns - 1);
    const Nm row = std::clamp<Nm>(floor_of(key.y - pour.picture.origin.y, side), 0, pour.tile_rows - 1);
    return pour.tiles[static_cast<std::size_t>(row * pour.tile_columns + column)];
}

PourGuard::CutDigest PourGuard::digest_of(const std::vector<std::size_t>& cells) {
    std::uint64_t h1 = splitmix_gamma.value;
    std::uint64_t h2 = splitmix_second.value;
    for (const std::size_t at : cells) {
        const std::uint64_t v = static_cast<std::uint64_t>(at);
        h1 = splitmix(h1 ^ v);
        h2 = splitmix(h2 + (v ^ splitmix_first.value));
    }
    return {h1, h2, static_cast<std::uint32_t>(cells.size())};
}

void PourGuard::cache_digest_cut(Tile& tile, const Pour& pour, const CutDigest& digest, const std::vector<std::size_t>& cells, Point origin, Nm radius, bool kept) const {
    if (tile.digest_cuts.size() >= static_cast<std::size_t>(constants::tile_digest_cuts_cap.value)) return;
    Box centres{origin.x, origin.y, origin.x, origin.y};
    for (const std::size_t at : cells) {
        const Point centre = pour.picture.centre(at);
        centres = layout::united(centres, Box{centre.x, centre.y, centre.x, centre.y});
    }
    GuardDetail::note_tile_extent(tile, centres, radius);
    tile.digest_cuts.emplace(digest, DigestCut{centres, kept});
}

std::vector<std::size_t> PourGuard::pierced_unblocked(const Pour& pour, const Item& hole) const {
    std::vector<std::size_t> cells = pierced(pour.picture, hole, pour.reach);
    cells.erase(std::remove_if(cells.begin(), cells.end(), [&](std::size_t at) { return pour.blocked[at] > 0; }), cells.end());
    return cells;
}

void PourGuard::fill_pierced_unblocked_group(const Pour& pour, const std::vector<Item>& holes, std::vector<std::size_t>& cells) const {
    cells.clear();
    for (const Item& hole : holes) {
        if (!drilled_item(hole) || !touches(pour, hole)) continue;
        const std::vector<std::size_t> part = pierced(pour.picture, hole, pour.reach);
        for (const std::size_t at : part)
            if (pour.blocked[at] == 0) cells.push_back(at);
    }
    std::sort(cells.begin(), cells.end());
    cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
}

void PourGuard::fill_pierced_group(const Pour& pour, const std::vector<Item>& holes, std::vector<std::size_t>& cells) const {
    cells.clear();
    for (const Item& hole : holes) {
        if (!drilled_item(hole) || !touches(pour, hole)) continue;
        const std::vector<std::size_t> part = pierced(pour.picture, hole, pour.reach);
        cells.insert(cells.end(), part.begin(), part.end());
    }
    std::sort(cells.begin(), cells.end());
    cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
}

std::vector<std::size_t> PourGuard::pierced_unblocked_group(const Pour& pour, const std::vector<Item>& holes) const {
    std::vector<std::size_t> cells;
    fill_pierced_unblocked_group(pour, holes, cells);
    return cells;
}

bool GuardDetail::check_single_pour_block_safe(const PourGuard& guard, Pour& pour, const Item& env, Point center) {
    const Nm side = static_cast<Nm>(constants::verdict_block.value) * pour.picture.step;
    Item block = env;
    block.shape.core[0] = {pour.picture.origin.x + floor_of(center.x - pour.picture.origin.x, side) * side + side / 2,
                           pour.picture.origin.y + floor_of(center.y - pour.picture.origin.y, side) * side + side / 2};
    block.shape.radius += static_cast<Nm>(std::ceil(static_cast<double>(side) * constants::diagonal_share.value));
    const Site block_key{block.shape.core[0].x, block.shape.core[0].y, block.shape.radius};
    Tile& block_tile = guard.tile_of(pour, block_key);
    const auto block_found = block_tile.block_safe.find(block_key);
    if (block_found != block_tile.block_safe.end()) return block_found->second.safe;
    const std::vector<std::size_t> block_cells = guard.pierced_unblocked(pour, block);
    bool local_only = false;
    const bool safe = guard.keeps_zero_reroute(pour, block_cells, &local_only);
    note_tile_extent(block_tile, Box{block_key.x, block_key.y, block_key.x, block_key.y}, block_key.radius);
    block_tile.block_safe.emplace(block_key, BlockVerdict{safe, local_only});
    return safe;
}

bool GuardDetail::check_parallel_block_safe(const PourGuard& guard, const Item& env, Point center, Nm step,
                                            std::size_t first, std::size_t last, int cache_net) {
    const Nm side = static_cast<Nm>(constants::verdict_block.value) * step;
    Item block = env;
    block.net = cache_net;
    block.shape.core[0] = {floor_of(center.x, side) * side + side / 2, floor_of(center.y, side) * side + side / 2};
    block.shape.radius += static_cast<Nm>(std::ceil(static_cast<double>(side) * constants::diagonal_share.value));
    const ParallelSiteKey block_key{block.shape.core[0].x, block.shape.core[0].y, block.shape.radius,
                                    static_cast<std::int64_t>(first), static_cast<std::int64_t>(last), static_cast<std::int64_t>(cache_net)};
    const auto block_found = guard.parallel_block_safe_.find(block_key);
    if (block_found != guard.parallel_block_safe_.end()) return block_found->second;
    const bool safe = guard.parallel_zero_reroute_safe(block);
    guard.parallel_block_safe_.emplace(block_key, safe);
    return safe;
}

bool PourGuard::admits(const Item& drilled) {
    std::lock_guard<std::mutex> lock(query_mu_);
    return admits_single(drilled);
}

bool PourGuard::admits_pour_single(Pour& pour, const Item& drilled) const {
    refresh(pour);
    const auto checked = [&](const Item& hole, bool kept) {
        if (verify_ && keeps(pour, hole) != kept)
            throw RouteError("route: the pour guard's cached verdict for a hole at " + std::to_string(layout::to_mm(hole.shape.core[0].x)) + "," +
                             std::to_string(layout::to_mm(hole.shape.core[0].y)) + " differs from the verdict judged again");
        return kept;
    };
    const Site key{drilled.shape.core[0].x, drilled.shape.core[0].y, drilled.shape.radius};
    Tile& tile = tile_of(pour, key);
    if (drilled.shape.count == 1) {
        const auto found = tile.verdicts.find(key);
        if (found != tile.verdicts.end()) return checked(drilled, found->second);
        if (GuardDetail::check_single_pour_block_safe(*this, pour, drilled, {key.x, key.y}))
            return checked(drilled, true);
    } else {
        const auto found = tile.verdicts.find(key);
        if (found != tile.verdicts.end()) return checked(drilled, found->second);
    }
    const std::vector<std::size_t> cells = pierced_unblocked(pour, drilled);
    const CutDigest digest = digest_of(cells);
    const auto shared = tile.digest_cuts.find(digest);
    bool kept = false;
    if (shared != tile.digest_cuts.end()) {
        kept = checked(drilled, shared->second.kept);
    } else {
        kept = keeps(pour, cells);
        cache_digest_cut(tile, pour, digest, cells, {key.x, key.y}, key.radius, kept);
    }
    GuardDetail::note_tile_extent(tile, Box{key.x, key.y, key.x, key.y}, key.radius);
    tile.verdicts.emplace(key, kept);
    return kept;
}

bool PourGuard::admits_single(const Item& drilled) const {
    if (!drilled_item(drilled)) return true;
    discover();
    std::vector<std::size_t>& touched_pours = scratch_.group_touched_pours;
    std::vector<std::size_t>& touched_groups = scratch_.group_touched_groups;
    touched_pours.clear();
    touched_groups.clear();
    for (std::size_t pour_idx = 0; pour_idx < pours_.size(); ++pour_idx) {
        Pour& pour = pours_[pour_idx];
        if (!touches(pour, drilled)) continue;
        if (pour.parallel) {
            touched_pours.push_back(pour_idx);
            for (const Judge& judge : pour.judges)
                if (judge.group.has_value()) touched_groups.push_back(*judge.group);
            continue;
        }
        if (!admits_pour_single(pour, drilled)) return false;
    }
    if (touched_pours.empty()) return true;
    GuardDetail::refresh_touched_pours_and_groups(*this, touched_pours, touched_groups);
    if (drilled.shape.count != 1) return keeps_parallel(drilled, touched_pours, touched_groups);
    const int cache_net = parallel_nets_.count(drilled.net) != 0 ? drilled.net : no_net;
    const ParallelSiteKey site_key{drilled.shape.core[0].x, drilled.shape.core[0].y, drilled.shape.radius,
                                   static_cast<std::int64_t>(drilled.first), static_cast<std::int64_t>(drilled.last), static_cast<std::int64_t>(cache_net)};
    const auto check_parallel = [&](bool kept) {
        if (verify_ && keeps_parallel(drilled, touched_pours, touched_groups) != kept)
            throw RouteError("route: the pour guard's cached parallel verdict for a hole at " + std::to_string(layout::to_mm(drilled.shape.core[0].x)) + "," +
                             std::to_string(layout::to_mm(drilled.shape.core[0].y)) + " differs from the verdict judged again");
        return kept;
    };
    const auto found = parallel_verdicts_.find(site_key);
    if (found != parallel_verdicts_.end()) return check_parallel(found->second);
    if (GuardDetail::check_parallel_block_safe(*this, drilled, drilled.shape.core[0], pours_[touched_pours.front()].picture.step,
                                               drilled.first, drilled.last, cache_net))
        return check_parallel(true);
    const bool kept = keeps_parallel(drilled, touched_pours, touched_groups);
    parallel_verdicts_.emplace(site_key, kept);
    return kept;
}

bool PourGuard::quiet(const Item& drilled) {
    std::lock_guard<std::mutex> lock(query_mu_);
    if (!drilled_item(drilled)) return true;
    discover();
    for (Pour& pour : pours_) {
        if (!touches(pour, drilled)) continue;
        if (!settle(pour)) return false;
        if (!pour.parallel) continue;
        for (const Judge& judge : pour.judges) {
            if (!judge.group.has_value()) continue;
            for (const ParallelLeg& leg : groups_[*judge.group].legs)
                if (!settle(pours_[leg.pour])) return false;
        }
        for (const Judge& mj : pour.merged_judges) {
            if (!mj.group.has_value()) continue;
            for (const ParallelLeg& leg : merged_groups_[*mj.group].legs)
                if (!settle(pours_[leg.pour])) return false;
        }
    }
    return true;
}

}
