#include "route_pcb_internal.hpp"

#include <algorithm>
#include <cmath>

namespace schgen::route::pcb_detail {

namespace {

bool pad_faces_iso_gap(const IsoBoxInfo& info_a, const IsoBoxInfo& info_b, const IsoCorridor& corr,
                       Nm face_depth, const Box& pb, const std::string& owner) {
    const std::string prefix_a = info_a.ref + ".";
    const std::string prefix_b = info_b.ref + ".";
    const Box& ha = info_a.hull;
    const Box& hb = info_b.hull;
    if (owner.rfind(prefix_a, 0) == 0) {
        if (corr.is_horiz) return corr.horiz_ab ? (pb.x1 >= ha.x1 - face_depth) : (pb.x0 <= ha.x0 + face_depth);
        return corr.vert_ab ? (pb.y1 >= ha.y1 - face_depth) : (pb.y0 <= ha.y0 + face_depth);
    }
    if (owner.rfind(prefix_b, 0) == 0) {
        if (corr.is_horiz) return corr.horiz_ab ? (pb.x0 <= hb.x0 + face_depth) : (pb.x1 >= hb.x1 - face_depth);
        return corr.vert_ab ? (pb.y0 <= hb.y0 + face_depth) : (pb.y1 >= hb.y1 - face_depth);
    }
    return false;
}

std::optional<IsoCorridor> find_iso_corridor(const Box& ha, const Box& hb, Nm max_span) {
    const bool horiz_ab = ha.x1 < hb.x0;
    const bool horiz_ba = hb.x1 < ha.x0;
    const Nm overlap_y0 = std::max(ha.y0, hb.y0);
    const Nm overlap_y1 = std::min(ha.y1, hb.y1);
    const bool vert_ab = ha.y1 < hb.y0;
    const bool vert_ba = hb.y1 < ha.y0;
    const Nm overlap_x0 = std::max(ha.x0, hb.x0);
    const Nm overlap_x1 = std::min(ha.x1, hb.x1);
    if ((horiz_ab || horiz_ba) && overlap_y1 > overlap_y0) {
        const Nm gap_x0 = horiz_ab ? ha.x1 : hb.x1;
        const Nm gap_x1 = horiz_ab ? hb.x0 : ha.x0;
        if (gap_x1 - gap_x0 > max_span) return std::nullopt;
        return IsoCorridor{true, horiz_ab, false, Box{gap_x0, std::min(ha.y0, hb.y0), gap_x1, std::max(ha.y1, hb.y1)}};
    }
    if ((vert_ab || vert_ba) && overlap_x1 > overlap_x0) {
        const Nm gap_y0 = vert_ab ? ha.y1 : hb.y1;
        const Nm gap_y1 = vert_ab ? hb.y0 : ha.y0;
        if (gap_y1 - gap_y0 > max_span) return std::nullopt;
        return IsoCorridor{false, false, vert_ab, Box{std::min(ha.x0, hb.x0), gap_y0, std::max(ha.x1, hb.x1), gap_y1}};
    }
    if ((horiz_ab || horiz_ba) && (vert_ab || vert_ba)) {
        const Nm gap_x0 = horiz_ab ? ha.x1 : hb.x1;
        const Nm gap_x1 = horiz_ab ? hb.x0 : ha.x0;
        const Nm gap_y0 = vert_ab ? ha.y1 : hb.y1;
        const Nm gap_y1 = vert_ab ? hb.y0 : ha.y0;
        const double dx = static_cast<double>(gap_x1 - gap_x0);
        const double dy = static_cast<double>(gap_y1 - gap_y0);
        if (std::hypot(dx, dy) > static_cast<double>(max_span)) return std::nullopt;
        const bool is_horiz = dx >= dy;
        return is_horiz
            ? IsoCorridor{true, horiz_ab, false, Box{gap_x0, std::min(ha.y0, hb.y0), gap_x1, std::max(ha.y1, hb.y1)}}
            : IsoCorridor{false, false, vert_ab, Box{std::min(ha.x0, hb.x0), gap_y0, std::max(ha.x1, hb.x1), gap_y1}};
    }
    return std::nullopt;
}

std::optional<Box> find_iso_barrier_box(const IsoBoxInfo& info, const IsoBoxInfo& info_a,
                                        const IsoBoxInfo& info_b, const IsoCorridor& corr,
                                        const std::set<int>& bridge_nets, Nm face_depth,
                                        Nm non_iso_clear, const Board& board) {
    const std::string pref = info.ref + ".";
    bool have_sec = false, have_pri = false;
    Nm sec_lo = 0, sec_hi = 0, pri_lo = 0, pri_hi = 0;
    for (const Item& pad : board.fixed) {
        if (pad.kind != ItemKind::pad || pad.net == no_net || is_plane_net(board, pad.net) ||
            pad.owner.rfind(pref, 0) != 0)
            continue;
        const Box pb = pad.shape.bound();
        const Nm lo = corr.is_horiz ? pb.x0 : pb.y0;
        const Nm hi = corr.is_horiz ? pb.x1 : pb.y1;
        const bool faces = pad_faces_iso_gap(info_a, info_b, corr, face_depth, pb, pad.owner);
        if (bridge_nets.count(pad.net) != 0 && faces) {
            sec_lo = have_sec ? std::min(sec_lo, lo) : lo;
            sec_hi = have_sec ? std::max(sec_hi, hi) : hi;
            have_sec = true;
        } else if (bridge_nets.count(pad.net) == 0 && !faces) {
            pri_lo = have_pri ? std::min(pri_lo, lo) : lo;
            pri_hi = have_pri ? std::max(pri_hi, hi) : hi;
            have_pri = true;
        }
    }
    if (!have_sec || !have_pri) return std::nullopt;
    Nm gap0 = 0, gap1 = 0;
    if (pri_hi < sec_lo) {
        gap0 = pri_hi + non_iso_clear;
        gap1 = sec_lo - non_iso_clear;
    } else if (sec_hi < pri_lo) {
        gap0 = sec_hi + non_iso_clear;
        gap1 = pri_lo - non_iso_clear;
    } else {
        return std::nullopt;
    }
    if (gap1 - gap0 < non_iso_clear) return std::nullopt;
    return corr.is_horiz ? Box{gap0, info.hull.y0, gap1, info.hull.y1}
                         : Box{info.hull.x0, gap0, info.hull.x1, gap1};
}

void emit_iso_internal_barrier(const IsoBoxInfo& info, const IsoBoxInfo& info_a, const IsoBoxInfo& info_b,
                               const IsoCorridor& corr, const std::set<int>& bridge_nets,
                               Nm face_depth, Nm non_iso_clear, const Board& board,
                               std::set<std::string>& barrier_done, std::vector<Item>& bridge_keepouts) {
    if (!barrier_done.insert(info.ref).second) return;
    const std::optional<Box> barrier =
        find_iso_barrier_box(info, info_a, info_b, corr, bridge_nets, face_depth, non_iso_clear, board);
    if (!barrier) return;
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        if (board.rules.layers[layer].kind != LayerKind::signal) continue;
        bool safe = true;
        for (const Item& pad : board.fixed) {
            if (pad.kind != ItemKind::pad || pad.first > layer || layer > pad.last) continue;
            if (boxes_overlap(pad.shape.bound(), *barrier)) {
                safe = false;
                break;
            }
        }
        if (!safe) continue;
        const std::string owner = "ethernet_isolation_barrier_" + info.ref + "_" + board.rules.layers[layer].name;
        bridge_keepouts.push_back({ItemKind::keepout, no_net, layer, layer, rectangle(*barrier), 0, owner, 0});
    }
}

bool is_iso_ref_net(const Board& board, int net) {
    if (net == no_net) return false;
    if (board.references.count(net) != 0) return true;
    return std::any_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& layer) {
        return layer.kind == LayerKind::plane && layer.regions.size() == 1 && layer.regions[0].net == net;
    });
}

