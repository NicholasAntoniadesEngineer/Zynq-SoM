#include "route_guard_internal.hpp"

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;
using Overlay = GuardDetail::Overlay;
using Mark = GuardDetail::Mark;
using Scratch = GuardDetail::Scratch;

struct WindowBounds {
    Nm low_column = 0;
    Nm low_row = 0;
    Nm high_column = -1;
    Nm high_row = -1;
    Nm columns = 0;
    std::size_t count = 0;
    std::uint32_t hole_tag = 0;

    bool in_window(std::size_t at) const {
        const Nm column = static_cast<Nm>(at) % columns, row = static_cast<Nm>(at) / columns;
        return column >= low_column && column <= high_column && row >= low_row && row <= high_row;
    }
};

Overlay& ensure_overlay(Scratch& work, const Judge& judge, const WindowBounds& win, std::uint32_t ov_epoch, std::size_t at) {
    if (work.ov_stamp[at] != ov_epoch) {
        work.ov_stamp[at] = ov_epoch;
        const std::int32_t f = judge.feeder[at];
        const std::int32_t cf = (f != none && win.in_window(static_cast<std::size_t>(f))) ? f : none;
        work.ov[at] = Overlay{cf, static_cast<std::uint8_t>(judge.used[at] != 0 ? 1 : 0), 0, 0};
    }
    return work.ov[at];
}

bool trace_single_window_chain(const World& world, const Pour& pour, const Judge& judge, const WindowBounds& win,
                               Scratch& work, std::size_t inside, std::size_t holed,
                               bool unwind_endpoints, bool& unwound_any) {
    std::vector<std::size_t>& chain = work.chain;
    const auto in_hole = [&](std::size_t at) { return work.holed[at] == win.hole_tag; };
    chain.assign(1, inside);
    for (std::int32_t at = judge.feeder[inside]; at != none && judge.used[static_cast<std::size_t>(at)] && win.in_window(static_cast<std::size_t>(at)) && chain.size() <= win.count;
         at = judge.feeder[static_cast<std::size_t>(at)])
        chain.push_back(static_cast<std::size_t>(at));
    const bool from_source = judge.feeder[chain.back()] != none && !judge.used[static_cast<std::size_t>(judge.feeder[chain.back()])];
    std::reverse(chain.begin(), chain.end());
    for (std::int32_t at = judge.after[inside]; at != none && win.in_window(static_cast<std::size_t>(at)) && chain.size() <= win.count; at = judge.after[static_cast<std::size_t>(at)])
        chain.push_back(static_cast<std::size_t>(at));
    if (chain.size() > win.count)
        throw RouteError("route: the pour guard's current paths on " + world.board().nets[static_cast<std::size_t>(pour.net)].name + " on " + world.board().rules.layers[pour.layer].name + " run round in a loop");
    const bool to_sink = judge.after[chain.back()] == none;
    std::size_t begin = chain.size(), end = 0, found = 0;
    for (std::size_t index = 0; index < chain.size(); ++index)
        if (in_hole(chain[index])) {
            begin = std::min(begin, index);
            end = index + 1;
            ++found;
        }
    const bool source_holed = from_source && in_hole(static_cast<std::size_t>(judge.feeder[chain.front()]));
    const bool sink_holed = to_sink && judge.outlet[chain.back()] != none && in_hole(static_cast<std::size_t>(judge.outlet[chain.back()]));
    if (source_holed) begin = 0;
    if (found == 0) end = begin;
    if (sink_holed) end = chain.size();
    found += static_cast<std::size_t>(source_holed) + static_cast<std::size_t>(sink_holed);
    if (found < holed || (begin == 0 && !from_source) || (end == chain.size() && !to_sink)) return false;
    if (unwind_endpoints) {
        if (begin > 0 && from_source && judge.feeder[chain.front()] != none && win.in_window(static_cast<std::size_t>(judge.feeder[chain.front()]))) {
            begin = 0;
            unwound_any = true;
        }
        if (end < chain.size() && to_sink && judge.outlet[chain.back()] != none && win.in_window(static_cast<std::size_t>(judge.outlet[chain.back()]))) {
            end = chain.size();
            unwound_any = true;
        }
    }
    for (std::size_t index = begin; index < end; ++index)
        if (win.in_window(chain[index])) work.cut_cells.push_back(chain[index]);
    if (begin == 0) ++work.free_source[static_cast<std::size_t>(judge.source_of[static_cast<std::size_t>(judge.feeder[chain.front()])])];
    else work.lim_starts.push_back(chain[begin - 1]);
    if (end == chain.size()) ++work.free_sink[static_cast<std::size_t>(judge.sink_of[static_cast<std::size_t>(judge.outlet[chain.back()])])];
    else work.lim_ends.push_back(chain[end]);
    return true;
}

