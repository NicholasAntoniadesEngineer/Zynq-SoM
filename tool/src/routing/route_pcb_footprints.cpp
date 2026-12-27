#include "route_pcb_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace schgen::route::pcb_detail {

namespace {

enum class TouchMode : std::uint8_t { none, thru_hole_only, thru_hole_or_centered };

std::optional<Box> footprint_fab_bound(const Sexpr& footprint, const Frame& frame) {
    std::optional<Box> fab_bound;
    const auto widen_fab = [&](double lx, double ly) {
        widen_box_point(fab_bound, turned(lx, ly, frame.turn, frame));
    };
    for (const char* kind : {"fp_line", "fp_rect", "fp_poly", "fp_circle", "fp_arc"})
        for (const Sexpr* graphic : children(footprint, kind)) {
            const Sexpr* layer = child(*graphic, "layer");
            const std::string lname = layer ? text_at(*layer, 1) : std::string();
            if (lname != "F.Fab" && lname != "B.Fab") continue;
            const std::string tag = head(*graphic);
            if (tag == "fp_rect") {
                const Sexpr* s = child(*graphic, "start");
                const Sexpr* e = child(*graphic, "end");
                if (!s || !e) continue;
                const double sx = need(*s, 1, "fab rect"), sy = need(*s, 2, "fab rect");
                const double ex = need(*e, 1, "fab rect"), ey = need(*e, 2, "fab rect");
                widen_fab(sx, sy);
                widen_fab(ex, sy);
                widen_fab(ex, ey);
                widen_fab(sx, ey);
            } else if (tag == "fp_circle") {
                const Sexpr* c = child(*graphic, "center");
                const Sexpr* e = child(*graphic, "end");
                if (!c || !e) continue;
                const double cx = need(*c, 1, "fab circle"), cy = need(*c, 2, "fab circle");
                const double ex = need(*e, 1, "fab circle"), ey = need(*e, 2, "fab circle");
                const Point wc = turned(cx, cy, frame.turn, frame);
                const Nm rad = nm(std::hypot(ex - cx, ey - cy));
                widen_box(fab_bound, Box{wc.x - rad, wc.y - rad, wc.x + rad, wc.y + rad});
            } else if (tag == "fp_poly") {
                if (const Sexpr* pts = child(*graphic, "pts"))
                    for (const Sexpr* xy : children(*pts, "xy"))
                        widen_fab(need(*xy, 1, "fab poly"), need(*xy, 2, "fab poly"));
            } else {
                for (const char* pt_key : {"start", "mid", "end"})
                    if (const Sexpr* pt = child(*graphic, pt_key))
                        widen_fab(need(*pt, 1, "fab graphic"), need(*pt, 2, "fab graphic"));
            }
        }
    return fab_bound;
}

bool is_crystal_footprint(const Sexpr& footprint) {
    for (const char* key : {"tags", "descr"}) {
        for (const Sexpr* entry : children(footprint, key)) {
            const SexprList* items = list_of(*entry);
            if (!items) continue;
            for (std::size_t idx = 1; idx < items->size(); ++idx) {
                std::string lower = text_at(*entry, idx);
                for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (lower.find("crystal") != std::string::npos || lower.find("resonator") != std::string::npos)
                    return true;
            }
        }
    }
    return false;
}

void record_pad_for_body_ko(const std::string& pad_name, const Item& added, FootprintState& fp) {
    if (fp.crystal_meta) {
        if (added.drill > 0 || added.first != added.last) {
            fp.crystal_single_face = false;
        } else {
            if (!fp.crystal_face) fp.crystal_face = added.first;
            else if (*fp.crystal_face != added.first) fp.crystal_single_face = false;
            widen_box(fp.crystal_pad_bound, added.shape.bound());
            if (added.net != no_net) fp.crystal_own_nets.push_back(added.net);
        }
    }
    if ((!fp.inductor_ref && !fp.diode_ref) || added.first != added.last) return;
    const Box box = added.shape.bound();
    const auto [it, fresh] = fp.smd_pads.emplace(pad_name, PadSpan{box, added.net, added.first, true});
    if (!fresh) {
        it->second.bound = layout::united(it->second.bound, box);
        if (it->second.face != added.first) it->second.same_face = false;
    }
}

bool assign_pad_layers(const Sexpr& pad, bool drilled, std::size_t rear, Item& item) {
    if (drilled) {
        item.first = 0;
        item.last = rear;
        return true;
    }
    const Sexpr* on = child(pad, "layers");
    bool front = false, back = false;
    if (on)
        for (std::size_t index = 1; index < list_of(*on)->size(); ++index) {
            const std::string layer = text_at(*on, index);
            front = front || layer == "F.Cu" || layer == "*.Cu";
            back = back || layer == "B.Cu" || layer == "*.Cu";
        }
    if (!front && !back) return false;
    item.first = front ? 0 : rear;
    item.last = back ? rear : 0;
    return true;
}

void assign_pad_shape(const Sexpr& pad, const std::string& type, const std::string& form,
                      Point centre, double wide, double tall, double angle,
                      Item& item, Board& board, ReadNotes& read, std::vector<Shape>& custom_part_shapes) {
    if (type == "np_thru_hole") {
        item.net = no_net;
        item.shape = disc(centre, std::max(item.drill, nm(std::max(wide, tall))) / 2);
    } else if (form == "circle") {
        item.shape = disc(centre, nm(wide) / 2);
    } else if (form == "oval") {
        const double round = std::min(wide, tall) / 2;
        item.shape = oriented(centre, wide / 2 - round, tall / 2 - round, angle, nm(round));
    } else if (form == "roundrect") {
        const Sexpr* ratio = child(pad, "roundrect_rratio");
        const double round = (ratio ? need(*ratio, 1, "corner ratio") : 0) * std::min(wide, tall);
        item.shape = oriented(centre, wide / 2 - round, tall / 2 - round, angle, nm(round));
    } else if (form == "custom") {
        resolve_custom_pad_shape(pad, centre, wide, tall, angle, item, board, read, custom_part_shapes);
    } else {
        if (form != "rect") read.approximated.push_back(item.owner + " (" + form + " pad taken as its size rectangle)");
        item.shape = oriented(centre, wide / 2, tall / 2, angle, 0);
    }
}

void parse_single_pad(const Sexpr& pad, const std::map<int, int>& net_of, FootprintState& fp,
                      Board& board, ReadNotes& read) {
    ++read.pads;
    ++fp.pad_count;
    const std::string name = text_at(pad, 1), type = text_at(pad, 2), form = text_at(pad, 3);
    const Sexpr* where = child(pad, "at");
    const Sexpr* size = child(pad, "size");
    if (!where || !size) throw RouteError("route: pad " + fp.reference + "." + name + " has no position or size");
    const Point centre = turned(need(*where, 1, "pad position"), need(*where, 2, "pad position"), fp.frame.turn, fp.frame);
    const double angle = number_at(*where, 3).value_or(0);
    const double wide = need(*size, 1, "pad size"), tall = need(*size, 2, "pad size");
    Item item;
    item.kind = ItemKind::pad;
    item.net = net_index(pad, net_of);
    item.owner = fp.reference + "." + name;
    const Sexpr* local = child(pad, "clearance");
    item.clearance = local ? nm(need(*local, 1, "pad clearance")) : fp.part_clearance;
    const bool drilled = type == "thru_hole" || type == "np_thru_hole";
    if (drilled) fp.any_drilled = true;
    if (const Sexpr* drill = child(pad, "drill")) {
        const bool oval = text_at(*drill, 1) == "oval";
        const double first = need(*drill, oval ? 2 : 1, "drill"), second = number_at(*drill, oval ? 3 : 2).value_or(first);
        item.drill = nm(std::max(first, second));
    }
    const std::size_t rear = board.rules.layers.size() - 1;
    if (!assign_pad_layers(pad, drilled, rear, item)) return;
    const Sexpr* mask = child(pad, "solder_mask_margin");
    const Nm mask_margin = mask ? nm(need(*mask, 1, "solder mask margin")) : 0;
    if (item.net == no_net && !drilled && form == "circle" && (fp.fiducial_ref || (fp.single_pad && mask_margin > 0))) {
        const Nm optical_margin = std::max(mask_margin, static_cast<Nm>(fiducial_min_margin.value));
        item.clearance = std::max(item.clearance, board.rules.classes.front().clearance) + optical_margin;
        item.guard = std::max(item.guard, item.clearance);
    }
    std::vector<Shape> custom_part_shapes;
    assign_pad_shape(pad, type, form, centre, wide, tall, angle, item, board, read, custom_part_shapes);
    if (drilled && item.drill >= static_cast<Nm>(mounting_hole_min_drill.value)) {
        const Box pad_box = item.shape.bound();
        const Nm pad_r = std::max((pad_box.x1 - pad_box.x0) / 2, (pad_box.y1 - pad_box.y0) / 2);
        fp.mount_hole = PendingMountHole{centre, pad_r, item.drill, item.net};
    }
    record_pad_for_body_ko(name, item, fp);
    const std::size_t pad_id = board.fixed.size();
    board.fixed.push_back(std::move(item));
    const Item& parent = board.fixed[pad_id];
    if (!custom_part_shapes.empty() && parent.net != no_net && parent.first == parent.last) {
        for (const Shape& part_shape : custom_part_shapes)
            board.custom_pad_parts.push_back({parent.net, parent.first, pad_id, part_shape});
    }
}

void try_build_inductor_or_diode_ko(const Sexpr& footprint, const FootprintState& fp, const Board& board,
                                    std::vector<PendingBodyKo>& pending_body_kos) {
    if ((!fp.inductor_ref && !fp.diode_ref) || fp.any_drilled || fp.smd_pads.size() != 2) return;
    const PadSpan& first_pad = fp.smd_pads.begin()->second;
    const PadSpan& second_pad = std::next(fp.smd_pads.begin())->second;
    if (!first_pad.same_face || !second_pad.same_face || first_pad.face != second_pad.face) return;
    const Box total = layout::united(first_pad.bound, second_pad.bound);
    const Nm span = std::max(total.x1 - total.x0, total.y1 - total.y0);
    const Nm gap_x = std::max(second_pad.bound.x0 - first_pad.bound.x1, first_pad.bound.x0 - second_pad.bound.x1);
    const Nm gap_y = std::max(second_pad.bound.y0 - first_pad.bound.y1, first_pad.bound.y0 - second_pad.bound.y1);
    const Nm inset = board.rules.classes.front().clearance / 2;
    const Nm min_span = static_cast<Nm>(fp.diode_ref ? diode_ko_min_span.value : inductor_keepout_min_span.value);
    const Nm min_gap = static_cast<Nm>(fp.diode_ref ? diode_ko_min_gap.value : inductor_keepout_min_gap.value);
    std::optional<Box> core;
    if (span >= min_span) {
        if (gap_x >= gap_y && gap_x >= min_gap) {
            const Nm x0 = std::min(first_pad.bound.x1, second_pad.bound.x1) + inset;
            const Nm x1 = std::max(first_pad.bound.x0, second_pad.bound.x0) - inset;
            const Nm y0 = std::min(first_pad.bound.y0, second_pad.bound.y0);
            const Nm y1 = std::max(first_pad.bound.y1, second_pad.bound.y1);
            if (x0 < x1 && y0 < y1) core = Box{x0, y0, x1, y1};
        } else if (gap_y >= min_gap) {
            const Nm x0 = std::min(first_pad.bound.x0, second_pad.bound.x0);
            const Nm x1 = std::max(first_pad.bound.x1, second_pad.bound.x1);
            const Nm y0 = std::min(first_pad.bound.y1, second_pad.bound.y1) + inset;
            const Nm y1 = std::max(first_pad.bound.y0, second_pad.bound.y0) - inset;
            if (x0 < x1 && y0 < y1) core = Box{x0, y0, x1, y1};
        }
    }
    if (!core) return;
    const std::optional<Box> fab_bound = footprint_fab_bound(footprint, fp.frame);
    const Box raw_body = fab_bound ? layout::united(*fab_bound, *core) : total;
    const Box body = clamp_box(raw_body, board.outline);
    if (body.x0 >= body.x1 || body.y0 >= body.y1) return;
    std::vector<int> own_nets;
    if (first_pad.net != no_net) own_nets.push_back(first_pad.net);
    if (second_pad.net != no_net && second_pad.net != first_pad.net) own_nets.push_back(second_pad.net);
    pending_body_kos.push_back({fp.reference, first_pad.face, body, std::move(own_nets),
                                fp.diode_ref ? BodyKoKind::diode : BodyKoKind::inductor});
}

void finalize_footprint_keepouts(const Sexpr& footprint, FootprintState& fp,
                                 const std::vector<std::size_t>& outer_sides, Board& board,
                                 const ReadNotes& read, std::vector<PendingBodyKo>& pending_body_kos) {
    if (fp.pad_count == 1 && fp.mount_hole) {
        const Nm keepout_r = std::max(fp.mount_hole->pad_r,
                                      fp.mount_hole->drill / 2 + static_cast<Nm>(mounting_washer_margin.value));
        const Shape washer = disc(fp.mount_hole->centre, keepout_r);
        for (const std::size_t side : outer_sides) {
            const std::string owner = "mounting_hole_keepout_" + fp.reference + "_" +
                                      std::to_string(read.footprints) + "_" + board.rules.layers[side].name;
            if (fp.mount_hole->net != no_net) board.iso_allowed[owner] = {fp.mount_hole->net};
            board.fixed.push_back({ItemKind::keepout, no_net, side, side, washer, 0, owner, 0});
        }
    }
    if (fp.crystal_meta && !fp.any_drilled &&
        fp.pad_count >= static_cast<std::size_t>(crystal_body_min_pins.value) &&
        fp.pad_count <= static_cast<std::size_t>(crystal_body_max_pins.value) &&
        fp.crystal_face.has_value() && fp.crystal_single_face && fp.crystal_pad_bound.has_value()) {
        const std::optional<Box> fab_bound = footprint_fab_bound(footprint, fp.frame);
        const Box raw_body = fab_bound ? layout::united(*fab_bound, *fp.crystal_pad_bound) : *fp.crystal_pad_bound;
        const Box body = clamp_box(raw_body, board.outline);
        if (body.x0 < body.x1 && body.y0 < body.y1) {
            sort_unique_ints(fp.crystal_own_nets);
            pending_body_kos.push_back({fp.reference, *fp.crystal_face, body, std::move(fp.crystal_own_nets),
                                        BodyKoKind::crystal});
        }
    } else {
        try_build_inductor_or_diode_ko(footprint, fp, board, pending_body_kos);
    }
}

void add_body_keepout_layer(const PendingBodyKo& ko, const Shape& rect, std::size_t layer,
                            const std::string& owner, TouchMode touch_mode, bool allow_own_nets,
                            Board& board) {
    std::vector<int>& allowed = board.iso_allowed[owner];
    if (allow_own_nets) {
        for (const int net : ko.own_nets)
            if (net != no_net) allowed.push_back(net);
    }
    if (touch_mode != TouchMode::none) {
        for (const Item& item : board.fixed) {
            if (item.kind != ItemKind::pad || item.net == no_net || item.first > layer || layer > item.last ||
                !touching(item.shape, rect))
                continue;
            if (item.drill > 0) {
                allowed.push_back(item.net);
            } else if (touch_mode == TouchMode::thru_hole_or_centered && pad_center_inside_box(item, ko.body)) {
                allowed.push_back(item.net);
            }
        }
    }
    sort_unique_ints(allowed);
    board.fixed.push_back({ItemKind::keepout, no_net, layer, layer, rect, 0, owner, 0});
}

bool inductor_opp_has_centered_smd(const Board& board, const PendingBodyKo& ko, const Shape& rect, std::size_t opp) {
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net == no_net || item.drill > 0 ||
            item.first > opp || opp > item.last || !touching(item.shape, rect))
            continue;
        if (pad_center_inside_box(item, ko.body)) return true;
    }
    return false;
}

}