std::vector<std::size_t> count_net_pins(const Board& board) {
    std::vector<std::size_t> counts(board.nets.size(), 0);
    for (const Item& item : board.fixed) {
        if (item.kind == ItemKind::pad && item.net != no_net && static_cast<std::size_t>(item.net) < counts.size())
            ++counts[static_cast<std::size_t>(item.net)];
    }
    return counts;
}

bool is_excluded_iso_net(const Board& board, const std::vector<std::size_t>& net_pins, int net) {
    if (net == no_net || static_cast<std::size_t>(net) >= board.nets.size()) return true;
    if (is_plane_net(board, net)) return true;
    const std::string& name = board.nets[static_cast<std::size_t>(net)].name;
    if (name.empty() || name == "GND" || name.rfind("GND", 0) == 0 || name[0] == '+') return true;
    if (name.find("LED") != std::string::npos) return true;
    return net_pins[static_cast<std::size_t>(net)] > static_cast<std::size_t>(iso_bridge_max_net_pins.value);
}

void propagate_iso_bridge_nets(const Box& expanded,
                               const std::map<std::string, std::vector<const Item*>>& non_iso_comp_pads,
                               const Board& board, const std::vector<std::size_t>& net_pins,
                               std::set<int>& bridge_nets, std::set<std::string>& bridge_comps,
                               std::set<int>& bridge_ref_nets) {
    const std::size_t small_pins = static_cast<std::size_t>(iso_bridge_small_part_pins.value);
    const int passes = static_cast<int>(iso_bridge_passes.value);
    for (int pass = 0; pass < passes; ++pass) {
        bool changed = false;
        for (const auto& [comp, pads] : non_iso_comp_pads) {
            if (pads.empty() || pads.size() > small_pins) continue;
            bool all_in = true, has_bridge = false;
            for (const Item* pad : pads) {
                if (!box_center_inside(pad->shape.bound(), expanded)) {
                    all_in = false;
                    break;
                }
                if (pad->net != no_net && bridge_nets.count(pad->net) != 0) has_bridge = true;
            }
            if (!all_in || !has_bridge) continue;
            bridge_comps.insert(comp);
            for (const Item* pad : pads) {
                if (pad->net == no_net) continue;
                if (!is_excluded_iso_net(board, net_pins, pad->net)) {
                    if (bridge_nets.insert(pad->net).second) changed = true;
                } else if (is_plane_net(board, pad->net) && is_iso_ref_net(board, pad->net)) {
                    bridge_ref_nets.insert(pad->net);
                }
            }
        }
        if (!changed) break;
    }
}

