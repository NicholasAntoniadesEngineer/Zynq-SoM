#include "schgen/label_seats.hpp"

#include "pcb_emit_internal.hpp"
#include "schgen/layout_kernel.hpp"

#include <cmath>
#include <map>
#include <numeric>
#include <optional>
#include <unordered_map>

namespace schgen::labels {
namespace {

using layout::Box;
using layout::Face;
using layout::Nm;
using layout::Point;
using layout::Turn;

enum class Block : std::uint8_t { pad, part, label, module, mark, edge, nearer };

enum class Side : std::uint8_t { above, below, right, left };

inline constexpr std::size_t block_count = 7;
inline constexpr char glyph = 'x';
inline constexpr unsigned char continuation_mask = 0xc0, continuation_bits = 0x80;
inline constexpr std::array flat_sides{Side::above, Side::below, Side::right, Side::left};
inline constexpr std::array upright_sides{Side::left, Side::right, Side::above, Side::below};
inline constexpr std::array<const char*, block_count> block_names{
    "over a pad or drill", "over a part", "over another label", "under the module",
    "over the module title", "off the board", "nearer another part"};

struct Claim {
    Box box;
    Block block = Block::pad;
    std::size_t owner = 0;
};

class Occupancy {
public:
    void add(Box box, Block block, std::size_t owner) {
        const std::size_t index = claims_.size();
        claims_.push_back({box, block, owner});
        for (Nm column = cell_of(box.x0); column <= cell_of(box.x1); ++column)
            for (Nm row = cell_of(box.y0); row <= cell_of(box.y1); ++row) cells_[key_of(column, row)].push_back(index);
    }
    template <typename Blocks>
    const Claim* first(Box box, Blocks&& blocks) const {
        for (Nm column = cell_of(box.x0); column <= cell_of(box.x1); ++column)
            for (Nm row = cell_of(box.y0); row <= cell_of(box.y1); ++row) {
                const auto cell = cells_.find(key_of(column, row));
                if (cell == cells_.end()) continue;
                for (const std::size_t index : cell->second)
                    if (layout::overlaps(claims_[index].box, box) && blocks(claims_[index])) return &claims_[index];
            }
        return nullptr;
    }

private:
    static Nm cell_of(Nm coordinate) {
        const Nm cell = static_cast<Nm>(layout::constants::hash_cell.value);
        const Nm quotient = coordinate / cell;
        return coordinate % cell < 0 ? quotient - 1 : quotient;
    }
    static std::uint64_t key_of(Nm column, Nm row) {
        const auto shift = static_cast<unsigned>(layout::constants::key_shift.value);
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(column)) << shift) |
               static_cast<std::uint64_t>(static_cast<std::uint32_t>(row));
    }

    std::vector<Claim> claims_;
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> cells_;
};

enum class Priority : std::uint8_t { interface_part, major_part, passive_part };

struct Subject {
    Face face = Face::top;
    Point at;
    Turn turn = Turn::none;
    Box court, body, own_body;
    bool silk = false, interface = false;
    Priority priority = Priority::passive_part;
    std::size_t pads = 0;
};

struct Tally {
    std::size_t tried = 0;
    std::array<std::size_t, block_count> blocked{};
};

Face face_named(const PcbCheckInstance& instance) {
    if (instance.side == "top") return Face::top;
    if (instance.side == "bottom") return Face::bottom;
    throw LabelError("labels: " + instance.ref + " sits on an unknown side " + instance.side);
}

const char* face_name(Face face) { return face == Face::top ? "top" : "bottom"; }

Occupancy& on(std::array<Occupancy, face_count>& faces, Face face) { return faces[static_cast<std::size_t>(face)]; }

bool draws_reference(const Sexpr& document) {
    const auto* root = std::get_if<SexprList>(&document.v);
    if (!root) return false;
    for (const Sexpr& node : *root) {
        const auto* property = std::get_if<SexprList>(&node.v);
        if (!property || !pcb_emission::tag(node, "property") || property->size() <= 2) continue;
        const auto* name = std::get_if<std::string>(&(*property)[1].v);
        if (!name || *name != "Reference") continue;
        bool silk = false;
        for (const Sexpr& field : *property) {
            const auto* entry = std::get_if<SexprList>(&field.v);
            if (!entry) continue;
            if (pcb_emission::tag(field, "hide")) {
                if (entry->size() <= 1) return false;
                const auto* sym = std::get_if<Sexpr::Sym>(&(*entry)[1].v);
                const auto* str = std::get_if<std::string>(&(*entry)[1].v);
                if ((sym && sym->name == "yes") || (str && *str == "yes")) return false;
                continue;
            }
            if (!pcb_emission::tag(field, "layer") || entry->size() <= 1) continue;
            const auto* text = std::get_if<std::string>(&(*entry)[1].v);
            silk = text && text->find("SilkS") != std::string::npos;
        }
        return silk;
    }
    return false;
}