bool trace_cut_chains_window(const World& world, const Pour& pour, const Judge& judge, const WindowBounds& win,
                             Scratch& work, bool unwind_endpoints, bool& unwound_any) {
    unwound_any = false;
    work.free_source.assign(judge.source_room.size(), 0);
    work.free_sink.assign(judge.sink_room.size(), 0);
    work.cut_cells.clear();
    work.lim_starts.clear();
    work.lim_ends.clear();
    for (std::size_t group = 0; group < work.crossing.size();) {
        std::size_t following = group;
        while (following < work.crossing.size() && work.crossing[following].first == work.crossing[group].first) ++following;
        const std::size_t inside = work.crossing[group].second, holed = following - group;
        group = following;
        if (!trace_single_window_chain(world, pour, judge, win, work, inside, holed, unwind_endpoints, unwound_any)) return false;
    }
    if (unwind_endpoints && !unwound_any) return false;
    for (const auto& [from, to] : judge.direct)
        if (work.holed[from] == win.hole_tag || work.holed[to] == win.hole_tag) {
            ++work.free_source[static_cast<std::size_t>(judge.source_of[from])];
            ++work.free_sink[static_cast<std::size_t>(judge.sink_of[to])];
        }
    return true;
}

std::uint32_t build_reroute_overlay_starts(const Pour& pour, const Judge& judge, const WindowBounds& win, Scratch& work) {
    if (++work.ov_epoch == 0) {
        std::fill(work.ov_stamp.begin(), work.ov_stamp.end(), 0);
        work.ov_epoch = 1;
    }
    const std::uint32_t ov_epoch = work.ov_epoch;
    for (const std::size_t at : work.cut_cells) {
        Overlay& o = ensure_overlay(work, judge, win, ov_epoch, at);
        o.used = 0;
        o.feeder = none;
    }
    for (const std::size_t at : work.lim_starts) ensure_overlay(work, judge, win, ov_epoch, at).limited_start = 1;
    for (const std::size_t at : work.lim_ends) {
        Overlay& o = ensure_overlay(work, judge, win, ov_epoch, at);
        o.limited_end = 1;
        o.feeder = none;
    }
    work.starts.clear();
    for (const std::size_t at : work.lim_starts) work.starts.push_back(static_cast<std::uint32_t>(at));
    const IslandPicture& picture = pour.picture;
    const auto add_source_cells = [&](const std::vector<std::size_t>& src_cells, std::size_t slot) {
        if (work.free_source[slot] == 0) return;
        const std::int32_t slot_id = static_cast<std::int32_t>(slot);
        for (const std::size_t at : src_cells)
            if (judge.source_of[at] == slot_id && win.in_window(at) && picture.copper[at] && pour.blocked[at] == 0 && work.holed[at] != win.hole_tag)
                work.starts.push_back(static_cast<std::uint32_t>(at));
    };
    if (judge.from.empty() && !judge.merged_cells.empty()) {
        add_source_cells(judge.merged_cells, 0);
    } else {
        for (std::size_t slot = 0; slot < judge.from.size(); ++slot)
            add_source_cells(pour.pins[judge.from[slot]].cells, slot);
    }
    std::sort(work.starts.begin(), work.starts.end());
    work.starts.erase(std::unique(work.starts.begin(), work.starts.end()), work.starts.end());
    return ov_epoch;
}

