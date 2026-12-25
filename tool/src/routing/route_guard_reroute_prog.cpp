#include "route_guard_internal.hpp"

#include <cstring>

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;
using Scratch = GuardDetail::Scratch;

struct ProgContext {
    const World& world;
    const Pour& pour;
    const Judge& judge;
    Scratch& work;
    Nm columns = 0;
    Nm rows = 0;
    std::ptrdiff_t cols_diff = 0;
    Nm hole_lc = 0;
    Nm hole_lr = 0;
    Nm hole_hc = -1;
    Nm hole_hr = -1;
    Nm hole_span = 0;
    Nm max_lc = 0;
    Nm max_lr = 0;
    Nm max_hc = -1;
    Nm max_hr = -1;
    std::size_t max_count = 0;
    std::uint32_t hole_tag = 0;

    bool in_hole(std::size_t at) const { return work.holed[at] == hole_tag; }

    bool in_max(std::size_t at) const {
        const Nm row = static_cast<Nm>(at) / columns;
        const Nm col = static_cast<Nm>(at) - row * columns;
        return col >= max_lc && col <= max_hc && row >= max_lr && row <= max_hr;
    }
};

struct ReqBounds {
    Nm lc = 0;
    Nm lr = 0;
    Nm hc = -1;
    Nm hr = -1;
    Nm columns = 0;

    void note(std::size_t at) {
        const Nm r = static_cast<Nm>(at) / columns;
        const Nm c = static_cast<Nm>(at) - r * columns;
        lc = std::min(lc, c);
        hc = std::max(hc, c);
        lr = std::min(lr, r);
        hr = std::max(hr, r);
    }
};

void step_coord(std::ptrdiff_t cols_diff, Nm c, Nm r, std::size_t cur, std::size_t nxt, Nm& nc, Nm& nr) {
    const std::ptrdiff_t d = static_cast<std::ptrdiff_t>(nxt) - static_cast<std::ptrdiff_t>(cur);
    nc = c;
    nr = r;
    if (d == 1) ++nc;
    else if (d == -1) --nc;
    else if (d == cols_diff) ++nr;
    else --nr;
}

std::uint32_t loc_of(const LocalGridBox& box, Nm gc, Nm gr) {
    return static_cast<std::uint32_t>(static_cast<std::size_t>(gr - box.lr + 1) * box.span + static_cast<std::size_t>(gc - box.lc + 1));
}

struct ChainWalk {
    const ProgContext& ctx;
    std::size_t inside = 0;
    Nm back_c = 0, back_r = 0, fwd_c = 0, fwd_r = 0;
    std::size_t found = 0, first_back_hit = 0, last_fwd_hit = 0;
    bool has_back_hit = false, has_fwd_hit = false;
    bool source_holed = false, sink_holed = false;
    bool reached_source = false, reached_sink = false;
    bool back_alive = true, fwd_alive = true;

    void check_loop() const {
        if (ctx.work.chain_back.size() + ctx.work.chain.size() > ctx.max_count)
            throw RouteError("route: the pour guard's current paths on " + ctx.world.board().nets[static_cast<std::size_t>(ctx.pour.net)].name +
                             " on " + ctx.world.board().rules.layers[ctx.pour.layer].name + " run round in a loop");
    }

    void init(std::size_t start_cell) {
        inside = start_cell;
        const Nm in_r = static_cast<Nm>(inside) / ctx.columns;
        const Nm in_c = static_cast<Nm>(inside) - in_r * ctx.columns;
        back_c = fwd_c = in_c;
        back_r = fwd_r = in_r;
        ctx.work.chain_back.assign(1, inside);
        ctx.work.chain.clear();
        const bool inside_hit = ctx.in_hole(inside);
        found = inside_hit ? 1 : 0;
        has_back_hit = has_fwd_hit = inside_hit;
        const std::int32_t f0 = ctx.judge.feeder[inside];
        if (f0 == none) {
            back_alive = false;
        } else if (!ctx.judge.used[static_cast<std::size_t>(f0)]) {
            reached_source = true;
            back_alive = false;
            if (ctx.in_hole(static_cast<std::size_t>(f0))) { source_holed = true; ++found; }
        }
        const std::int32_t a0 = ctx.judge.after[inside];
        if (a0 == none) {
            reached_sink = true;
            fwd_alive = false;
            if (ctx.judge.outlet[inside] != none && ctx.in_hole(static_cast<std::size_t>(ctx.judge.outlet[inside]))) { sink_holed = true; ++found; }
        }
    }