Box pad_box(const PcbCheckInstance& instance, const Subject& subject, std::size_t pad) {
    const auto& [name, type, x, y, rotation, width, height] = instance.mod->pads[pad];
    const auto half = pad_half_extent(width, height, rotation);
    const Point centre{layout::nearest_nm(x), layout::nearest_nm(y)};
    const Nm reach_x = layout::ceil_nm(half.first), reach_y = layout::ceil_nm(half.second);
    return layout::placed(Box{centre.x - reach_x, centre.y - reach_y, centre.x + reach_x, centre.y + reach_y},
                          subject.at, subject.turn);
}

bool drilled(const PcbCheckInstance& instance, std::size_t pad) {
    const std::string& type = std::get<1>(instance.mod->pads[pad]);
    return type == "thru_hole" || type == "np_thru_hole";
}

Box box_of(const Box4& box) {
    return {layout::nearest_nm(box.x0), layout::nearest_nm(box.y0), layout::nearest_nm(box.x1),
            layout::nearest_nm(box.y1)};
}

Priority priority_of(const PcbCheckInstance& instance, bool is_interface) {
    if (is_interface) return Priority::interface_part;
    if (instance.part_class.has_value()) {
        switch (*instance.part_class) {
        case PartClass::integrated_circuit:
        case PartClass::transistor:
        case PartClass::inductor:
        case PartClass::diode:
        case PartClass::crystal:
        case PartClass::transformer:
        case PartClass::fuse:
            return Priority::major_part;
        default:
            break;
        }
    }
    return Priority::passive_part;
}

Subject subject_of(const PcbCheckInstance& instance, const PcbEmitPolicy& policy) {
    if (!instance.mod || !instance.mod->bbox)
        throw LabelError("labels: " + instance.ref + " has no footprint courtyard to seat a label beside");
    Subject subject;
    subject.face = face_named(instance);
    subject.at = {layout::to_nm(instance.x), layout::to_nm(instance.y)};
    subject.turn = layout::turn_of(instance.rotation);
    subject.court = layout::placed(box_of(*instance.mod->bbox), subject.at, subject.turn);
    subject.own_body = instance.mod->body
                           ? layout::placed(box_of(*instance.mod->body), subject.at, subject.turn)
                           : subject.court;
    subject.body = layout::united(subject.court, subject.own_body);
    subject.silk = draws_reference(instance.mod->document);
    subject.interface = pcb_emission::interface_label_part(instance, policy);
    subject.priority = priority_of(instance, subject.interface);
    subject.pads = instance.mod->pads.size();
    return subject;
}

}

Box title_box(const PcbModel& model) {
    if (!model.som_core) throw LabelError("labels: a board without a module has no module title");
    const Box4& core = *model.som_core;
    const Box4 flat = text_box(module_title, 0, 0, constants::title_height.value, constants::label_margin.value);
    const Nm wide = 2 * layout::ceil_nm(flat.x1), tall = 2 * layout::ceil_nm(flat.y1);
    const Nm margin = layout::ceil_nm(constants::label_margin.value);
    const Nm step = static_cast<Nm>(constants::label_step.value);
    const Nm left = layout::nearest_nm(core.x0 + constants::title_indent.value) - margin;
    const Nm top = layout::nearest_nm(core.y0 + constants::title_rise.value) - margin;
    const Nm right = layout::nearest_nm(core.x1) - wide, bottom = layout::nearest_nm(core.y1) - tall;
    std::vector<Box> courts;
    for (const auto& instance : model.insts)
        if (instance.side == "top" && instance.mod && instance.mod->bbox)
            courts.push_back(layout::placed(box_of(*instance.mod->bbox), {layout::to_nm(instance.x), layout::to_nm(instance.y)},
                                            layout::turn_of(instance.rotation)));
    for (Nm y = top; y <= bottom; y += step)
        for (Nm x = left; x <= right; x += step) {
            const Box seat{x, y, x + wide, y + tall};
            if (std::none_of(courts.begin(), courts.end(), [&](const Box& court) {
                    return std::min(seat.x1, court.x1) > std::max(seat.x0, court.x0) && std::min(seat.y1, court.y1) > std::max(seat.y0, court.y0);
                }))
                return seat;
        }
    throw LabelError("labels: no clear place inside the module outline for the module title");
}