void trim_bridge_layer_box(Box& layer_box, const Box& corridor, bool is_horiz, const Box& pb,
                           const Box& inflated, bool have_layer_keep, Nm layer_keep_lo, Nm layer_keep_hi) {
    Nm& t0 = is_horiz ? layer_box.y0 : layer_box.x0;
    Nm& t1 = is_horiz ? layer_box.y1 : layer_box.x1;
    Nm& l0 = is_horiz ? layer_box.x0 : layer_box.y0;
    Nm& l1 = is_horiz ? layer_box.x1 : layer_box.y1;
    const Nm pt0 = is_horiz ? pb.y0 : pb.x0;
    const Nm pt1 = is_horiz ? pb.y1 : pb.x1;
    const Nm pl0 = is_horiz ? pb.x0 : pb.y0;
    const Nm pl1 = is_horiz ? pb.x1 : pb.y1;
    const Nm it0 = is_horiz ? inflated.y0 : inflated.x0;
    const Nm it1 = is_horiz ? inflated.y1 : inflated.x1;
    const Nm mid_l = is_horiz ? (corridor.x0 + corridor.x1) / 2 : (corridor.y0 + corridor.y1) / 2;
    const auto trim_long = [&] {
        if (pl0 > mid_l) l1 = std::min(l1, pl0 - 1);
        else if (pl1 < mid_l) l0 = std::max(l0, pl1 + 1);
    };
    if (have_layer_keep) {
        if (it1 <= layer_keep_lo) t0 = std::max(t0, it1);
        else if (it0 >= layer_keep_hi) t1 = std::min(t1, it0);
        else if (pt1 <= layer_keep_lo) t0 = std::max(t0, pt1 + 1);
        else if (pt0 >= layer_keep_hi) t1 = std::min(t1, pt0 - 1);
        else trim_long();
        return;
    }
    const Nm mid_t = is_horiz ? (corridor.y0 + corridor.y1) / 2 : (corridor.x0 + corridor.x1) / 2;
    const Nm ct = (pt0 + pt1) / 2;
    if (ct < mid_t) {
        const Nm cand = std::max(t0, it1 < t1 ? it1 : pt1 + 1);
        if (cand < t1) t0 = cand;
        else if (pl0 > mid_l || pl1 < mid_l) trim_long();
        else t0 = cand;
    } else {
        const Nm cand = std::min(t1, it0 > t0 ? it0 : pt0 - 1);
        if (cand > t0) t1 = cand;
        else if (pl0 > mid_l || pl1 < mid_l) trim_long();
        else t1 = cand;
    }
}