    void step_back() {
        const std::size_t cur = ctx.work.chain_back.back();
        const std::size_t f = static_cast<std::size_t>(ctx.judge.feeder[cur]);
        Nm nc = 0, nr = 0;
        step_coord(ctx.cols_diff, back_c, back_r, cur, f, nc, nr);
        if (nc < ctx.max_lc || nc > ctx.max_hc || nr < ctx.max_lr || nr > ctx.max_hr) { back_alive = false; return; }
        back_c = nc;
        back_r = nr;
        ctx.work.chain_back.push_back(f);
        if (ctx.in_hole(f)) { ++found; has_back_hit = true; first_back_hit = ctx.work.chain_back.size() - 1; }
        const std::int32_t nf = ctx.judge.feeder[f];
        if (nf == none) {
            back_alive = false;
        } else if (!ctx.judge.used[static_cast<std::size_t>(nf)]) {
            reached_source = true;
            back_alive = false;
            if (ctx.in_hole(static_cast<std::size_t>(nf))) { source_holed = true; ++found; }
        }
    }

    void step_fwd() {
        const std::size_t cur = ctx.work.chain.empty() ? inside : ctx.work.chain.back();
        const std::size_t a = static_cast<std::size_t>(ctx.judge.after[cur]);
        Nm nc = 0, nr = 0;
        step_coord(ctx.cols_diff, fwd_c, fwd_r, cur, a, nc, nr);
        if (nc < ctx.max_lc || nc > ctx.max_hc || nr < ctx.max_lr || nr > ctx.max_hr) { fwd_alive = false; return; }
        fwd_c = nc;
        fwd_r = nr;
        ctx.work.chain.push_back(a);
        if (ctx.in_hole(a)) { ++found; has_fwd_hit = true; last_fwd_hit = ctx.work.chain.size(); }
        const std::int32_t na = ctx.judge.after[a];
        if (na == none) {
            reached_sink = true;
            fwd_alive = false;
            if (ctx.judge.outlet[a] != none && ctx.in_hole(static_cast<std::size_t>(ctx.judge.outlet[a]))) { sink_holed = true; ++found; }
        }
    }
};