namespace {

Nm side_limit(const Box& court, const Box& extent, Side side) {
    const bool along_x = side == Side::above || side == Side::below;
    return along_x ? std::max(extent.x1, court.width() / 2) : std::max(extent.y1, court.height() / 2);
}

Point seat_centre(const Box& court, const Box& extent, Side side, Nm ring, Nm slide) {
    const Nm mid_x = (court.x0 + court.x1) / 2, mid_y = (court.y0 + court.y1) / 2;
    switch (side) {
    case Side::above: return {mid_x + slide, court.y0 - ring - extent.y1};
    case Side::below: return {mid_x + slide, court.y1 + ring + extent.y1};
    case Side::right: return {court.x1 + ring + extent.x1, mid_y + slide};
    case Side::left: break;
    }
    return {court.x0 - ring - extent.x1, mid_y + slide};
}

std::optional<Block> blocker(const Occupancy& face, const Occupancy& other_face, const Box& outline,
                             const Subject& subject, const Box& label, Point centre, std::size_t part,
                             bool avoid_opposite_body, Nm body_guard, Nm centre_reach) {
    if (!layout::inside(label, outline)) return Block::edge;
    if (const Claim* claim = face.first(label, [](const Claim&) { return true; })) return claim->block;
    if (avoid_opposite_body && other_face.first(label, [&](const Claim& claim) {
            return claim.block == Block::part && claim.owner != part;
        }))
        return Block::part;
    if (face.first(layout::grown(label, body_guard), [&](const Claim& claim) {
            return claim.block == Block::part && claim.owner != part;
        }))
        return Block::part;
    const Nm reach = static_cast<Nm>(constants::label_reach.value);
    const Nm own_sq = layout::squared_gap(label, subject.court);
    const Nm own_dist = own_sq > 0 ? static_cast<Nm>(std::ceil(std::sqrt(static_cast<double>(own_sq)))) : Nm{0};
    if (own_dist > reach) return Block::nearer;
    const Box centre_box{centre.x, centre.y, centre.x, centre.y};
    const Nm centre_sq = layout::squared_gap(centre_box, subject.court);
    if (centre_sq > layout::squared(centre_reach)) return Block::nearer;
    const Nm max_body_reach = static_cast<Nm>(constants::label_max_body_reach.value);
    const Nm centre_body_sq = layout::squared_gap(centre_box, subject.own_body);
    if (centre_body_sq > layout::squared(max_body_reach)) return Block::nearer;
    const Nm own_body_sq = layout::squared_gap(label, subject.own_body);
    const Nm ref_sq = std::max(own_sq, own_body_sq);
    const Nm ref_dist = ref_sq > 0 ? static_cast<Nm>(std::ceil(std::sqrt(static_cast<double>(ref_sq)))) : Nm{0};
    if (face.first(layout::grown(label, ref_dist + 1), [&](const Claim& claim) {
            return claim.block == Block::part && claim.owner != part &&
                   layout::squared_gap(label, claim.box) <= ref_sq;
        }))
        return Block::nearer;
    const Nm ref_centre_sq = std::max(centre_sq, centre_body_sq);
    const Nm ref_centre_dist = ref_centre_sq > 0 ? static_cast<Nm>(std::ceil(std::sqrt(static_cast<double>(ref_centre_sq)))) : Nm{0};
    if (face.first(layout::grown(centre_box, ref_centre_dist + 1), [&](const Claim& claim) {
            return claim.block == Block::part && claim.owner != part &&
                   layout::squared_gap(centre_box, claim.box) < ref_centre_sq;
        }))
        return Block::nearer;
    return std::nullopt;
}

bool seat_one(const Occupancy& face, const Occupancy& other_face, const Box& outline, const Subject& subject,
              std::size_t part, const PcbEmitPolicy& policy, LabelSeat& seat, Tally& tally) {
    const Nm step = static_cast<Nm>(constants::label_step.value), reach = static_cast<Nm>(constants::label_reach.value);
    const Nm strict_guard = static_cast<Nm>(constants::part_body_guard.value);
    const Nm tight_guard = static_cast<Nm>(constants::part_body_guard_tight.value);
    const Nm strict_centre_reach = static_cast<Nm>(constants::label_centre_reach.value);
    const Nm fallback_centre_reach = static_cast<Nm>(constants::label_centre_reach_fallback.value);
    const double fab_floor = board_fabrication().profile.number(fabricator_key::silk_height);
    const double floor = policy.drc_floors ? std::max(policy.drc_floors->text_height, fab_floor) : fab_floor;
    const double preferred = std::max(constants::label_height.value, floor);
    std::vector<double> heights{preferred};
    if (floor < preferred && floor >= fab_floor) heights.push_back(floor);
    const auto try_ring = [&](Nm ring, bool avoid_opposite_body, Nm body_guard, Nm centre_reach) {
        for (const double height : heights)
            for (const bool upright : {false, true}) {
                const Box extent = label_extent(seat.reference, height, upright);
                const auto& sides = upright ? upright_sides : flat_sides;
                Nm widest = 0;
                for (const Side side : sides) widest = std::max(widest, side_limit(subject.court, extent, side));
                for (Nm slide = 0; slide <= widest; slide += step)
                    for (const Side side : sides) {
                        if (slide > side_limit(subject.court, extent, side)) continue;
                        for (const Nm offset : {slide, -slide}) {
                            if (slide == 0 && offset != slide) continue;
                            const Point centre = seat_centre(subject.court, extent, side, ring, offset);
                            const Box label = layout::shifted(extent, centre);
                            ++tally.tried;
                            if (const auto block = blocker(face, other_face, outline, subject, label, centre, part,
                                                           avoid_opposite_body, body_guard, centre_reach)) {
                                ++tally.blocked[static_cast<std::size_t>(*block)];
                                continue;
                            }
                            seat.seat = ring == 0 ? Seat::beside : Seat::apart;
                            seat.centre = centre;
                            seat.box = label;
                            seat.upright = upright;
                            seat.height = height;
                            return true;
                        }
                    }
            }
        return false;
    };
    const auto try_tier = [&](Nm body_guard, Nm centre_reach) {
        if (try_ring(0, true, body_guard, centre_reach)) return true;
        if (try_ring(0, false, body_guard, centre_reach)) return true;
        for (Nm ring = step; ring <= reach; ring += step)
            if (try_ring(ring, true, body_guard, centre_reach)) return true;
        return false;
    };
    if (try_tier(strict_guard, strict_centre_reach)) return true;
    return try_tier(tight_guard, fallback_centre_reach);
}

std::string unseated(const Tally& tally) {
    std::ostringstream text;
    text << "no free seat within " << layout::to_mm(static_cast<Nm>(constants::label_reach.value))
         << " mm of its part; " << tally.tried << " positions tried";
    for (std::size_t block = 0; block < block_count; ++block)
        if (tally.blocked[block] != 0) text << ", " << tally.blocked[block] << " " << block_names[block];
    return text.str();
}

Turn inverse(Turn turn) {
    return static_cast<Turn>((layout::turn_count - static_cast<int>(turn)) % layout::turn_count);
}

std::string summary(const LabelSeating& seating) {
    std::ostringstream text;
    FaceCount all;
    for (const FaceCount& face : seating.faces) {
        all.beside += face.beside;
        all.apart += face.apart;
        all.hidden += face.hidden;
    }
    text << "reference labels: " << seating.seats.size() << " parts; " << all.beside << " seated beside their part, "
         << all.apart << " seated farther out, " << all.hidden << " hidden\n";
    for (const Face face : {Face::top, Face::bottom}) {
        const FaceCount& count = seating.on(face);
        text << "  " << face_name(face) << ": " << count.beside << " beside, " << count.apart << " farther out, "
             << count.hidden << " hidden\n";
    }
    for (const LabelSeat& seat : seating.seats)
        if (seat.seat == Seat::hidden)
            text << "  hidden " << seat.reference << " (" << face_name(seat.face) << "): " << seat.reason << "\n";
    return text.str();
}

}