bool compute_bridge_layer_keep(std::size_t layer, const IsoBoxInfo& info_a, const IsoBoxInfo& info_b,
                               const IsoCorridor& corr, const Box& expanded,
                               const std::set<int>& bridge_nets, Nm face_depth, const Board& board,
                               Nm& layer_keep_lo, Nm& layer_keep_hi) {
    bool have_layer_keep = false;
    const auto widen = [&](const Box& pb) {
        const Nm lo = corr.is_horiz ? pb.y0 : pb.x0;
        const Nm hi = corr.is_horiz ? pb.y1 : pb.x1;
        layer_keep_lo = have_layer_keep ? std::min(layer_keep_lo, lo) : lo;
        layer_keep_hi = have_layer_keep ? std::max(layer_keep_hi, hi) : hi;
        have_layer_keep = true;
    };
    for (const Item& pad : board.fixed) {
        if (pad.kind != ItemKind::pad || pad.net == no_net || pad.first > layer || layer > pad.last ||
            bridge_nets.count(pad.net) == 0)
            continue;
        const Box pb = pad.shape.bound();
        if (box_center_inside(pb, expanded) || pad_faces_iso_gap(info_a, info_b, corr, face_depth, pb, pad.owner))
            widen(pb);
    }
    if (!have_layer_keep) {
        const std::string prefix_a = info_a.ref + ".", prefix_b = info_b.ref + ".";
        for (const Item& pad : board.fixed) {
            if (pad.kind != ItemKind::pad || pad.net == no_net || pad.first > layer || layer > pad.last ||
                bridge_nets.count(pad.net) == 0)
                continue;
            if (pad.owner.rfind(prefix_a, 0) == 0 || pad.owner.rfind(prefix_b, 0) == 0) widen(pad.shape.bound());
        }
    }
    return have_layer_keep;
}