bool apply_chain_cut_range(const ProgContext& ctx, const ChainWalk& walk, bool unwind_endpoints, bool& unwound_any, ReqBounds& req) {
    Scratch& work = ctx.work;
    const Judge& judge = ctx.judge;
    const std::vector<std::size_t>& full_chain = work.chain_back;
    std::size_t begin = full_chain.size(), end = 0, used_found = 0;
    for (std::size_t index = 0; index < full_chain.size(); ++index)
        if (ctx.in_hole(full_chain[index])) {
            begin = std::min(begin, index);
            end = index + 1;
            ++used_found;
        }
    if (walk.source_holed) begin = 0;
    if (used_found == 0) end = begin;
    if (walk.sink_holed) end = full_chain.size();
    if ((begin == 0 && !walk.reached_source) || (end == full_chain.size() && !walk.reached_sink)) return false;
    if (unwind_endpoints) {
        if (begin > 0 && walk.reached_source && judge.feeder[full_chain.front()] != none && ctx.in_max(static_cast<std::size_t>(judge.feeder[full_chain.front()]))) {
            begin = 0;
            unwound_any = true;
            req.note(static_cast<std::size_t>(judge.feeder[full_chain.front()]));
        }
        if (end < full_chain.size() && walk.reached_sink && judge.outlet[full_chain.back()] != none && ctx.in_max(static_cast<std::size_t>(judge.outlet[full_chain.back()]))) {
            end = full_chain.size();
            unwound_any = true;
            req.note(static_cast<std::size_t>(judge.outlet[full_chain.back()]));
        }
    }
    for (std::size_t index = begin; index < end; ++index) {
        work.cut_cells.push_back(full_chain[index]);
        req.note(full_chain[index]);
    }
    if (begin == 0) {
        ++work.free_source[static_cast<std::size_t>(judge.source_of[static_cast<std::size_t>(judge.feeder[full_chain.front()])])];
    } else {
        work.lim_starts.push_back(full_chain[begin - 1]);
        req.note(full_chain[begin - 1]);
    }
    if (end == full_chain.size()) {
        ++work.free_sink[static_cast<std::size_t>(judge.sink_of[static_cast<std::size_t>(judge.outlet[full_chain.back()])])];
    } else {
        work.lim_ends.push_back(full_chain[end]);
        req.note(full_chain[end]);
    }
    return true;
}

bool trace_single_progressive_chain(const ProgContext& ctx, std::size_t inside, std::size_t holed,
                                    bool unwind_endpoints, bool& unwound_any, ReqBounds& req) {
    ChainWalk walk{ctx};
    walk.init(inside);
    while (walk.found < holed && (walk.back_alive || walk.fwd_alive)) {
        walk.check_loop();
        if (walk.back_alive) walk.step_back();
        if (walk.found < holed && walk.fwd_alive) walk.step_fwd();
    }
    if (walk.found < holed) return false;
    if (unwind_endpoints) {
        while (walk.back_alive) { walk.check_loop(); walk.step_back(); }
        while (walk.fwd_alive) { walk.check_loop(); walk.step_fwd(); }
    }
    if (!walk.source_holed && !walk.reached_source && walk.has_back_hit && walk.first_back_hit + 1 == ctx.work.chain_back.size() && walk.back_alive)
        walk.step_back();
    if (!walk.sink_holed && !walk.reached_sink && walk.has_fwd_hit && walk.last_fwd_hit == ctx.work.chain.size() && walk.fwd_alive)
        walk.step_fwd();
    walk.check_loop();
    std::reverse(ctx.work.chain_back.begin(), ctx.work.chain_back.end());
    ctx.work.chain_back.insert(ctx.work.chain_back.end(), ctx.work.chain.begin(), ctx.work.chain.end());
    return apply_chain_cut_range(ctx, walk, unwind_endpoints, unwound_any, req);
}

bool trace_all_progressive_chains(const ProgContext& ctx, bool unwind_endpoints, bool& unwound_any,
                                  ReqBounds& req, bool& has_free_source, bool& has_free_sink) {
    unwound_any = false;
    Scratch& work = ctx.work;
    const Judge& judge = ctx.judge;
    work.free_source.assign(judge.source_room.size(), 0);
    work.free_sink.assign(judge.sink_room.size(), 0);
    work.cut_cells.clear();
    work.lim_starts.clear();
    work.lim_ends.clear();
    req = {ctx.columns, ctx.rows, -1, -1, ctx.columns};
    for (std::size_t group = 0; group < work.crossing.size();) {
        std::size_t following = group;
        while (following < work.crossing.size() && work.crossing[following].first == work.crossing[group].first) ++following;
        const std::size_t inside = work.crossing[group].second, holed = following - group;
        group = following;
        if (!trace_single_progressive_chain(ctx, inside, holed, unwind_endpoints, unwound_any, req)) return false;
    }
    if (unwind_endpoints && !unwound_any) return false;
    for (const auto& [from, to] : judge.direct)
        if (ctx.in_hole(from) || ctx.in_hole(to)) {
            ++work.free_source[static_cast<std::size_t>(judge.source_of[from])];
            ++work.free_sink[static_cast<std::size_t>(judge.sink_of[to])];
        }
    has_free_source = std::any_of(work.free_source.begin(), work.free_source.end(), [](std::size_t v) { return v > 0; });
    has_free_sink = std::any_of(work.free_sink.begin(), work.free_sink.end(), [](std::size_t v) { return v > 0; });
    return true;
}