std::vector<PendingBodyKo> parse_footprints(const Sexpr& pcb, const std::map<int, int>& net_of,
                                            const std::vector<std::size_t>& outer_sides,
                                            Board& board, ReadNotes& read) {
    std::vector<PendingBodyKo> pending_body_kos;
    for (const Sexpr* footprint : children(pcb, "footprint")) {
        ++read.footprints;
        const Sexpr* at = child(*footprint, "at");
        if (!at) throw RouteError("route: a footprint has no position");
        FootprintState fp;
        fp.frame = {need(*at, 1, "footprint position"), need(*at, 2, "footprint position"),
                    number_at(*at, 3).value_or(0)};
        for (const Sexpr* property : children(*footprint, "property"))
            if (text_at(*property, 1) == "Reference") fp.reference = text_at(*property, 2);
        const Sexpr* own = child(*footprint, "clearance");
        fp.part_clearance = own ? nm(need(*own, 1, "footprint clearance")) : 0;
        fp.crystal_meta = is_crystal_footprint(*footprint);
        fp.inductor_ref = fp.reference.size() >= 2 && fp.reference[0] == 'L' &&
                          std::isdigit(static_cast<unsigned char>(fp.reference[1])) != 0;
        fp.diode_ref = fp.reference.size() >= 2 && fp.reference[0] == 'D' &&
                       std::isdigit(static_cast<unsigned char>(fp.reference[1])) != 0;
        fp.fiducial_ref = fp.reference.rfind("FID", 0) == 0;
        const auto pads = children(*footprint, "pad");
        fp.single_pad = pads.size() == 1;
        for (const Sexpr* pad : pads)
            parse_single_pad(*pad, net_of, fp, board, read);
        finalize_footprint_keepouts(*footprint, fp, outer_sides, board, read, pending_body_kos);
    }
    return pending_body_kos;
}