Box label_extent(const std::string& reference, double height, bool upright) {
    std::size_t count = 0;
    for (const unsigned char byte : reference)
        if ((byte & continuation_mask) != continuation_bits) ++count;
    if (count == 0) throw LabelError("labels: a part has an empty reference");
    const Box4 flat = text_box(std::string(count, glyph), 0, 0, height, constants::label_margin.value);
    const Nm guard = static_cast<Nm>(constants::label_guard.value);
    const Nm wide = layout::ceil_nm(flat.x1) + guard, high = layout::ceil_nm(flat.y1) + guard;
    return upright ? Box{-high, -wide, high, wide} : Box{-wide, -high, wide, high};
}

LabelSeating seat_labels(const PcbModel& model, const PcbEmitPolicy& policy) {
    const Nm pad_clearance = policy.drc_floors ? layout::ceil_nm(policy.drc_floors->silk_clearance) : Nm{0};
    const Nm edge_inset = std::max(static_cast<Nm>(constants::label_inset.value), pad_clearance);
    const Box board = box_of({model.origin_x, model.origin_y, model.origin_x + model.board_w,
                              model.origin_y + model.board_h});
    const Box outline = layout::grown(board, -edge_inset);
    std::array<Occupancy, face_count> faces;
    std::vector<Subject> subjects;
    std::map<std::string, std::size_t> known;
    for (std::size_t part = 0; part < model.insts.size(); ++part) {
        const PcbCheckInstance& instance = model.insts[part];
        if (!known.emplace(instance.ref, part).second)
            throw LabelError("labels: two parts share the reference " + instance.ref);
        subjects.push_back(subject_of(instance, policy));
        const Subject& subject = subjects.back();
        on(faces, subject.face).add(subject.body, Block::part, part);
        for (std::size_t pad = 0; pad < subject.pads; ++pad) {
            const Box box = layout::grown(pad_box(instance, subject, pad), pad_clearance);
            on(faces, subject.face).add(box, Block::pad, part);
            if (drilled(instance, pad)) on(faces, layout::opposite(subject.face)).add(box, Block::pad, part);
        }
    }
    for (const PcbCheckCopper& copper : model.copper) {
        if (copper.kind != "via") continue;
        const Point centre{layout::nearest_nm(copper.x), layout::nearest_nm(copper.y)};
        const Nm reach = layout::ceil_nm(copper.size / 2) + pad_clearance;
        for (Occupancy& face : faces)
            face.add({centre.x - reach, centre.y - reach, centre.x + reach, centre.y + reach}, Block::pad,
                     model.insts.size());
    }
    for (const auto& body : {model.som_keepout, model.som_core})
        if (body) on(faces, Face::top).add(box_of(*body), Block::module, model.insts.size());
    if (model.som_core) on(faces, Face::top).add(title_box(model), Block::mark, model.insts.size());

    std::vector<std::size_t> order(model.insts.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (subjects[a].priority != subjects[b].priority) return subjects[a].priority < subjects[b].priority;
        if (subjects[a].pads != subjects[b].pads) return subjects[a].pads > subjects[b].pads;
        return model.insts[a].ref < model.insts[b].ref;
    });

    LabelSeating seating;
    seating.seats.resize(model.insts.size());
    for (const std::size_t part : order) {
        const Subject& subject = subjects[part];
        LabelSeat& seat = seating.seats[part];
        seat.reference = model.insts[part].ref;
        seat.face = subject.face;
        FaceCount& count = seating.faces[static_cast<std::size_t>(subject.face)];
        Tally tally;
        if (!policy.labels) {
            seat.reason = "labels are disabled by policy";
        } else if (policy.interface_reference_labels_only && !subject.interface) {
            seat.reason = "non-interface reference label hidden by policy";
        } else if (!subject.silk) {
            seat.reason = "its footprint draws no reference on the silk layer";
        } else if (seat_one(on(faces, subject.face), on(faces, layout::opposite(subject.face)), outline, subject, part,
                            policy, seat, tally)) {
            seat.local = layout::turned(Point{seat.centre.x - subject.at.x, seat.centre.y - subject.at.y},
                                        inverse(subject.turn));
            if (layout::placed(seat.local, subject.at, subject.turn) != seat.centre)
                throw LabelError("labels: the seat of " + seat.reference + " does not survive its part's rotation");
            on(faces, subject.face).add(seat.box, Block::label, part);
        } else {
            seat.reason = unseated(tally);
        }
        if (seat.seat == Seat::beside) ++count.beside;
        else if (seat.seat == Seat::apart) ++count.apart;
        else ++count.hidden;
    }
    seating.report = summary(seating);
    return seating;
}

}