void fill_local_grid_cell(const ProgContext& ctx, const LocalGridBox& box, bool has_free_sink,
                          std::vector<std::uint8_t>& dst_state, std::vector<std::int32_t>& dst_sink,
                          Nm gc, Nm gr, std::uint32_t u) {
    const Pour& pour = ctx.pour;
    const Judge& judge = ctx.judge;
    const std::size_t g = static_cast<std::size_t>(gr * ctx.columns + gc);
    const bool base_open = pour.picture.copper[g] && pour.blocked[g] == 0 && !ctx.in_hole(g);
    const bool is_src = judge.source_of[g] != none;
    const std::int32_t snk = judge.sink_of[g];
    const bool is_snk = snk != none;
    std::uint8_t st = dir_none;
    if (base_open && !is_src && (!is_snk || has_free_sink)) st = static_cast<std::uint8_t>(st | cell_open);
    if (base_open && is_snk && has_free_sink) {
        st = static_cast<std::uint8_t>(st | cell_sink);
        dst_sink[u] = snk;
    }
    if (judge.used[g]) {
        st = static_cast<std::uint8_t>(st | cell_used);
        const std::int32_t f = judge.feeder[g];
        if (f != none) {
            const std::ptrdiff_t d = static_cast<std::ptrdiff_t>(f) - static_cast<std::ptrdiff_t>(g);
            if (d == 1) {
                if (gc + 1 <= box.hc) st = static_cast<std::uint8_t>((st & ~dir_mask) | 0u);
            } else if (d == ctx.cols_diff) {
                if (gr + 1 <= box.hr) st = static_cast<std::uint8_t>((st & ~dir_mask) | 1u);
            } else if (d == -1) {
                if (gc - 1 >= box.lc) st = static_cast<std::uint8_t>((st & ~dir_mask) | 2u);
            } else if (d == -ctx.cols_diff) {
                if (gr - 1 >= box.lr) st = static_cast<std::uint8_t>((st & ~dir_mask) | dir_n);
            }
        }
    }
    dst_state[u] = st;
}

void add_local_grid_sources(const ProgContext& ctx, const LocalGridBox& box, bool skip_prev,
                            Nm prev_lc, Nm prev_lr, Nm prev_hc, Nm prev_hr) {
    const Pour& pour = ctx.pour;
    const Judge& judge = ctx.judge;
    Scratch& work = ctx.work;
    const auto add_side = [&](const std::vector<std::size_t>& src_cells, std::size_t slot) {
        if (work.free_source[slot] == 0) return;
        const std::int32_t slot_id = static_cast<std::int32_t>(slot);
        for (const std::size_t at : src_cells) {
            if (judge.source_of[at] != slot_id || !pour.picture.copper[at] || pour.blocked[at] != 0 || ctx.in_hole(at)) continue;
            const Nm gr = static_cast<Nm>(at) / ctx.columns;
            const Nm gc = static_cast<Nm>(at) - gr * ctx.columns;
            if (gc < box.lc || gc > box.hc || gr < box.lr || gr > box.hr) continue;
            if (skip_prev && gc >= prev_lc && gc <= prev_hc && gr >= prev_lr && gr <= prev_hr) continue;
            work.loc_starts.emplace_back(loc_of(box, gc, gr), slot_id);
        }
    };
    if (judge.from.empty() && !judge.merged_cells.empty()) {
        add_side(judge.merged_cells, 0);
    } else {
        for (std::size_t slot = 0; slot < judge.from.size(); ++slot)
            add_side(pour.pins[judge.from[slot]].cells, slot);
    }
}