void emit_iso_bridge_pair_layers(const IsoBoxInfo& info_a, const IsoBoxInfo& info_b, const IsoCorridor& corr,
                                 const Box& expanded, const std::set<int>& bridge_nets,
                                 const std::set<std::string>& bridge_comps, const std::set<int>& bridge_ref_nets,
                                 Nm face_depth, Nm non_iso_clear, Board& board,
                                 std::vector<Item>& bridge_keepouts) {
    const std::string prefix_a = info_a.ref + ".", prefix_b = info_b.ref + ".";
    const auto is_bridge_ref_pad = [&](const Item& pad) {
        if (bridge_ref_nets.count(pad.net) == 0) return false;
        const std::size_t dot = pad.owner.find('.');
        return dot != std::string::npos && bridge_comps.count(pad.owner.substr(0, dot)) != 0;
    };
    const auto allowed_for_layer = [&](std::size_t layer) {
        std::set<int> allowed_set = bridge_nets;
        for (const Item& pad : board.fixed)
            if (pad.kind == ItemKind::pad && pad.first <= layer && layer <= pad.last && is_bridge_ref_pad(pad))
                allowed_set.insert(pad.net);
        return std::vector<int>(allowed_set.begin(), allowed_set.end());
    };
    const auto is_blocking_pad = [&](const Item& pad, std::size_t layer) {
        if (pad.kind != ItemKind::pad || pad.net == no_net || pad.first > layer || layer > pad.last) return false;
        if (bridge_nets.count(pad.net) != 0 || is_bridge_ref_pad(pad)) return false;
        return pad.owner.rfind(prefix_a, 0) != 0 && pad.owner.rfind(prefix_b, 0) != 0;
    };
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        if (board.rules.layers[layer].kind != LayerKind::signal) continue;
        Nm layer_keep_lo = 0, layer_keep_hi = 0;
        const bool have_layer_keep = compute_bridge_layer_keep(
            layer, info_a, info_b, corr, expanded, bridge_nets, face_depth, board, layer_keep_lo, layer_keep_hi);
        Box layer_box = corr.box;
        for (const Item& pad : board.fixed) {
            if (!is_blocking_pad(pad, layer)) continue;
            const Box pb = pad.shape.bound();
            const Box inflated = layout::grown(pb, non_iso_clear);
            if (boxes_overlap(inflated, layer_box))
                trim_bridge_layer_box(layer_box, corr.box, corr.is_horiz, pb, inflated,
                                      have_layer_keep, layer_keep_lo, layer_keep_hi);
        }
        if (layer_box.x1 <= layer_box.x0 || layer_box.y1 <= layer_box.y0) continue;
        bool safe = true;
        for (const Item& pad : board.fixed) {
            if (is_blocking_pad(pad, layer) && boxes_overlap(pad.shape.bound(), layer_box)) {
                safe = false;
                break;
            }
        }
        if (!safe) continue;
        const std::string owner =
            "ethernet_isolation_bridge_" + info_a.ref + "_" + info_b.ref + "_" + board.rules.layers[layer].name;
        board.iso_allowed[owner] = allowed_for_layer(layer);
        bridge_keepouts.push_back({ItemKind::keepout, no_net, layer, layer, rectangle(layer_box), 0, owner, 0});
    }
}

std::vector<IsoBoxInfo> collect_iso_box_infos(const std::map<std::string, Box>& iso_boxes,
                                              const Board& board, const std::vector<std::size_t>& net_pins) {
    std::vector<IsoBoxInfo> iso_list;
    iso_list.reserve(iso_boxes.size());
    for (const auto& [ref, hull] : iso_boxes) {
        const std::string pad_prefix = ref + ".";
        std::set<int> sig_nets;
        for (const Item& pad : board.fixed)
            if (pad.kind == ItemKind::pad && !is_excluded_iso_net(board, net_pins, pad.net) &&
                pad.owner.rfind(pad_prefix, 0) == 0)
                sig_nets.insert(pad.net);
        iso_list.push_back({ref, hull, std::move(sig_nets)});
    }
    return iso_list;
}

std::map<std::string, std::vector<const Item*>> collect_non_iso_comp_pads(
    const std::map<std::string, Box>& iso_boxes, const Board& board) {
    std::map<std::string, std::vector<const Item*>> non_iso_comp_pads;
    for (const Item& pad : board.fixed) {
        if (pad.kind != ItemKind::pad) continue;
        const std::size_t dot = pad.owner.find('.');
        if (dot == std::string::npos || dot == 0) continue;
        const std::string comp = pad.owner.substr(0, dot);
        if (iso_boxes.count(comp) == 0) non_iso_comp_pads[comp].push_back(&pad);
    }
    return non_iso_comp_pads;
}

}