std::uint32_t find_overlay_augmenting_path(const Pour& pour, const Judge& judge, const WindowBounds& win, Scratch& work,
                                           std::uint32_t ov_epoch, std::uint32_t unreached) {
    if (++work.stamp == 0) {
        std::fill(work.marks.begin(), work.marks.end(), Mark{});
        work.stamp = 1;
    }
    const std::uint32_t mark = work.stamp;
    std::uint32_t head = 0, tail = 0;
    const auto visit = [&](std::uint32_t next, std::uint32_t via) {
        Mark& seen = work.marks[next];
        if (seen.stamp == mark) return;
        seen.stamp = mark;
        seen.came = via;
        work.queue[tail++] = next;
    };
    for (const std::uint32_t at : work.starts) {
        const bool lim_start = work.ov_stamp[at] == ov_epoch && work.ov[at].limited_start != 0;
        if (!lim_start && !(judge.source_of[at] != none && work.free_source[static_cast<std::size_t>(judge.source_of[at])] > 0)) continue;
        const std::uint32_t leaving = 2 * at + 1;
        visit(leaving, leaving);
    }
    const IslandPicture& picture = pour.picture;
    while (head < tail) {
        const std::uint32_t here = work.queue[head++], at = here / 2;
        const bool has_ov = work.ov_stamp[at] == ov_epoch;
        const bool from_used = has_ov ? (work.ov[at].used != 0) : (judge.used[at] != 0);
        if (here % 2 == 1) {
            const Nm col = static_cast<Nm>(at) % win.columns, row = static_cast<Nm>(at) / win.columns;
            for (std::size_t side = 0; side < step_x.size(); ++side) {
                const Nm nc = col + step_x[side], nr = row + step_y[side];
                if (nc < win.low_column || nc > win.high_column || nr < win.low_row || nr > win.high_row) continue;
                const std::uint32_t next = static_cast<std::uint32_t>(nr * win.columns + nc);
                if (!picture.copper[next] || pour.blocked[next] != 0 || work.holed[next] == win.hole_tag || judge.source_of[next] != none) continue;
                const bool next_ov = work.ov_stamp[next] == ov_epoch;
                const std::int32_t next_feeder = next_ov ? work.ov[next].feeder : judge.feeder[next];
                if (next_feeder == static_cast<std::int32_t>(at)) continue;
                const std::int32_t snk = judge.sink_of[next];
                const bool sink = snk != none;
                if (sink && work.free_sink[static_cast<std::size_t>(snk)] == 0) continue;
                visit(2 * next, here);
                if (sink || (next_ov && work.ov[next].limited_end != 0)) return 2 * next;
            }
            const bool from_lim_start = has_ov && work.ov[at].limited_start != 0;
            const bool from_lim_end = has_ov && work.ov[at].limited_end != 0;
            if (from_used && judge.source_of[at] == none && !from_lim_start && !from_lim_end) visit(2 * at, here);
        } else {
            if (!from_used) visit(here + 1, here);
            const std::int32_t f = has_ov ? work.ov[at].feeder : ((judge.feeder[at] != none && win.in_window(static_cast<std::size_t>(judge.feeder[at]))) ? judge.feeder[at] : none);
            if (f >= 0) visit(2 * static_cast<std::uint32_t>(f) + 1, here);
        }
    }
    return unreached;
}

void apply_overlay_augmenting_path(const Judge& judge, const WindowBounds& win, Scratch& work, std::uint32_t ov_epoch, std::uint32_t reached) {
    std::uint32_t origin = reached;
    for (std::uint32_t step = reached; work.marks[step].came != step; step = work.marks[step].came) {
        const std::uint32_t before = work.marks[step].came, at = step / 2, behind = before / 2;
        if (step % 2 == 0 && before % 2 == 1 && at != behind) {
            if (judge.sink_of[at] == none) ensure_overlay(work, judge, win, ov_epoch, at).feeder = static_cast<std::int32_t>(behind);
        } else if (step % 2 == 1 && before % 2 == 0 && at == behind) {
            ensure_overlay(work, judge, win, ov_epoch, at).used = 1;
        } else if (step % 2 == 0 && before % 2 == 1 && at == behind) {
            ensure_overlay(work, judge, win, ov_epoch, at).used = 0;
        } else if (step % 2 == 1 && before % 2 == 0 && at != behind) {
            Overlay& o = ensure_overlay(work, judge, win, ov_epoch, behind);
            if (o.feeder == static_cast<std::int32_t>(at)) o.feeder = none;
        }
        origin = work.marks[step].came;
    }
    const std::uint32_t start = origin / 2, end = reached / 2;
    if (work.ov_stamp[start] == ov_epoch && work.ov[start].limited_start != 0) work.ov[start].limited_start = 0;
    else --work.free_source[static_cast<std::size_t>(judge.source_of[start])];
    if (work.ov_stamp[end] == ov_epoch && work.ov[end].limited_end != 0) work.ov[end].limited_end = 0;
    else --work.free_sink[static_cast<std::size_t>(judge.sink_of[end])];
}