void init_local_grid(const ProgContext& ctx, const LocalGridBox& box, bool has_free_source, bool has_free_sink) {
    Scratch& work = ctx.work;
    const std::size_t grid_cells = box.span * (box.tall + 2);
    work.loc_state.assign(grid_cells, 0);
    if (has_free_sink) work.loc_sink_slot.resize(grid_cells);
    for (Nm gr = box.lr; gr <= box.hr; ++gr) {
        std::uint32_t u = loc_of(box, box.lc, gr);
        for (Nm gc = box.lc; gc <= box.hc; ++gc, ++u)
            fill_local_grid_cell(ctx, box, has_free_sink, work.loc_state, work.loc_sink_slot, gc, gr, u);
    }
    for (const std::size_t g : work.cut_cells) {
        const Nm gr = static_cast<Nm>(g) / ctx.columns;
        const Nm gc = static_cast<Nm>(g) - gr * ctx.columns;
        const std::uint32_t u = loc_of(box, gc, gr);
        work.loc_state[u] = static_cast<std::uint8_t>((work.loc_state[u] & ~(cell_used | dir_mask)) | dir_none);
    }
    work.loc_starts.clear();
    for (const std::size_t g : work.lim_starts) {
        const Nm gr = static_cast<Nm>(g) / ctx.columns;
        const Nm gc = static_cast<Nm>(g) - gr * ctx.columns;
        const std::uint32_t u = loc_of(box, gc, gr);
        if ((work.loc_state[u] & cell_lim_start) == 0) {
            work.loc_state[u] = static_cast<std::uint8_t>(work.loc_state[u] | cell_lim_start);
            work.loc_starts.emplace_back(u, none);
        }
    }
    for (const std::size_t g : work.lim_ends) {
        const Nm gr = static_cast<Nm>(g) / ctx.columns;
        const Nm gc = static_cast<Nm>(g) - gr * ctx.columns;
        const std::uint32_t u = loc_of(box, gc, gr);
        work.loc_state[u] = static_cast<std::uint8_t>((work.loc_state[u] & ~dir_mask) | dir_none | cell_lim_end);
    }
    if (has_free_source) add_local_grid_sources(ctx, box, false, 0, 0, -1, -1);
}

void restore_local_grid_border(const ProgContext& ctx, const LocalGridBox& box, const LocalGridBox& prev, Nm gc, Nm gr) {
    const std::uint32_t u = loc_of(box, gc, gr);
    std::uint8_t& st = ctx.work.loc_state[u];
    if ((st & cell_used) == 0 || (st & dir_mask) != dir_none || (st & cell_lim_end) != 0) return;
    const std::size_t g = static_cast<std::size_t>(gr * ctx.columns + gc);
    const std::int32_t f = ctx.judge.feeder[g];
    if (f == none) return;
    const std::ptrdiff_t d = static_cast<std::ptrdiff_t>(f) - static_cast<std::ptrdiff_t>(g);
    if (d == 1 && gc == prev.hc && gc + 1 <= box.hc) st = static_cast<std::uint8_t>((st & ~dir_mask) | 0u);
    else if (d == ctx.cols_diff && gr == prev.hr && gr + 1 <= box.hr) st = static_cast<std::uint8_t>((st & ~dir_mask) | 1u);
    else if (d == -1 && gc == prev.lc && gc - 1 >= box.lc) st = static_cast<std::uint8_t>((st & ~dir_mask) | 2u);
    else if (d == -ctx.cols_diff && gr == prev.lr && gr - 1 >= box.lr) st = static_cast<std::uint8_t>((st & ~dir_mask) | dir_n);
}