std::map<std::string, Box> collect_and_emit_iso_outer_keepouts(const std::map<std::string, Box>& iso_void_boxes,
                                                               const std::vector<std::size_t>& outer_sides,
                                                               Board& board) {
    const std::string iso_prefix = "ethernet_isolation_keepout_";
    const std::string iso_ko_bridge_prefix = "ethernet_isolation_keepout_bridge_";
    std::map<std::string, Box> iso_boxes;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::keepout || item.owner.rfind(iso_prefix, 0) != 0 ||
            item.owner.rfind(iso_ko_bridge_prefix, 0) == 0)
            continue;
        const std::size_t tail = item.owner.rfind('_');
        if (tail == std::string::npos || tail <= iso_prefix.size()) continue;
        iso_boxes.emplace(item.owner.substr(iso_prefix.size(), tail - iso_prefix.size()), item.shape.bound());
    }
    for (const auto& [ref, hull] : iso_void_boxes) iso_boxes.emplace(ref, hull);
    for (const auto& [ref, hull] : iso_boxes) {
        const std::string pad_prefix = ref + ".";
        const Shape rect = rectangle(hull);
        for (const std::size_t side : outer_sides) {
            const std::string owner = "ethernet_isolation_outer_" + ref + "_" + board.rules.layers[side].name;
            std::vector<int>& allowed = board.iso_allowed[owner];
            for (const Item& pad : board.fixed)
                if (pad.kind == ItemKind::pad && pad.net != no_net && pad.first <= side && side <= pad.last &&
                    pad.owner.rfind(pad_prefix, 0) == 0)
                    allowed.push_back(pad.net);
            sort_unique_ints(allowed);
            board.fixed.push_back({ItemKind::keepout, no_net, side, side, rect, 0, owner, 0});
        }
    }
    return iso_boxes;
}

void emit_iso_bridge_keepouts(const std::map<std::string, Box>& iso_boxes, Board& board) {
    if (iso_boxes.size() < 2) return;
    const std::vector<std::size_t> net_pins = count_net_pins(board);
    const std::vector<IsoBoxInfo> iso_list = collect_iso_box_infos(iso_boxes, board, net_pins);
    const std::map<std::string, std::vector<const Item*>> non_iso_comp_pads =
        collect_non_iso_comp_pads(iso_boxes, board);
    const Nm max_span = static_cast<Nm>(iso_bridge_max_span.value);
    const Nm pad_reach = static_cast<Nm>(iso_bridge_pad_reach.value);
    const Nm face_depth = static_cast<Nm>(iso_bridge_face_depth.value);
    const Nm non_iso_clear = std::max(board.rules.edge_clearance, static_cast<Nm>(iso_bridge_non_iso_clear.value));
    std::vector<Item> bridge_keepouts;
    std::set<std::string> barrier_done;
    for (std::size_t ia = 0; ia < iso_list.size(); ++ia) {
        for (std::size_t ib = ia + 1; ib < iso_list.size(); ++ib) {
            const IsoBoxInfo& info_a = iso_list[ia];
            const IsoBoxInfo& info_b = iso_list[ib];
            std::set<int> bridge_nets;
            for (const int net : info_a.sig_nets)
                if (info_b.sig_nets.count(net) != 0) bridge_nets.insert(net);
            if (bridge_nets.empty()) continue;
            const std::optional<IsoCorridor> corr = find_iso_corridor(info_a.hull, info_b.hull, max_span);
            if (!corr) continue;
            for (const Item& pad : board.fixed) {
                if (pad.kind != ItemKind::pad || is_excluded_iso_net(board, net_pins, pad.net)) continue;
                if (pad_faces_iso_gap(info_a, info_b, *corr, face_depth, pad.shape.bound(), pad.owner))
                    bridge_nets.insert(pad.net);
            }
            emit_iso_internal_barrier(info_a, info_a, info_b, *corr, bridge_nets, face_depth, non_iso_clear,
                                      board, barrier_done, bridge_keepouts);
            emit_iso_internal_barrier(info_b, info_a, info_b, *corr, bridge_nets, face_depth, non_iso_clear,
                                      board, barrier_done, bridge_keepouts);
            const Box expanded = layout::grown(corr->box, pad_reach);
            std::set<std::string> bridge_comps;
            std::set<int> bridge_ref_nets;
            propagate_iso_bridge_nets(expanded, non_iso_comp_pads, board, net_pins, bridge_nets, bridge_comps, bridge_ref_nets);
            emit_iso_bridge_pair_layers(info_a, info_b, *corr, expanded, bridge_nets, bridge_comps, bridge_ref_nets,
                                        face_depth, non_iso_clear, board, bridge_keepouts);
        }
    }
    board.fixed.insert(board.fixed.end(), bridge_keepouts.begin(), bridge_keepouts.end());
}

}
