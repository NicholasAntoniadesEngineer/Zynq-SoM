#include "pcb_silk_internal.hpp"

namespace schgen::pcb_emission {
namespace {

using namespace silk_detail;

std::unordered_map<std::string, const labels::LabelSeat *> build_seat_map(
    const labels::LabelSeating &seating, std::size_t &shown) {
    std::unordered_map<std::string, const labels::LabelSeat *> seats;
    shown = 0;
    for (const auto &seat : seating.seats) {
        if (!seats.emplace(seat.reference, &seat).second)
            throw PcbEmissionError(seat.reference + ": two label seats share one reference");
        if (seat.seat != labels::Seat::hidden)
            ++shown;
    }
    return seats;
}

void apply_reference_seat(Sexpr &prop, const PcbEmitPolicy &p, const labels::LabelSeat &seat,
                          std::size_t &applied) {
    auto *fields = std::get_if<SexprList>(&prop.v);
    const bool already_hidden = is_hidden_node(prop);
    if (seat.seat == labels::Seat::hidden) {
        if (!already_hidden) {
            fields->erase(std::remove_if(fields->begin(), fields->end(),
                                         [](const Sexpr &field) { return tag(field, "hide"); }),
                          fields->end());
            const auto layer = std::find_if(fields->begin(), fields->end(),
                                            [](const Sexpr &field) { return tag(field, "layer"); });
            if (layer == fields->end())
                throw PcbEmissionError(seat.reference + ": reference has no layer to hide on");
            fields->insert(layer + 1, node("hide", {sym("yes")}));
        }
        return;
    }
    if (already_hidden) {
        ++applied;
        return;
    }
    auto *at = child(prop, "at");
    if (!at)
        throw PcbEmissionError(seat.reference + ": reference lost its placement");
    *at = node("at", {num(layout::to_mm(seat.local.x)), num(layout::to_mm(seat.local.y)),
                      num(seat.upright ? layout::constants::quarter_degrees.value : 0)});
    prop = set_font_size(std::move(prop), seat.height);
    if (p.drc_floors) {
        if (Sexpr *effects = child(prop, "effects")) {
            if (Sexpr *font = child(*effects, "font")) {
                if (Sexpr *thick = child(*font, "thickness")) {
                    auto *ta = std::get_if<SexprList>(&thick->v);
                    double cur = 0;
                    if (ta && ta->size() > 1 && sexpr_num((*ta)[1], cur) &&
                        cur < p.drc_floors->text_thickness)
                        (*ta)[1] = num(p.drc_floors->text_thickness);
                }
            }
        }
    }
    if (font_size(prop, 0) != seat.height)
        throw PcbEmissionError(seat.reference + ": reference has no font to size");
    ++applied;
}

void merge_routed_vias(const SexprList &root, PcbModel &routed_model) {
    const double dedup_tol = via_dedup_tol_mm.value;
    for (const Sexpr &item : root) {
        const auto parsed = parse_via_node(item);
        if (!parsed || (parsed->size <= 0.0 && parsed->drill <= 0.0))
            continue;
        bool duplicate = false;
        for (const PcbCheckCopper &existing : routed_model.copper) {
            if (existing.kind == "via" && std::fabs(existing.x - parsed->x) <= dedup_tol &&
                std::fabs(existing.y - parsed->y) <= dedup_tol) {
                duplicate = true;
                break;
            }
        }
        if (duplicate)
            continue;
        PcbCheckCopper via;
        via.kind = "via";
        via.x = parsed->x;
        via.y = parsed->y;
        via.size = std::max(parsed->size, parsed->drill);
        via.drill = parsed->drill;
        double net_val = 0.0;
        if (child_num(item, "net", net_val)) {
            for (const auto &[name, net_id] : routed_model.net_numbers) {
                if (static_cast<double>(net_id) == net_val) {
                    via.net = net_id;
                    via.net_name = name;
                    break;
                }
            }
        }
        routed_model.copper.push_back(std::move(via));
    }
}

void strip_old_descriptors(SexprList &root, const PcbModel &routed_model, bool have_stem,
                           const std::string &board_uid) {
    std::set<std::string> old_desc_uuids;
    if (have_stem) {
        for (const auto &inst : routed_model.insts) {
            for (const char *seq : {"0", "1"}) {
                old_desc_uuids.insert(
                    schematic_stable_uuid({board_uid, "pcb-id", "conn-desc:" + inst.ref, seq}));
                old_desc_uuids.insert(
                    schematic_stable_uuid({board_uid, "pcb-id", "sw-desc:" + inst.ref, seq}));
            }
        }
    }
    root.erase(
        std::remove_if(root.begin(), root.end(), [&](const Sexpr &item) {
            if (!tag(item, "gr_text"))
                return false;
            const std::string id = uuid_of(item);
            if (starts(id, "conn-desc:") || starts(id, "sw-desc:"))
                return true;
            return !id.empty() && old_desc_uuids.count(id) != 0;
        }),
        root.end());
}

}

void seat_references(const PcbModel &m, const PcbEmitPolicy &p, Sexpr &doc,
                     const labels::LabelSeating &seating) {
    if (seating.seats.size() != m.insts.size())
        throw PcbEmissionError("label seats do not match the placed parts");
    std::size_t shown = 0;
    std::size_t applied = 0;
    const auto seats = build_seat_map(seating, shown);
    for (auto &footprint : std::get<SexprList>(doc.v)) {
        if (!tag(footprint, "footprint"))
            continue;
        for (auto &prop : std::get<SexprList>(footprint.v)) {
            auto *fields = std::get_if<SexprList>(&prop.v);
            if (!fields || fields->size() <= 2)
                continue;
            const bool is_ref_prop =
                (tag(prop, "property") && sexpr_text((*fields)[1]) == "Reference") ||
                (tag(prop, "fp_text") && sexpr_text((*fields)[1]) == "reference");
            if (!is_ref_prop)
                continue;
            const auto *ref = std::get_if<std::string>(&(*fields)[2].v);
            const auto found = ref ? seats.find(*ref) : seats.end();
            if (found == seats.end())
                throw PcbEmissionError("a placed reference has no label seat");
            apply_reference_seat(prop, p, *found->second, applied);
            break;
        }
    }
    if (applied != shown)
        throw PcbEmissionError("a seated label has no reference to carry it");
}

std::string refresh_routed_silkscreen(const PcbModel &base_model, const PcbEmitPolicy &policy,
                                      const std::string &routed_board_text) {
    if (!policy.silk_to_floor || routed_board_text.empty())
        return routed_board_text;
    Sexpr doc = sexpr_loads(routed_board_text);
    auto *root_ptr = std::get_if<SexprList>(&doc.v);
    if (!root_ptr)
        return routed_board_text;
    PcbModel routed_model = base_model;
    merge_routed_vias(*root_ptr, routed_model);
    std::optional<labels::LabelSeating> new_seats;
    if (policy.labels) {
        new_seats = labels::seat_labels(routed_model, policy);
        seat_references(routed_model, policy, doc, *new_seats);
    }
    const bool want_descriptors =
        policy.labels || !policy.switch_descriptions.empty() || !policy.header_descriptions.empty();
    if (want_descriptors) {
        const bool have_stem = !policy.board_stem.empty();
        const std::string board_uid =
            have_stem ? schematic_stable_uuid({policy.board_stem, "pcb"}) : std::string();
        const std::string title_uuid =
            have_stem ? schematic_stable_uuid({board_uid, "pcb-id", "som-silk:label", "0"}) : std::string();
        strip_old_descriptors(*root_ptr, routed_model, have_stem, board_uid);
        {
            const auto pre_obstacles = collect_pad_obstacles(doc);
            std::array<std::vector<CommittedBox>, labels::face_count> pre_boxes;
            SanitizeIndex pre_spatial;
            pre_spatial.init(pre_obstacles);
            collect_fp_property_boxes(*root_ptr, pre_boxes, pre_spatial);
            seat_gr_texts_clear_of_obstacles(routed_model, policy, doc, title_uuid, pre_obstacles,
                                             pre_boxes, pre_spatial, root_ptr->size());
        }
        std::map<std::string, std::size_t> seqs;
        Uid uid = [&](const std::string &key) {
            return have_stem
                       ? schematic_stable_uuid({board_uid, "pcb-id", key, std::to_string(seqs[key]++)})
                       : key + ":" + std::to_string(seqs[key]++);
        };
        auto fresh_descriptors = descriptors(routed_model, policy, uid, doc, nullptr, new_seats ? &*new_seats : nullptr);
        root_ptr->insert(root_ptr->end(), fresh_descriptors.begin(), fresh_descriptors.end());
    }
    sanitize_silk_graphics(routed_model, policy, doc);
    return sexpr_dumps(doc) + "\n";
}

int declutter(const PcbModel &m, Sexpr &doc, QuantizationCounts *counts) {
    Box4 bounds{m.origin_x, m.origin_y, m.origin_x + m.board_w, m.origin_y + m.board_h};
    SilkBoxIndex top(8), bottom(8), placed_top(8), placed_bottom(8);
    std::unordered_map<std::string, Box4> courts;
    for (const auto &i : m.insts) {
        auto b = courtyard(i);
        top.add(b, counts);
        if (i.side == "bottom")
            bottom.add(b, counts);
        courts[i.ref] = b;
    }
    for (auto b : collect_gr_text_boxes(doc, 1))
        top.add(b, counts);
    auto &root = std::get<SexprList>(doc.v);
    for (const auto &n : root)
        if (tag(n, "footprint") || tag(n, "module")) {
            auto [a, b] = collect_fp_silk_gfx(n);
            for (auto r : a)
                top.add(r, counts);
            for (auto r : b)
                bottom.add(r, counts);
        }
    int moved = 0;
    for (const auto &row : collect_refdes_rows(doc, courts, 1)) {
        auto &occ = row.bottom ? bottom : top;
        auto &placed = row.bottom ? placed_bottom : placed_top;
        auto move =
            place_refdes(row.court, row.ref, row.size, row.text_box, occ, placed, bounds, row.fp_x,
                         row.fp_y, row.cos_a, row.sin_a, .8, .02, 8, 1e-9, .5, {.78, .62}, counts);
        placed.add(move.add_box, counts);
        if (move.moved) {
            auto &prop = std::get<SexprList>(root.at(row.footprint_index).v).at(row.property_index);
            auto at = child(prop, "at");
            if (!at)
                throw PcbEmissionError("reference lost its placement");
            auto &xy = std::get<SexprList>(at->v);
            xy.at(1) = num(move.local_x);
            xy.at(2) = num(move.local_y);
            if (move.size != row.size)
                prop = set_font_size(std::move(prop), move.size);
            ++moved;
        }
    }
    return moved;
}

}