void expand_local_grid(const ProgContext& ctx, const LocalGridBox& box, const LocalGridBox& prev,
                       bool has_free_source, bool has_free_sink) {
    Scratch& work = ctx.work;
    const std::size_t grid_cells = box.span * (box.tall + 2);
    work.loc_state_tmp.assign(grid_cells, 0);
    if (has_free_sink) work.loc_sink_slot_tmp.resize(grid_cells);
    for (Nm gr = box.lr; gr < prev.lr; ++gr) {
        std::uint32_t u = loc_of(box, box.lc, gr);
        for (Nm gc = box.lc; gc <= box.hc; ++gc, ++u)
            fill_local_grid_cell(ctx, box, has_free_sink, work.loc_state_tmp, work.loc_sink_slot_tmp, gc, gr, u);
    }
    for (Nm gr = prev.hr + 1; gr <= box.hr; ++gr) {
        std::uint32_t u = loc_of(box, box.lc, gr);
        for (Nm gc = box.lc; gc <= box.hc; ++gc, ++u)
            fill_local_grid_cell(ctx, box, has_free_sink, work.loc_state_tmp, work.loc_sink_slot_tmp, gc, gr, u);
    }
    for (Nm gr = prev.lr; gr <= prev.hr; ++gr) {
        if (box.lc < prev.lc) {
            std::uint32_t u = loc_of(box, box.lc, gr);
            for (Nm gc = box.lc; gc < prev.lc; ++gc, ++u)
                fill_local_grid_cell(ctx, box, has_free_sink, work.loc_state_tmp, work.loc_sink_slot_tmp, gc, gr, u);
        }
        if (prev.hc < box.hc) {
            std::uint32_t u = loc_of(box, prev.hc + 1, gr);
            for (Nm gc = prev.hc + 1; gc <= box.hc; ++gc, ++u)
                fill_local_grid_cell(ctx, box, has_free_sink, work.loc_state_tmp, work.loc_sink_slot_tmp, gc, gr, u);
        }
    }
    const std::size_t dx = static_cast<std::size_t>(prev.lc - box.lc);
    const std::size_t dy = static_cast<std::size_t>(prev.lr - box.lr);
    for (std::size_t y = 0; y < prev.tall; ++y) {
        const std::size_t src_off = (y + 1) * prev.span + 1;
        const std::size_t dst_off = (y + 1 + dy) * box.span + (1 + dx);
        std::memcpy(&work.loc_state_tmp[dst_off], &work.loc_state[src_off], prev.wide);
        if (has_free_sink) std::memcpy(&work.loc_sink_slot_tmp[dst_off], &work.loc_sink_slot[src_off], prev.wide * sizeof(std::int32_t));
    }
    work.loc_state.swap(work.loc_state_tmp);
    if (has_free_sink) work.loc_sink_slot.swap(work.loc_sink_slot_tmp);
    if (box.lr < prev.lr) for (Nm gc = prev.lc; gc <= prev.hc; ++gc) restore_local_grid_border(ctx, box, prev, gc, prev.lr);
    if (box.hr > prev.hr) for (Nm gc = prev.lc; gc <= prev.hc; ++gc) restore_local_grid_border(ctx, box, prev, gc, prev.hr);
    if (box.lc < prev.lc) for (Nm gr = prev.lr; gr <= prev.hr; ++gr) restore_local_grid_border(ctx, box, prev, prev.lc, gr);
    if (box.hc > prev.hc) for (Nm gr = prev.lr; gr <= prev.hr; ++gr) restore_local_grid_border(ctx, box, prev, prev.hc, gr);
    for (auto& [u, slot] : work.loc_starts) {
        const std::size_t py = static_cast<std::size_t>(u) / prev.span;
        const std::size_t px = static_cast<std::size_t>(u) - py * prev.span;
        u = static_cast<std::uint32_t>((py + dy) * box.span + (px + dx));
    }
    if (has_free_source) add_local_grid_sources(ctx, box, true, prev.lc, prev.lr, prev.hc, prev.hr);
}

