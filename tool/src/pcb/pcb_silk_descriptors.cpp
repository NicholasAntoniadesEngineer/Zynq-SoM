#include "pcb_silk_internal.hpp"

namespace schgen::pcb_emission {
namespace {

using namespace silk_detail;

struct DescriptorSeat {
    double x = 0;
    double y = 0;
    double rot = 0;
    double size = 0;
    double true_dist = 0;
    Box4 box;
};

struct DescriptorSearchCtx {
    const Box4 &b;
    const std::string &text;
    const SilkBoxIndex &occupied;
    const Box4 &bounds;
    const std::vector<PartBody> &part_bodies;
    const std::string &self_ref;
    QuantizationCounts *counts = nullptr;
    double body_guard = 0.0;
    bool allow_major_near = false;
    bool fine_step = false;
    bool expand_reach = false;
    std::array<int, layout::edge_count> dirs{};
};

double box_gap_mm(const Box4 &a, const Box4 &b) {
    const double dx = std::max({a.x0 - b.x1, b.x0 - a.x1, double{0}});
    const double dy = std::max({a.y0 - b.y1, b.y0 - a.y1, double{0}});
    return std::hypot(dx, dy);
}

std::array<int, layout::edge_count> ordered_dirs(int preferred_dir) {
    if (preferred_dir == 1)
        return {1, 0, 2, 2 + 1};
    if (preferred_dir == 2)
        return {2, 2 + 1, 0, 1};
    if (preferred_dir == 2 + 1)
        return {2 + 1, 2, 0, 1};
    return {0, 1, 2, 2 + 1};
}

Point2 candidate_xy_for_dir(const Box4 &b, int dir, double ring, double shift,
                            double half_x, double half_y) {
    const double mx = (b.x0 + b.x1) / 2;
    const double my = (b.y0 + b.y1) / 2;
    if (dir == 0)
        return {mx + shift, b.y1 + ring + half_y};
    if (dir == 1)
        return {mx + shift, b.y0 - ring - half_y};
    if (dir == 2)
        return {b.x1 + ring + half_x, my + shift};
    return {b.x0 - ring - half_x, my + shift};
}

bool has_part_body_conflict(const DescriptorSearchCtx &ctx, const Box4 &candidate, double true_dist,
                            double eps) {
    for (const PartBody &nb : ctx.part_bodies) {
        if (nb.ref == ctx.self_ref)
            continue;
        if (ctx.body_guard > 0.0 && rects_intersect_open(candidate, grow_rect(nb.box, ctx.body_guard)))
            return true;
        if (!ctx.allow_major_near && nb.major && box_gap_mm(candidate, nb.box) + eps < true_dist)
            return true;
    }
    return false;
}

std::optional<std::pair<DescriptorSeat, double>> search_descriptor_size(
    const DescriptorSearchCtx &ctx, double size) {
    const double margin = labels::constants::label_margin.value;
    const double step =
        ctx.fine_step ? labels::constants::descriptor_step.value / 2 : labels::constants::descriptor_step.value;
    const double start_gap =
        ctx.fine_step ? labels::constants::descriptor_gap.value / 2 : labels::constants::descriptor_gap.value;
    const double tight_reach =
        ctx.expand_reach ? labels::constants::descriptor_max_reach.value : labels::constants::descriptor_tight_reach.value;
    const double eps = labels::constants::silk_clip_epsilon.value;
    const double half_w = (ctx.b.x1 - ctx.b.x0) / 2;
    const double half_h = (ctx.b.y1 - ctx.b.y0) / 2;
    const Box4 base = multiline_text_box(ctx.text, size, default_text_stroke(size), margin);
    const std::array<double, 2> rotations{0, layout::constants::quarter_degrees.value};
    std::optional<DescriptorSeat> best;
    double best_centre_dist = 0;
    for (double ring = start_gap; ring <= tight_reach + eps; ring += step) {
        for (const double rot : rotations) {
            const double half_x = rot == 0 ? base.x1 : base.y1;
            const double half_y = rot == 0 ? base.y1 : base.x1;
            for (const int dir : ctx.dirs) {
                const bool vertical = dir == 0 || dir == 1;
                const double slide_max = vertical ? std::max(half_w, half_x) : std::max(half_h, half_y);
                for (double slide = 0; slide <= slide_max + eps; slide += step) {
                    const std::size_t sign_count = slide == 0 ? std::size_t{1} : std::size_t{2};
                    for (std::size_t s = 0; s < sign_count; ++s) {
                        const double shift = s == 0 ? slide : -slide;
                        const Point2 pt = candidate_xy_for_dir(ctx.b, dir, ring, shift, half_x, half_y);
                        const Box4 candidate{pt.x - half_x, pt.y - half_y, pt.x + half_x, pt.y + half_y};
                        const double true_dist = box_gap_mm(candidate, ctx.b);
                        const double centre_dist = box_gap_mm(Box4{pt.x, pt.y, pt.x, pt.y}, ctx.b);
                        if (true_dist > tight_reach + eps || centre_dist > tight_reach + eps)
                            continue;
                        if (!rect_covers(ctx.bounds, candidate) || ctx.occupied.hits(candidate, ctx.counts))
                            continue;
                        if (has_part_body_conflict(ctx, candidate, true_dist, eps))
                            continue;
                        const bool closer = !best || centre_dist + eps < best_centre_dist;
                        const bool better_rot =
                            best && std::fabs(centre_dist - best_centre_dist) <= eps &&
                            rot == 0 && best->rot != 0;
                        if (closer || better_rot) {
                            best = DescriptorSeat{pt.x, pt.y, rot, size, true_dist, candidate};
                            best_centre_dist = centre_dist;
                        }
                    }
                }
            }
        }
    }
    if (!best)
        return std::nullopt;
    return std::make_pair(*best, best_centre_dist);
}

std::optional<DescriptorSeat> seat_descriptor_near(
    const Box4 &b, const std::string &text, double preferred_size, double min_text_height,
    int preferred_dir, const SilkBoxIndex &occupied, const Box4 &bounds,
    const std::vector<PartBody> &part_bodies, const std::string &self_ref,
    QuantizationCounts *counts,
    double body_guard = labels::constant_mm(labels::constants::part_body_guard),
    bool allow_major_near = false, bool fine_step = false, bool expand_reach = false) {
    const double eps = labels::constants::silk_clip_epsilon.value;
    const DescriptorSearchCtx ctx{b, text, occupied, bounds, part_bodies, self_ref,
                                  counts, body_guard, allow_major_near, fine_step, expand_reach,
                                  ordered_dirs(preferred_dir)};
    const auto pref = search_descriptor_size(ctx, preferred_size);
    if (min_text_height > 0 && min_text_height + eps < preferred_size) {
        const auto small = search_descriptor_size(ctx, min_text_height);
        if (!pref)
            return small ? std::optional<DescriptorSeat>(small->first) : std::nullopt;
        if (small && (small->first.true_dist + eps < pref->first.true_dist ||
                      small->second + (preferred_size - min_text_height) + eps < pref->second))
            return small->first;
    }
    return pref ? std::optional<DescriptorSeat>(pref->first) : std::nullopt;
}

double pref_desc_size(const std::string &s, bool size_by_length, double min_text_height,
                      bool compact) {
    if (compact && min_text_height > 0)
        return min_text_height;
    return std::max(size_by_length ? label_size(s) : labels::constants::descriptor_height.value,
                    min_text_height);
}

std::optional<DescriptorSeat> try_strict_then_tight(
    const Box4 &b, const std::string &cand, bool size_by_length, double min_text_height,
    int preferred_dir, const SilkBoxIndex &occupied, const Box4 &bounds,
    const std::vector<PartBody> &part_bodies, const std::string &self_ref,
    QuantizationCounts *counts, bool compact) {
    const double strict_guard = labels::constant_mm(labels::constants::part_body_guard);
    const double tight_guard = labels::constant_mm(labels::constants::part_body_guard_tight);
    const double sz = pref_desc_size(cand, size_by_length, min_text_height, compact);
    auto seated = seat_descriptor_near(b, cand, sz, min_text_height, preferred_dir, occupied, bounds,
                                       part_bodies, self_ref, counts, strict_guard);
    if (!seated)
        seated = seat_descriptor_near(b, cand, sz, min_text_height, preferred_dir, occupied, bounds,
                                      part_bodies, self_ref, counts, tight_guard);
    return seated;
}

void try_wrapped_fallback(
    const std::optional<std::string> &wrapped, const Box4 &b, std::string &text,
    std::optional<DescriptorSeat> &seated, bool size_by_length, double min_text_height,
    int preferred_dir, const SilkBoxIndex &occupied, const Box4 &bounds,
    const std::vector<PartBody> &part_bodies, const std::string &self_ref,
    QuantizationCounts *counts, bool compact) {
    const double short_reach = labels::constants::descriptor_short_reach.value;
    if (!wrapped || (seated && seated->true_dist <= short_reach))
        return;
    const auto cand_seat =
        try_strict_then_tight(b, *wrapped, size_by_length, min_text_height, preferred_dir, occupied,
                              bounds, part_bodies, self_ref, counts, compact);
    if (cand_seat &&
        (!seated || cand_seat->true_dist <= short_reach || cand_seat->true_dist < seated->true_dist)) {
        text = *wrapped;
        seated = cand_seat;
    }
}

std::optional<DescriptorSeat> seat_descriptor_with_fallbacks(
    const Box4 &b, std::string &text, bool size_by_length, double min_text_height,
    int preferred_dir, const SilkBoxIndex &occupied, const Box4 &bounds,
    const std::vector<PartBody> &part_bodies, const std::string &self_ref,
    QuantizationCounts *counts, bool compact = false) {
    const double strict_guard = labels::constant_mm(labels::constants::part_body_guard);
    const double short_reach = labels::constants::descriptor_short_reach.value;
    const std::string orig_text = text;
    auto seated = try_strict_then_tight(b, orig_text, size_by_length, min_text_height, preferred_dir,
                                        occupied, bounds, part_bodies, self_ref, counts, compact);
    if (!seated && compact) {
        const double orig_size = pref_desc_size(orig_text, size_by_length, min_text_height, compact);
        seated = seat_descriptor_near(b, orig_text, orig_size, min_text_height, preferred_dir,
                                      occupied, bounds, part_bodies, self_ref, counts, 0.0, true);
    }
    try_wrapped_fallback(wrap_two_lines(orig_text), b, text, seated, size_by_length,
                         min_text_height, preferred_dir, occupied, bounds, part_bodies, self_ref,
                         counts, compact);
    try_wrapped_fallback(wrap_three_lines(orig_text), b, text, seated, size_by_length,
                         min_text_height, preferred_dir, occupied, bounds, part_bodies, self_ref,
                         counts, compact);
    if (orig_text.find(':') != orig_text.npos && (!seated || seated->true_dist > short_reach)) {
        const auto short_text = trim(orig_text.substr(0, orig_text.find(':')));
        if (!short_text.empty()) {
            const double ss = pref_desc_size(short_text, size_by_length, min_text_height, compact);
            const auto short_seated = seat_descriptor_near(
                b, short_text, ss, min_text_height, preferred_dir, occupied, bounds, part_bodies,
                self_ref, counts, strict_guard);
            if (short_seated && (!seated || short_seated->true_dist < seated->true_dist)) {
                text = short_text;
                seated = short_seated;
            }
        }
    }
    return seated;
}

std::map<std::string, std::string> compute_connector_ordinals(const PcbModel &m, const PcbEmitPolicy &p) {
    std::map<std::string, std::vector<std::string>> numbered;
    for (const auto &i : m.insts)
        if (const auto *fact = connector_fact(p.connectors, i.value); fact && fact->numbered_label)
            numbered[*fact->numbered_label].push_back(i.ref);
    std::map<std::string, std::string> ordinal;
    for (auto &[label, refs] : numbered) {
        std::sort(refs.begin(), refs.end());
        for (std::size_t n = 0; n < refs.size(); ++n)
            ordinal[refs[n]] = label + std::to_string(n);
    }
    return ordinal;
}

std::optional<DescriptorSeat> try_compact_fallback(
    const Box4 &b, std::string &text, bool size_by_length, double min_text_height,
    int preferred_dir, const DescriptorOccupancy &occ, const std::string &self_ref,
    QuantizationCounts *counts, bool compact) {
    const double tight_guard = labels::constant_mm(labels::constants::part_body_guard_tight);
    const std::string orig_text = text;
    std::vector<std::string> candidates{orig_text};
    if (const auto w2 = wrap_two_lines(orig_text))
        candidates.push_back(*w2);
    if (orig_text.find(':') != orig_text.npos) {
        const auto short_text = trim(orig_text.substr(0, orig_text.find(':')));
        if (!short_text.empty())
            candidates.push_back(short_text);
    }
    for (const std::string &cand : candidates) {
        const double sz = pref_desc_size(cand, size_by_length, min_text_height, compact);
        if (auto seated = seat_descriptor_near(b, cand, sz, min_text_height, preferred_dir,
                                               occ.compact_occupied, occ.bounds, occ.part_bodies,
                                               self_ref, counts, tight_guard, true, true, false)) {
            text = cand;
            return seated;
        }
    }
    return std::nullopt;
}

void emit_legacy_connector_descriptor(
    const Box4 &b, const std::string &desc, const std::string &ref, int direction,
    const Uid &uid, QuantizationCounts *counts, DescriptorOccupancy &occ,
    std::vector<Sexpr> &out) {
    double mx = (b.x0 + b.x1) / 2, my = (b.y0 + b.y1) / 2, x = mx, y = my;
    double size = std::max(labels::constants::descriptor_height.value, occ.min_text_height);
    bool clear = false;
    for (double gap : {1.8, 3.2, 4.6, 6., 7.6, 9.4}) {
        if (direction == 0) {
            x = mx;
            y = b.y1 + gap;
        } else if (direction == 1) {
            x = mx;
            y = b.y0 - gap;
        } else if (direction == 2) {
            x = b.x1 + gap;
            y = my;
        } else {
            x = b.x0 - gap;
            y = my;
        }
        if (!occ.occupied.hits(text_box(desc, x, y, size, labels::constants::label_margin.value), counts)) {
            clear = true;
            break;
        }
    }
    if (!clear) {
        auto seat = place_clear_label(b.x0, b.y0, b.x1, b.y1, desc, size, occ.occupied, nullptr,
                                      occ.bounds, counts);
        x = seat.x;
        y = seat.y;
    }
    out.push_back(silk_text(desc, x, y, size, uid("conn-desc:" + ref), counts, occ.min_text_stroke));
    occ.occupied.add(text_box(desc, x, y, size, labels::constants::label_margin.value), counts);
}

void emit_connector_descriptors(
    const PcbModel &m, const PcbEmitPolicy &p, const Uid &uid, QuantizationCounts *counts,
    DescriptorOccupancy &occ, const std::map<std::string, std::string> &ordinal,
    std::vector<Sexpr> &out) {
    for (const auto &i : m.insts) {
        if (!connector_fact(p.connectors, i.value) || !i.silk_label ||
            lookup(p.header_descriptions, i.ref))
            continue;
        std::string desc = ordinal.count(i.ref) ? ordinal.at(i.ref) : *i.silk_label;
        auto b = courtyard(i);
        std::array<double, layout::edge_count> distances{
            b.y0 - occ.raw_bounds.y0, occ.raw_bounds.y1 - b.y1,
            b.x0 - occ.raw_bounds.x0, occ.raw_bounds.x1 - b.x1};
        auto edge = std::min_element(distances.begin(), distances.end());
        if (!p.silk_to_floor && *edge > 12)
            continue;
        int direction = static_cast<int>(edge - distances.begin());
        if (p.silk_to_floor) {
            auto seated = seat_descriptor_with_fallbacks(b, desc, false, occ.min_text_height, direction,
                                                         occ.occupied, occ.bounds, occ.part_bodies,
                                                         i.ref, counts, m.daughter_mode);
            if (!seated)
                seated = try_compact_fallback(b, desc, false, occ.min_text_height, direction, occ,
                                              i.ref, counts, m.daughter_mode);
            if (!seated)
                continue;
            add_dual_occupied(occ.occupied, occ.compact_occupied, true, seated->box, counts);
            out.push_back(silk_text(desc, seated->x, seated->y, seated->size, uid("conn-desc:" + i.ref),
                                    counts, occ.min_text_stroke, seated->rot));
            continue;
        }
        emit_legacy_connector_descriptor(b, desc, i.ref, direction, uid, counts, occ, out);
    }
}

void emit_header_switch_descriptors(
    const PcbModel &m, const PcbEmitPolicy &p, const Uid &uid, QuantizationCounts *counts,
    DescriptorOccupancy &occ, std::vector<Sexpr> &out) {
    for (const auto &i : m.insts) {
        auto label = lookup(p.header_descriptions, i.ref);
        std::string prefix = "conn-desc";
        if (!label) {
            label = lookup(p.switch_descriptions, i.ref);
            prefix = "sw-desc";
        }
        if (!label)
            continue;
        auto b = courtyard(i);
        std::string text = *label;
        double size = (m.daughter_mode && occ.min_text_height > 0)
                          ? occ.min_text_height
                          : std::max(label_size(text), occ.min_text_height);
        if (p.silk_to_floor) {
            auto seated = seat_descriptor_with_fallbacks(b, text, true, occ.min_text_height, 0,
                                                         occ.occupied, occ.bounds, occ.part_bodies,
                                                         i.ref, counts, m.daughter_mode);
            if (!seated)
                seated = try_compact_fallback(b, text, true, occ.min_text_height, 0, occ,
                                              i.ref, counts, m.daughter_mode);
            if (!seated && m.daughter_mode)
                seated = seat_descriptor_near(b, text, size, occ.min_text_height, 0,
                                              occ.compact_occupied, occ.bounds, occ.part_bodies,
                                              i.ref, counts, 0.0, true, true, true);
            if (!seated)
                continue;
            add_dual_occupied(occ.occupied, occ.compact_occupied, true, seated->box, counts);
            out.push_back(silk_text(text, seated->x, seated->y, seated->size, uid(prefix + ":" + i.ref),
                                    counts, occ.min_text_stroke, seated->rot));
            continue;
        }
        ClearLabel seat = place_clear_label(b.x0, b.y0, b.x1, b.y1, text, size, occ.occupied,
                                            nullptr, occ.bounds, counts);
        if (seat.extra > 8 && text.find(':') != text.npos) {
            auto short_text = trim(text.substr(0, text.find(':')));
            double ss = std::max(label_size(short_text), occ.min_text_height);
            auto short_seat = place_clear_label(b.x0, b.y0, b.x1, b.y1, short_text, ss,
                                                occ.occupied, nullptr, occ.bounds, counts);
            if (short_seat.extra < seat.extra) {
                text = short_text;
                size = ss;
                seat = short_seat;
            }
        }
        occ.occupied.add(seat.box, counts);
        out.push_back(silk_text(text, seat.x, seat.y, size, uid(prefix + ":" + i.ref), counts,
                                occ.min_text_stroke));
    }
}

}

std::vector<Sexpr> descriptors(const PcbModel &m, const PcbEmitPolicy &p, const Uid &uid,
                               const Sexpr &doc, QuantizationCounts *counts,
                               const labels::LabelSeating *seats) {
    std::vector<Sexpr> out;
    DescriptorOccupancy occ{
        {m.origin_x, m.origin_y, m.origin_x + m.board_w, m.origin_y + m.board_h},
        {m.origin_x, m.origin_y, m.origin_x + m.board_w, m.origin_y + m.board_h},
        0.0,
        0.0,
        SilkBoxIndex{8},
        SilkBoxIndex{8},
        {}};
    init_floor_occupancy(m, p, doc, counts, occ);
    populate_descriptor_occupancy(m, p, doc, counts, seats, occ);
    const auto ordinal = compute_connector_ordinals(m, p);
    emit_connector_descriptors(m, p, uid, counts, occ, ordinal, out);
    emit_header_switch_descriptors(m, p, uid, counts, occ, out);
    return out;
}

}