std::size_t solve_reroute_window(const World& world, const Pour& pour, const Judge& judge, const WindowBounds& win,
                                 Scratch& work, std::size_t max_wanted, std::uint32_t unreached,
                                 bool unwind_endpoints, bool& unwound_any) {
    if (!trace_cut_chains_window(world, pour, judge, win, work, unwind_endpoints, unwound_any)) return 0;
    const std::uint32_t ov_epoch = build_reroute_overlay_starts(pour, judge, win, work);
    std::size_t mended = 0;
    for (; mended < max_wanted; ++mended) {
        const std::uint32_t reached = find_overlay_augmenting_path(pour, judge, win, work, ov_epoch, unreached);
        if (reached == unreached) return mended;
        apply_overlay_augmenting_path(judge, win, work, ov_epoch, reached);
    }
    return mended;
}

}

std::size_t PourGuard::reroute_count(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells, std::size_t max_wanted, std::size_t widths, bool& whole) const {
    if (max_wanted == 0) return 0;
    const IslandPicture& picture = pour.picture;
    const Nm columns = picture.columns, rows = picture.rows;
    const std::size_t total_cells = picture.copper.size();
    Scratch& work = scratch_;
    const std::uint32_t hole_tag = next_epoch(work.holed, work.hole_stamp, total_cells);
    for (const std::size_t at : cells) work.holed[at] = hole_tag;
    Nm low_column = columns, low_row = rows, high_column = -1, high_row = -1;
    for (const std::size_t at : cells) {
        const Nm col = static_cast<Nm>(at) % columns, row = static_cast<Nm>(at) / columns;
        low_column = std::min(low_column, col);
        high_column = std::max(high_column, col);
        low_row = std::min(low_row, row);
        high_row = std::max(high_row, row);
    }
    const Nm reach = static_cast<Nm>(widths) * (std::max(high_column - low_column, high_row - low_row) + 1);
    low_column = std::max<Nm>(0, low_column - reach);
    low_row = std::max<Nm>(0, low_row - reach);
    high_column = std::min(columns - 1, high_column + reach);
    high_row = std::min(rows - 1, high_row + reach);
    whole = low_column == 0 && low_row == 0 && high_column == columns - 1 && high_row == rows - 1;
    const Nm wide = high_column - low_column + 1, tall = high_row - low_row + 1;
    const WindowBounds win{low_column, low_row, high_column, high_row, columns, static_cast<std::size_t>((wide + 2) * (tall + 2)), hole_tag};
    work.crossing.clear();
    for (const std::size_t at : cells) cuts(pour, judge, at, work.crossing);
    std::sort(work.crossing.begin(), work.crossing.end());
    if (work.ov.size() < total_cells) {
        work.ov.resize(total_cells);
        work.ov_stamp.assign(total_cells, 0);
        work.ov_epoch = 0;
    }
    if (work.marks.size() < 2 * total_cells) {
        work.marks.assign(2 * total_cells, Mark{});
        work.queue.assign(2 * total_cells, 0);
        work.stamp = 0;
    }
    const std::uint32_t unreached = static_cast<std::uint32_t>(2 * total_cells);
    bool dummy = false;
    std::size_t mended = solve_reroute_window(world_, pour, judge, win, work, max_wanted, unreached, false, dummy);
    if (mended < max_wanted) {
        bool unwound = false;
        const std::size_t u = solve_reroute_window(world_, pour, judge, win, work, max_wanted, unreached, true, unwound);
        if (unwound) mended = std::max(mended, u);
    }
    return mended;
}

}