std::size_t solve_progressive_reroute(const ProgContext& ctx, const std::vector<std::size_t>& width_steps, std::size_t max_wanted,
                                      bool unwind_endpoints, bool& unwound_any, std::vector<std::size_t>* cut_out) {
    if (cut_out != nullptr) cut_out->clear();
    ReqBounds req{};
    bool has_free_source = false, has_free_sink = false;
    if (!trace_all_progressive_chains(ctx, unwind_endpoints, unwound_any, req, has_free_source, has_free_sink)) return 0;
    bool initialized = false;
    LocalGridBox prev{};
    std::size_t mended = 0;
    for (std::size_t wi = unwind_endpoints ? (width_steps.size() - 1) : 0; wi < width_steps.size(); ++wi) {
        const Nm reach = static_cast<Nm>(width_steps[wi]) * ctx.hole_span;
        Nm lc = std::max<Nm>(0, ctx.hole_lc - reach), lr = std::max<Nm>(0, ctx.hole_lr - reach);
        Nm hc = std::min(ctx.columns - 1, ctx.hole_hc + reach), hr = std::min(ctx.rows - 1, ctx.hole_hr + reach);
        if (wi + 1 == width_steps.size()) {
            lc = std::min(lc, ctx.max_lc);
            lr = std::min(lr, ctx.max_lr);
            hc = std::max(hc, ctx.max_hc);
            hr = std::max(hr, ctx.max_hr);
        }
        const bool whole = lc == 0 && lr == 0 && hc == ctx.columns - 1 && hr == ctx.rows - 1;
        if (req.lc <= req.hc && (lc > req.lc || hc < req.hc || lr > req.lr || hr < req.hr)) {
            if (whole) break;
            continue;
        }
        const std::size_t wide = static_cast<std::size_t>(hc - lc + 1);
        const std::size_t tall = static_cast<std::size_t>(hr - lr + 1);
        const LocalGridBox box{lc, lr, hc, hr, wide, tall, wide + 2};
        if (!initialized) {
            init_local_grid(ctx, box, has_free_source, has_free_sink);
            initialized = true;
        } else {
            if (lc == prev.lc && hc == prev.hc && lr == prev.lr && hr == prev.hr) {
                if (whole) break;
                continue;
            }
            expand_local_grid(ctx, box, prev, has_free_source, has_free_sink);
        }
        prev = box;
        GuardDetail::run_local_dinic_phase(ctx.pour, ctx.judge, box, ctx.hole_tag, max_wanted, mended, cut_out, ctx.work);
        if (mended >= max_wanted || whole) break;
    }
    if (cut_out != nullptr && mended >= max_wanted) cut_out->clear();
    return mended;
}