void emit_body_keepouts(const std::vector<PendingBodyKo>& pending_body_kos, Board& board) {
    const std::size_t rear = board.rules.layers.size() - 1;
    for (const PendingBodyKo& ko : pending_body_kos) {
        const Shape rect = rectangle(ko.body);
        if (ko.kind == BodyKoKind::diode) {
            add_body_keepout_layer(ko, rect, ko.face, "diode_body_keepout_" + ko.ref, TouchMode::none, true, board);
            continue;
        }
        if (ko.kind == BodyKoKind::crystal) {
            add_body_keepout_layer(ko, rect, ko.face, "crystal_body_keepout_" + ko.ref, TouchMode::none, true, board);
            const std::size_t adj = ko.face == 0 ? 1 : (rear > 0 ? rear - 1 : rear);
            if (adj < board.rules.layers.size() && adj != ko.face && board.rules.layers[adj].kind == LayerKind::signal) {
                add_body_keepout_layer(ko, rect, adj,
                                       "crystal_body_keepout_" + ko.ref + "_" + board.rules.layers[adj].name,
                                       TouchMode::thru_hole_only, true, board);
            }
            continue;
        }
        add_body_keepout_layer(ko, rect, ko.face, "inductor_core_keepout_" + ko.ref, TouchMode::none, true, board);
        for (std::size_t layer = 1; layer < rear; ++layer)
            if (board.rules.layers[layer].kind == LayerKind::signal)
                add_body_keepout_layer(ko, rect, layer,
                                       "inductor_core_keepout_" + ko.ref + "_" + board.rules.layers[layer].name,
                                       TouchMode::thru_hole_only, false, board);
        if (rear > 0) {
            const std::size_t opp = rear - ko.face;
            if (opp != ko.face && board.rules.layers[opp].kind == LayerKind::signal) {
                const bool opp_has_smd = inductor_opp_has_centered_smd(board, ko, rect, opp);
                const std::string owner = (opp_has_smd ? "inductor_core_keepout_" : "inductor_opp_keepout_") +
                                          ko.ref + "_" + board.rules.layers[opp].name;
                add_body_keepout_layer(ko, rect, opp, owner,
                                       opp_has_smd ? TouchMode::thru_hole_or_centered : TouchMode::thru_hole_only,
                                       false, board);
            }
        }
    }
}

}