ProgContext build_prog_context(const World& world, const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells,
                               const std::vector<std::size_t>& width_steps, const Box* min_window, Box* actual_window, Scratch& work) {
    const IslandPicture& picture = pour.picture;
    const Nm columns = picture.columns, rows = picture.rows;
    const std::uint32_t hole_tag = next_epoch(work.holed, work.hole_stamp, picture.copper.size());
    Nm hole_lc = columns, hole_lr = rows, hole_hc = -1, hole_hr = -1;
    for (const std::size_t at : cells) {
        work.holed[at] = hole_tag;
        const Nm row = static_cast<Nm>(at) / columns;
        const Nm col = static_cast<Nm>(at) - row * columns;
        hole_lc = std::min(hole_lc, col);
        hole_hc = std::max(hole_hc, col);
        hole_lr = std::min(hole_lr, row);
        hole_hr = std::max(hole_hr, row);
    }
    const Nm hole_span = std::max(hole_hc - hole_lc, hole_hr - hole_lr) + 1;
    const Nm max_reach = static_cast<Nm>(width_steps.back()) * hole_span;
    Nm max_lc = std::max<Nm>(0, hole_lc - max_reach), max_lr = std::max<Nm>(0, hole_lr - max_reach);
    Nm max_hc = std::min(columns - 1, hole_hc + max_reach), max_hr = std::min(rows - 1, hole_hr + max_reach);
    if (min_window != nullptr) {
        max_lc = std::min(max_lc, std::max<Nm>(0, min_window->x0));
        max_lr = std::min(max_lr, std::max<Nm>(0, min_window->y0));
        max_hc = std::max(max_hc, std::min(columns - 1, min_window->x1));
        max_hr = std::max(max_hr, std::min(rows - 1, min_window->y1));
    }
    if (actual_window != nullptr) *actual_window = {max_lc, max_lr, max_hc, max_hr};
    const std::size_t max_count = static_cast<std::size_t>((max_hc - max_lc + 1 + 2) * (max_hr - max_lr + 1 + 2));
    return ProgContext{world, pour, judge, work, columns, rows, static_cast<std::ptrdiff_t>(columns),
                       hole_lc, hole_lr, hole_hc, hole_hr, hole_span, max_lc, max_lr, max_hc, max_hr, max_count, hole_tag};
}

}

std::size_t PourGuard::reroute_progressive(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells, std::size_t max_wanted,
                                           const Box* min_window, Box* actual_window, std::vector<std::size_t>* post_cut_cells) const {
    if (post_cut_cells != nullptr) post_cut_cells->clear();
    if (actual_window != nullptr) *actual_window = {0, 0, std::max<Nm>(0, pour.picture.columns - 1), std::max<Nm>(0, pour.picture.rows - 1)};
    if (max_wanted == 0) return 0;
    const std::size_t reach_w = static_cast<std::size_t>(constants::reroute_reach.value);
    const std::size_t far_w = static_cast<std::size_t>(constants::reroute_far.value);
    const auto finish = [&](std::size_t result) -> std::size_t {
        if (verify_ && min_window == nullptr) {
            std::size_t ref = 0;
            bool ref_whole = false;
            for (std::size_t w = 1; w <= reach_w && ref < max_wanted && !ref_whole; ++w)
                ref = std::max(ref, reroute_count(pour, judge, cells, max_wanted, w, ref_whole));
            if (ref < max_wanted && !ref_whole && far_w > reach_w)
                ref = std::max(ref, reroute_count(pour, judge, cells, max_wanted, far_w, ref_whole));
            if (ref != result)
                throw RouteError("route: progressive reroute count " + std::to_string(result) + " differs from reference " + std::to_string(ref));
        }
        return result;
    };
    std::vector<std::size_t> width_steps;
    for (std::size_t w = 1; w <= reach_w; ++w) width_steps.push_back(w);
    if (far_w > reach_w) width_steps.push_back(far_w);
    if (width_steps.empty()) return finish(0);
    const ProgContext ctx = build_prog_context(world_, pour, judge, cells, width_steps, min_window, actual_window, scratch_);
    scratch_.crossing.clear();
    for (const std::size_t at : cells) cuts(pour, judge, at, scratch_.crossing);
    std::sort(scratch_.crossing.begin(), scratch_.crossing.end());
    bool dummy = false;
    std::size_t got = solve_progressive_reroute(ctx, width_steps, max_wanted, false, dummy, post_cut_cells);
    if (got < max_wanted) {
        bool unwound = false;
        std::vector<std::size_t> unwound_cut;
        const std::size_t u = solve_progressive_reroute(ctx, width_steps, max_wanted, true, unwound, post_cut_cells ? &unwound_cut : nullptr);
        if (unwound) {
            got = std::max(got, u);
            if (post_cut_cells != nullptr) {
                if (got >= max_wanted) post_cut_cells->clear();
                else if (!unwound_cut.empty()) *post_cut_cells = std::move(unwound_cut);
            }
        }
    }
    return finish(got);
}

}
