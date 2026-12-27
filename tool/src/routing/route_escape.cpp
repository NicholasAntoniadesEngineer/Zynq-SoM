#include "schgen/route_escape.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_run.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <sstream>
#include <iomanip>

namespace schgen::route {
namespace {

Nm up(double value) { return static_cast<Nm>(std::ceil(value)); }

Nm diagonal(Nm gap) { return up(static_cast<double>(gap) * constants::diagonal_ratio.value); }

Nm leg(Nm hypotenuse, Nm side) {
    if (side >= hypotenuse) return 0;
    const double h = static_cast<double>(hypotenuse), s = static_cast<double>(side);
    return up(std::sqrt(h * h - s * s));
}

std::vector<Nm> settled(const std::vector<Nm>& wanted) {
    struct Block {
        double sum = 0;
        std::size_t count = 0;
        double mean() const { return sum / static_cast<double>(count); }
    };
    std::vector<Block> blocks;
    for (const Nm value : wanted) {
        blocks.push_back({static_cast<double>(value), 1});
        while (blocks.size() > 1 && blocks[blocks.size() - 2].mean() > blocks.back().mean()) {
            blocks[blocks.size() - 2].sum += blocks.back().sum;
            blocks[blocks.size() - 2].count += blocks.back().count;
            blocks.pop_back();
        }
    }
    std::vector<Nm> out;
    for (const Block& block : blocks) out.insert(out.end(), block.count, static_cast<Nm>(std::llround(block.mean())));
    return out;
}

}

EscapeInward escape_inward(Nm via_pad, Nm via_drill, Nm clearance, Nm hole_gap) {
    EscapeInward out;
    out.reach = std::max(clearance, static_cast<Nm>(constants::pad_mask_dam.value)) + via_pad / 2;
    out.spacing = std::max(via_pad + clearance, via_drill + hole_gap);
    out.between = 2 * out.reach + out.spacing;
    return out;
}

EscapeRoom escape_room(const EscapeRow& row) {
    if (row.pitch <= 0 || row.span < 0) throw RouteError("route: an escape row needs a pitch and a length");
    EscapeRoom room;
    const std::vector<EscapeLane>& lanes = row.lanes;
    const std::size_t count = lanes.size();
    for (std::size_t index = 0; index < count; ++index) {
        if (lanes[index].along < 0 || lanes[index].along > row.span || (index > 0 && lanes[index].along <= lanes[index - 1].along)) throw RouteError("route: the lanes of an escape row must lie along it in order");
        if (row.pitch - row.pad_width / 2 - lanes[index].width / 2 < std::max(row.clearance, lanes[index].clearance))
            room.unfit = "a track does not pass its neighbour's pad at this pitch";
    }
    if (count == 0 || !room.unfit.empty()) return room;
    const auto half = [&](std::size_t index) { return lanes[index].drilled() ? std::max(lanes[index].via_pad, lanes[index].width) / 2 : lanes[index].width / 2; };
    const auto apart = [&](std::size_t one, std::size_t two) { return std::max(lanes[one].clearance, lanes[two].clearance); };
    std::vector<Nm> from(count), gaps(count, 0), shift(count);
    for (std::size_t index = 0; index < count; ++index) from[index] = lanes[index].along;
    for (std::size_t index = 0; index + 1 < count; ++index) {
        const Nm clear = apart(index, index + 1);
        gaps[index] = std::max(half(index) + clear + lanes[index + 1].width / 2, lanes[index].width / 2 + clear + half(index + 1));
    }
    std::vector<Nm> wanted(count), sums(count, 0);
    for (std::size_t index = 1; index < count; ++index) sums[index] = sums[index - 1] + gaps[index - 1];
    for (std::size_t index = 0; index < count; ++index) wanted[index] = from[index] - sums[index];
    const std::vector<Nm> base = settled(wanted);
    room.paths.resize(count);
    for (std::size_t index = 0; index < count; ++index) {
        room.paths[index].offset = base[index] + sums[index];
        shift[index] = room.paths[index].offset - from[index];
    }
    Nm first = 0;
    for (std::size_t index = 0; index < count; ++index)
        first = std::max(first, diagonal(std::max(row.clearance, lanes[index].clearance) + lanes[index].width / 2) - (row.pitch - row.pad_width / 2));
    const auto stagger = [&](std::size_t inner, std::size_t outer) {
        const Nm along = std::abs(from[outer] - from[inner]);
        return std::max<Nm>(0, diagonal(lanes[inner].width / 2 + lanes[outer].width / 2 + apart(inner, outer)) - along);
    };
    std::vector<Nm> least(count, first);
    for (bool moved = true; moved;) {
        moved = false;
        for (std::size_t index = count; index-- > 0;) {
            if (shift[index] <= 0) continue;
            Nm turn = least[index];
            if (index + 1 < count && shift[index + 1] > 0) turn = std::max(turn, room.paths[index + 1].turn + stagger(index, index + 1));
            room.paths[index].turn = turn;
        }
        for (std::size_t index = 0; index < count; ++index) {
            if (shift[index] >= 0) continue;
            Nm turn = least[index];
            if (index > 0 && shift[index - 1] < 0) turn = std::max(turn, room.paths[index - 1].turn + stagger(index, index - 1));
            room.paths[index].turn = turn;
        }
        for (std::size_t index = 0; index < count; ++index)
            room.paths[index].bend = shift[index] == 0 ? 0 : room.paths[index].turn + std::abs(shift[index]);
        for (std::size_t index = 0; index + 1 < count; ++index) {
            if (shift[index] <= 0 || shift[index + 1] >= 0) continue;
            const bool left_waits = shift[index] < -shift[index + 1];
            const std::size_t waits = left_waits ? index : index + 1, goes = left_waits ? index + 1 : index;
            if (least[waits] < room.paths[goes].bend) {
                least[waits] = room.paths[goes].bend;
                moved = true;
            }
        }
    }
    Nm field = 0;
    const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
    for (std::size_t index = 0; index < count; ++index) {
        field = std::max(field, room.paths[index].bend);
        if (lanes[index].drilled()) field = std::max(field, std::max({row.clearance, lanes[index].clearance, mask_dam}) + lanes[index].via_pad / 2);
    }
    std::vector<std::size_t> drilled;
    for (std::size_t index = 0; index < count; ++index)
        if (lanes[index].drilled()) drilled.push_back(index);
    const auto spacing = [&](std::size_t one, std::size_t two) {
        return std::max(lanes[one].via_pad / 2 + lanes[two].via_pad / 2 + apart(one, two), lanes[one].via_drill / 2 + lanes[two].via_drill / 2 + row.hole_gap);
    };
    room.levels = 1;
    for (bool clash = true; clash && room.levels < drilled.size();) {
        clash = false;
        for (std::size_t at = 0; at + room.levels < drilled.size() && !clash; ++at) {
            const std::size_t one = drilled[at], two = drilled[at + room.levels];
            if (room.paths[two].offset - room.paths[one].offset < spacing(one, two)) clash = true;
        }
        if (clash) ++room.levels;
    }
    for (std::size_t at = 0; at < drilled.size(); ++at)
        for (std::size_t next = at + 1; next < drilled.size() && next - at < room.levels; ++next) {
            const std::size_t one = drilled[at], two = drilled[next];
            const std::size_t rise = (next % room.levels > at % room.levels) ? next % room.levels - at % room.levels : at % room.levels - next % room.levels;
            const Nm need = leg(spacing(one, two), room.paths[two].offset - room.paths[one].offset);
            room.step = std::max(room.step, (need + static_cast<Nm>(rise) - 1) / static_cast<Nm>(rise));
        }
    for (std::size_t at = 0; at < drilled.size(); ++at) room.paths[drilled[at]].level = at % room.levels;
    const auto slant = [&](std::size_t index) { return capsule(Point{from[index], room.paths[index].turn}, Point{room.paths[index].offset, room.paths[index].bend}, (lanes[index].width + 1) / 2); };
    for (const std::size_t index : drilled) {
        const Nm rise = static_cast<Nm>(room.paths[index].level) * room.step;
        for (std::size_t other = 0; other < count; ++other) {
            if (other == index || room.paths[other].bend == 0) continue;
            const Nm clear = apart(index, other);
            const Shape bent = slant(other);
            const auto clear_at = [&](Nm depth) { return route::apart(disc(Point{room.paths[index].offset, depth}, lanes[index].via_pad / 2), bent, clear); };
            Nm low = field + rise;
            if (clear_at(low)) continue;
            Nm high = std::max(low, room.paths[other].bend) + lanes[index].via_pad / 2 + clear + lanes[other].width / 2;
            while (high - low > 1) {
                const Nm middle = low + (high - low) / 2;
                if (clear_at(middle)) high = middle;
                else low = middle;
            }
            field = std::max(field, high - rise);
        }
    }
    const Nm deepest = field + static_cast<Nm>(room.levels - 1) * room.step;
    const Nm edge_low = -row.pad_width / 2, edge_high = row.span + row.pad_width / 2;
    Nm low = edge_low, high = edge_high;
    for (std::size_t index = 0; index < count; ++index) {
        EscapePath& path = room.paths[index];
        path.end = lanes[index].drilled() ? field + static_cast<Nm>(path.level) * room.step : deepest;
        const Nm clear = std::max(row.clearance, lanes[index].clearance);
        room.front = std::max(room.front, path.end + half(index) + clear);
        low = std::min(low, path.offset - half(index) - clear);
        high = std::max(high, path.offset + half(index) + clear);
    }
    room.before = edge_low - low;
    room.after = high - edge_high;
    std::vector<std::vector<Item>> pieces(count);
    for (std::size_t index = 0; index < count; ++index) {
        const EscapePath& path = room.paths[index];
        std::vector<Point> points{Point{from[index], 0}};
        if (path.bend != 0) {
            points.push_back(Point{from[index], path.turn});
            points.push_back(Point{path.offset, path.bend});
        }
        points.push_back(Point{path.offset, path.end});
        for (std::size_t at = 0; at + 1 < points.size(); ++at)
            if (points[at].x != points[at + 1].x || points[at].y != points[at + 1].y) pieces[index].push_back(Item{ItemKind::track, 0, 0, 0, capsule(points[at], points[at + 1], (lanes[index].width + 1) / 2), 0, {}, 0});
        if (lanes[index].drilled()) pieces[index].push_back(Item{ItemKind::via, 0, 0, 0, disc(points.back(), lanes[index].via_pad / 2), lanes[index].via_drill, {}, 0});
    }
    for (std::size_t one = 0; one < count && room.unfit.empty(); ++one)
        for (std::size_t two = one + 1; two < count && room.unfit.empty(); ++two)
            for (const Item& first : pieces[one])
                for (const Item& second : pieces[two]) {
                    const bool holes = first.kind == ItemKind::via && second.kind == ItemKind::via &&
                                       !route::apart(disc(drill_center(first), first.drill / 2), disc(drill_center(second), second.drill / 2), row.hole_gap);
                    if (holes || !route::apart(first.shape, second.shape, apart(one, two)))
                        room.unfit = "the lanes at " + std::to_string(layout::to_mm(lanes[one].along)) + " and " + std::to_string(layout::to_mm(lanes[two].along)) + " mm along the row come too close";
                }
    return room;
}

namespace {

EscapePlan build_escape_plan(Nm pitch, Nm pad_width, Nm least_track, Nm hole_gap, const std::vector<EscapePin>& pins, const std::vector<Nm>& min_tracks) {
    if (pins.empty()) throw RouteError("route: an escape row needs pins");
    EscapePlan plan;
    plan.row.pitch = pitch;
    plan.row.pad_width = pad_width;
    plan.row.hole_gap = hole_gap;
    plan.row.span = pins.back().along - pins.front().along;
    for (const EscapePin& pin : pins) plan.row.clearance = std::max(plan.row.clearance, pin.clearance);
    plan.inward.assign(pins.size(), 0);
    plan.reach.assign(pins.size(), 0);
    plan.width.assign(pins.size(), 0);
    std::size_t last = pins.size();
    const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
    for (std::size_t index = 0; index < pins.size(); ++index) {
        const EscapePin& pin = pins[index];
        const Nm clear = std::max(plan.row.clearance, pin.clearance);
        const Nm pitch_fit = 2 * (pitch - pad_width / 2 - clear);
        Nm stub_w = std::max(least_track, std::min({pin.track, pad_width, pitch_fit}));
        if (index < min_tracks.size() && min_tracks[index] > 0) {
            const Nm max_clear = std::max(least_track, std::min(pitch_fit, pitch - clear));
            stub_w = std::max(stub_w, std::min(min_tracks[index], max_clear));
        }
        plan.width[index] = stub_w;
        plan.reach[index] = std::max(clear, mask_dam) + pin.via_pad / 2;
        if (pin.need != EscapeNeed::plane) continue;
        if (last != pins.size()) {
            const EscapePin& before = pins[last];
            const Nm spacing = std::max(before.via_pad / 2 + pin.via_pad / 2 + std::max(before.clearance, pin.clearance), before.via_drill / 2 + pin.via_drill / 2 + hole_gap);
            if (pin.along - before.along < spacing) continue;
        }
        plan.inward[index] = 1;
        last = index;
    }
    for (std::size_t index = 0; index < pins.size(); ++index) {
        const EscapePin& pin = pins[index];
        if (pin.need == EscapeNeed::none || plan.inward[index]) continue;
        const bool pair = pin.need == EscapeNeed::pair;
        plan.row.lanes.push_back({pin.along - pins.front().along, plan.width[index], pin.clearance, pair ? 0 : pin.via_pad, pair ? 0 : pin.via_drill});
        plan.laned.push_back(index);
    }
    plan.room = escape_room(plan.row);
    return plan;
}

}

EscapePlan escape_plan(Nm pitch, Nm pad_width, Nm least_track, Nm hole_gap, const std::vector<EscapePin>& pins) {
    return build_escape_plan(pitch, pad_width, least_track, hole_gap, pins, {});
}

namespace {

Point centre(const Item& item) {
    const Box bound = item.shape.bound();
    return {(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
}

std::string part_of(const std::string& owner) { return owner.substr(0, owner.find('.')); }

struct Row {
    bool along_x = false;
    Nm line = 0;
    std::vector<std::size_t> pads;
};

struct Frame {
    bool along_x = false;
    Nm line = 0, sign = 1, half = 0, origin = 0;
    Point at(Nm along, Nm depth) const {
        const Nm across = line + sign * (half + depth);
        return along_x ? Point{origin + along, across} : Point{across, origin + along};
    }
    Point inside(Nm along, Nm depth) const {
        const Nm across = line - sign * (half + depth);
        return along_x ? Point{origin + along, across} : Point{across, origin + along};
    }
};

}

Escape plan_escape(const Board& board, const std::string& rail_class) {
    Escape out;
    World world(board);
    std::map<int, std::size_t> pads_on;
    std::map<std::string, std::vector<std::size_t>> parts, every;
    for (std::size_t id = 0; id < board.fixed.size(); ++id) {
        const Item& item = board.fixed[id];
        if (item.kind != ItemKind::pad) continue;
        if (item.net != no_net) ++pads_on[item.net];
        every[part_of(item.owner)].push_back(id);
        const Box bound = item.shape.bound();
        if (item.first == item.last && bound.x1 - bound.x0 != bound.y1 - bound.y0) parts[part_of(item.owner)].push_back(id);
    }
    std::set<int> paired;
    for (const PairNets& pair : differential_pairs(world)) {
        paired.insert(pair.first);
        paired.insert(pair.second);
    }
    const auto planar = [&](int net) {
        return std::any_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& layer) { return layer.carries(net); });
    };
    const auto class_of = [&](int net) -> const NetClass& { return board.rules.classes.at(net == no_net ? 0 : board.nets.at(static_cast<std::size_t>(net)).net_class); };
    const auto named = [&](const Conflict& conflict, const std::map<std::size_t, std::string>& laid) -> std::string {
        if (conflict.edge) return "the board edge";
        const auto own = laid.find(conflict.item);
        if (own != laid.end()) return "the escape of " + own->second;
        const Item& other = world.item(conflict.item);
        const std::string net = other.net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(other.net)].name;
        if (other.kind == ItemKind::pad) return "pad " + other.owner + " (" + net + ")";
        return std::string(kind_name(other.kind)) + " of " + net + (other.owner.empty() ? std::string() : " (" + other.owner + ")");
    };
    std::map<std::size_t, std::string> laid_by;
    for (const auto& part : parts) {
        const std::string& name = part.first;
        const std::vector<std::size_t>& ids = part.second;
        if (every.at(name).size() < static_cast<std::size_t>(constants::dense_pins.value)) continue;
        std::map<std::tuple<bool, Nm, Nm, Nm>, Row> rows;
        for (const std::size_t id : ids) {
            const Box bound = board.fixed[id].shape.bound();
            const bool along_x = bound.y1 - bound.y0 > bound.x1 - bound.x0;
            const Point at = centre(board.fixed[id]);
            Row& row = rows[{along_x, along_x ? at.y : at.x, bound.x1 - bound.x0, bound.y1 - bound.y0}];
            row.along_x = along_x;
            row.line = along_x ? at.y : at.x;
            row.pads.push_back(id);
        }
        std::set<bool> ways;
        std::vector<Row*> long_rows;
        std::set<std::size_t> in_rows;
        for (auto& [key, row] : rows) {
            if (row.pads.size() < 2) continue;
            ways.insert(row.along_x);
            in_rows.insert(row.pads.begin(), row.pads.end());
            if (row.pads.size() >= static_cast<std::size_t>(constants::dense_pins.value)) long_rows.push_back(&row);
        }
        if (ways.size() != 1) continue;
        double middle_x = 0, middle_y = 0;
        for (const std::size_t id : every.at(name)) {
            middle_x += static_cast<double>(centre(board.fixed[id]).x);
            middle_y += static_cast<double>(centre(board.fixed[id]).y);
        }
        middle_x /= static_cast<double>(every.at(name).size());
        middle_y /= static_cast<double>(every.at(name).size());
        struct Planned {
            Row* row;
            Frame frame;
            Nm pitch = 0, width = 0, band = 0;
        };
        std::vector<Planned> crowded;
        for (Row* row : long_rows) {
            std::sort(row->pads.begin(), row->pads.end(), [&](std::size_t a, std::size_t b) {
                const Point one = centre(board.fixed[a]), two = centre(board.fixed[b]);
                return row->along_x ? one.x < two.x : one.y < two.y;
            });
            const auto along = [&](std::size_t id) { return row->along_x ? centre(board.fixed[id]).x : centre(board.fixed[id]).y; };
            Nm pitch = along(row->pads[1]) - along(row->pads[0]);
            for (std::size_t index = 1; index < row->pads.size(); ++index) pitch = std::min(pitch, along(row->pads[index]) - along(row->pads[index - 1]));
            Nm width = 0, length = 0;
            for (const std::size_t id : row->pads) {
                const Box bound = board.fixed[id].shape.bound();
                width = std::max(width, row->along_x ? bound.x1 - bound.x0 : bound.y1 - bound.y0);
                length = std::max(length, row->along_x ? bound.y1 - bound.y0 : bound.x1 - bound.x0);
            }
            Nm clearance = 0, pad = 0, drill = 0;
            for (const std::size_t id : row->pads) {
                const NetClass& entry = class_of(board.fixed[id].net);
                clearance = std::max(clearance, entry.clearance);
                pad = std::max(pad, board.rules.vias.at(entry.via).pad);
                drill = std::max(drill, board.rules.vias.at(entry.via).drill);
            }
            const EscapeInward inward = escape_inward(pad, drill, clearance, board.rules.hole_spacing);
            if (pitch >= inward.spacing) continue;
            const double middle = row->along_x ? middle_y : middle_x;
            if (static_cast<double>(row->line) == middle) {
                out.failures.push_back({name, board.fixed[row->pads.front()].owner, "its row runs through the middle of the part, so the escape cannot tell which side is outward"});
                continue;
            }
            Frame frame{row->along_x, row->line, static_cast<double>(row->line) > middle ? Nm{1} : Nm{-1}, length / 2, along(row->pads.front())};
            Nm band = -1;
            std::size_t behind = board.fixed.size();
            const Nm from_along = along(row->pads.front()) - width / 2, to_along = along(row->pads.back()) + width / 2;
            for (const std::size_t id : every.at(name)) {
                if (std::find(row->pads.begin(), row->pads.end(), id) != row->pads.end()) continue;
                const Box other = board.fixed[id].shape.bound();
                const Nm low = row->along_x ? other.x0 : other.y0, high = row->along_x ? other.x1 : other.y1;
                if (high < from_along || low > to_along) continue;
                const Nm near = frame.sign > 0 ? (frame.along_x ? other.y1 : other.x1) : (frame.along_x ? other.y0 : other.x0);
                const Nm gap = frame.sign * (frame.line - near) - frame.half;
                if (gap > 0 && (band < 0 || gap < band)) {
                    band = gap;
                    behind = id;
                }
            }
            if (behind != board.fixed.size() && in_rows.count(behind) == 0) continue;
            const Nm track = class_of(no_net).track;
            const std::size_t every_nth = static_cast<std::size_t>((inward.spacing + pitch - 1) / pitch);
            const Nm passing = static_cast<Nm>(every_nth) * pitch - pad;
            const Nm depth = leg(inward.spacing, pitch);
            const bool beneath = passing >= track + 2 * clearance && (band < 0 || band >= 2 * (inward.reach + static_cast<Nm>(every_nth - 1) * depth) + inward.spacing);
            if (beneath) continue;
            crowded.push_back({row, frame, pitch, width, band});
        }
        if (crowded.empty()) continue;
        if (board.references.empty()) throw RouteError("route: the escape of " + name + " needs the board's ground nets stated, to judge the return stitching of its crowded rows");
        for (Planned& planned : crowded) {
            Row& row = *planned.row;
            EscapedRow made;
            made.part = name;
            made.codes.assign(row.pads.size(), '.');
            const auto along = [&](std::size_t index) { return (row.along_x ? centre(board.fixed[row.pads[index]]).x : centre(board.fixed[row.pads[index]]).y) - planned.frame.origin; };
            std::vector<EscapePin> pins;
            std::vector<Nm> min_tracks;
            bool sensed = false;
            for (std::size_t index = 0; index < row.pads.size(); ++index) {
                const Item& pad = board.fixed[row.pads[index]];
                const NetClass& entry = class_of(pad.net);
                const ViaKind& kind = board.rules.vias.at(entry.via);
                const Nm net_min = pad.net != no_net ? board.nets[static_cast<std::size_t>(pad.net)].min_track : Nm{0};
                EscapePin pin{along(index), EscapeNeed::none, std::max(entry.track, net_min), entry.clearance, kind.pad, kind.drill};
                if (pad.net != no_net && board.taps.count(pad.owner) != 0) {
                    out.failures.push_back({name, pad.owner, "a pin whose current is sensed at it, which the escape does not lay"});
                    sensed = true;
                } else if (pad.net != no_net && planar(pad.net)) {
                    const auto stated = board.pin_current.find(pad.owner);
                    if (stated != board.pin_current.end() && vias_for(std::abs(stated->second), kind.drill) > 1)
                        out.failures.push_back({name, pad.owner, "a plane pin whose current needs more than one via, which one escape slot does not give"});
                    pin.need = EscapeNeed::plane;
                } else if (pad.net != no_net && paired.count(pad.net) != 0) {
                    pin.need = EscapeNeed::pair;
                    if (entry.pair_width > 0) pin.track = entry.pair_width;
                } else if (pad.net != no_net && pads_on[pad.net] >= 2) {
                    pin.need = EscapeNeed::signal;
                }
                pins.push_back(pin);
                min_tracks.push_back(pin.need == EscapeNeed::pair ? Nm{0} : net_min);
            }
            if (sensed) continue;
            EscapePlan plan = build_escape_plan(planned.pitch, planned.width, board.rules.least_track, board.rules.hole_spacing, pins, min_tracks);
            if (!plan.room.unfit.empty()) {
                EscapePlan fallback = escape_plan(planned.pitch, planned.width, board.rules.least_track, board.rules.hole_spacing, pins);
                if (fallback.room.unfit.empty()) plan = std::move(fallback);
            }
            made.room = plan.room;
            if (!made.room.unfit.empty()) {
                out.failures.push_back({name, board.fixed[row.pads.front()].owner, made.room.unfit});
                out.rows.push_back(std::move(made));
                continue;
            }
            const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
            const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
            const auto lay = [&](const std::string& pin, const std::vector<Item>& items) {
                std::string blocker;
                for (const Item& item : items) {
                    if (!within(item.shape, board.outline, board.rules.edge_clearance)) blocker = "the board edge";
                    else if (const std::optional<Conflict> met = world.conflict(item)) blocker = named(*met, laid_by);
                    else if (item.kind == ItemKind::via && !world.has_pad_mask_dam(item, mask_dam, vip_inset)) blocker = "a same-net pad mask dam";
                    else if (item.kind == ItemKind::via && !world.pierces_safely(item)) blocker = "a pour the via would split";
                    if (!blocker.empty()) break;
                }
                if (!blocker.empty()) {
                    out.failures.push_back({name, pin, blocker});
                    return false;
                }
                for (const Item& item : items) {
                    laid_by[world.add(item)] = pin;
                    out.copper.push_back(item);
                }
                return true;
            };
            for (std::size_t index = 0; index < row.pads.size(); ++index) {
                if (!plan.inward[index]) continue;
                const Item& pad = board.fixed[row.pads[index]];
                const Point at = planned.frame.inside(along(index), plan.reach[index]);
                Item drilled = via(board, pad.net, at);
                drilled.owner = planned_escape;
                bool lands = false;
                for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
                    const Layer& on = board.rules.layers[layer];
                    if (on.kind == LayerKind::plane && on.carries(pad.net) && on.holds(pad.net, at, drilled.shape.radius + pins[index].clearance)) lands = true;
                }
                if (!lands) {
                    out.failures.push_back({name, pad.owner, "its plane is not under the inward slot its row gives it"});
                    made.codes[index] = '!';
                    continue;
                }
                const Item link{ItemKind::track, pad.net, pad.first, pad.first, capsule(centre(pad), at, (std::max(plan.width[index], board.rules.least_track) + 1) / 2), 0, planned_escape, 0};
                made.codes[index] = lay(pad.owner, {link, drilled}) ? 'I' : '!';
            }
            const std::vector<std::size_t>& chosen = plan.laned;
            const EscapeRow& shape = plan.row;
            for (std::size_t lane = 0; lane < chosen.size(); ++lane) {
                const std::size_t index = chosen[lane];
                const Item& pad = board.fixed[row.pads[index]];
                const EscapePath& path = made.room.paths[lane];
                const Nm start = along(index);
                std::vector<Point> points{centre(pad)};
                if (path.bend != 0) {
                    points.push_back(planned.frame.at(start, path.turn));
                    points.push_back(planned.frame.at(path.offset, path.bend));
                }
                points.push_back(planned.frame.at(path.offset, path.end));
                const Nm base_w = std::max(board.rules.least_track, std::min({pins[index].track, planned.width, 2 * (planned.pitch - planned.width / 2 - pins[index].clearance)}));
                const Nm wanted_w = std::max(shape.lanes[lane].width, board.rules.least_track);
                const auto make_lane_items = [&](Nm w) {
                    std::vector<Item> built;
                    for (std::size_t at = 0; at + 1 < points.size(); ++at)
                        if (points[at].x != points[at + 1].x || points[at].y != points[at + 1].y)
                            built.push_back(Item{ItemKind::track, pad.net, pad.first, pad.first, capsule(points[at], points[at + 1], (w + 1) / 2), 0, planned_escape, 0});
                    if (shape.lanes[lane].drilled()) {
                        Item drilled = via(board, pad.net, points.back());
                        drilled.owner = planned_escape;
                        built.push_back(drilled);
                    }
                    return built;
                };
                const std::size_t fail_before = out.failures.size();
                bool laid_lane = lay(pad.owner, make_lane_items(wanted_w));
                if (!laid_lane && wanted_w > base_w) {
                    const Nm step = static_cast<Nm>(constants::stub_step.value);
                    for (Nm w = wanted_w - step; w >= base_w; w -= step) {
                        out.failures.resize(fail_before);
                        if (lay(pad.owner, make_lane_items(std::max(w, base_w)))) {
                            laid_lane = true;
                            break;
                        }
                        if (w == base_w) break;
                    }
                }
                if (!laid_lane) {
                    made.codes[index] = '!';
                    continue;
                }
                made.codes[index] = paired.count(pad.net) != 0 ? 'c' : planar(pad.net) ? 'O' : 'o';
            }
            out.rows.push_back(std::move(made));
        }
        std::vector<std::pair<Point, int>> grounds;
        for (std::size_t id = 0; id < world.size(); ++id)
            if (world.present(id) && world.item(id).kind == ItemKind::via && board.references.count(world.item(id).net) != 0) grounds.emplace_back(world.item(id).shape.core[0], world.item(id).net);
        const auto offset = [&](const Planned& planned, std::size_t index) {
            const Point at = centre(board.fixed[planned.row->pads[index]]);
            return (planned.row->along_x ? at.x : at.y) - planned.frame.origin;
        };
        const auto grounded = [&](std::size_t id) { return board.references.count(board.fixed[id].net) != 0; };
        const Nm steps = static_cast<Nm>(constants::stitch_steps.value), reach = static_cast<Nm>(constants::stitch_reach.value);
        for (std::size_t at = 0; at < crowded.size(); ++at) {
            const Planned& planned = crowded[at];
            const Planned* facing = nullptr;
            for (const Planned& other : crowded)
                if (&other != &planned && other.frame.along_x == planned.frame.along_x && (!facing || std::abs(other.frame.line - planned.frame.line) < std::abs(facing->frame.line - planned.frame.line))) facing = &other;
            const std::vector<std::size_t>& pads = planned.row->pads;
            for (std::size_t index = 0; index < pads.size(); ++index) {
                const Item& pad = board.fixed[pads[index]];
                if (pad.net == no_net || planar(pad.net) || pads_on[pad.net] < 2 || class_of(pad.net).name == rail_class) continue;
                bool near = false;
                for (std::size_t other = 0; other < pads.size(); ++other)
                    if (other != index && grounded(pads[other]) && static_cast<Nm>(other > index ? other - index : index - other) <= steps) near = true;
                for (Nm shift = -steps; facing && shift <= steps && !near; ++shift) {
                    const Nm slot = static_cast<Nm>(index) + shift;
                    const Nm anchor = slot >= 0 && slot < static_cast<Nm>(pads.size()) ? offset(planned, static_cast<std::size_t>(slot)) : offset(planned, index);
                    const Nm absolute = anchor + planned.frame.origin;
                    std::size_t closest = facing->row->pads.size();
                    Nm best = 0;
                    for (std::size_t other = 0; other < facing->row->pads.size(); ++other) {
                        const Nm gap = std::abs(offset(*facing, other) + facing->frame.origin - absolute);
                        if (closest == facing->row->pads.size() || gap < best) {
                            closest = other;
                            best = gap;
                        }
                    }
                    if (closest != facing->row->pads.size() && grounded(facing->row->pads[closest]) && std::max<Nm>(1, std::abs(shift)) <= steps) near = true;
                }
                if (near) continue;
                out.stitch_contacts.push_back(pad.owner);
                const Point contact = centre(pad);
                const auto covered = [&] {
                    return std::any_of(grounds.begin(), grounds.end(), [&](const std::pair<Point, int>& ground) { return length_of(ground.first, contact) <= static_cast<double>(reach); });
                };
                if (covered()) continue;
                int ground_net = no_net;
                Nm nearest = 0;
                for (const std::size_t id : every.at(name))
                    if (grounded(id) && (ground_net == no_net || static_cast<Nm>(length_of(centre(board.fixed[id]), contact)) < nearest)) {
                        ground_net = board.fixed[id].net;
                        nearest = static_cast<Nm>(length_of(centre(board.fixed[id]), contact));
                    }
                if (ground_net == no_net) ground_net = *board.references.begin();
                const NetClass& entry = class_of(ground_net);
                const ViaKind& kind = board.rules.vias.at(entry.via);
                const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
                const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
                std::vector<std::pair<double, Point>> slots;
                for (const Planned* row : {&planned, facing}) {
                    if (!row) continue;
                    Nm row_clearance = 0;
                    for (const std::size_t id : row->row->pads) row_clearance = std::max(row_clearance, class_of(board.fixed[id].net).clearance);
                    for (std::size_t slot = 0; slot < row->row->pads.size(); ++slot) {
                        const Point site = row->frame.inside(offset(*row, slot), std::max({row_clearance, entry.clearance, mask_dam}) + kind.pad / 2);
                        const double distance = length_of(site, contact);
                        if (distance <= static_cast<double>(reach)) slots.emplace_back(distance, site);
                    }
                }
                std::stable_sort(slots.begin(), slots.end(), [](const auto& one, const auto& two) { return one.first < two.first; });
                bool placed = false;
                for (const auto& [distance, site] : slots) {
                    Item drilled = via(board, ground_net, site);
                    drilled.owner = planned_escape;
                    bool lands = false;
                    for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
                        const Layer& on = board.rules.layers[layer];
                        if (on.kind == LayerKind::plane && on.carries(ground_net) && on.holds(ground_net, site, drilled.shape.radius + entry.clearance)) lands = true;
                    }
                    if (!lands || !within(drilled.shape, board.outline, board.rules.edge_clearance) || world.conflict(drilled) ||
                        !world.has_pad_mask_dam(drilled, mask_dam, vip_inset) || !world.pierces_safely(drilled))
                        continue;
                    laid_by[world.add(drilled)] = pad.owner;
                    out.copper.push_back(drilled);
                    grounds.emplace_back(site, ground_net);
                    out.stitched.push_back(pad.owner);
                    placed = true;
                    break;
                }
                if (!placed) out.failures.push_back({name, pad.owner, "no free inward slot for a ground stitch via within " + std::to_string(layout::to_mm(reach)) + " mm, and no ground pin within " + std::to_string(steps) + " pins"});
            }
        }
    }
    return out;
}

std::string Escape::report() const {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    out << "ESCAPES: " << rows.size() << " crowded pin rows given one way out for every pin before any other copper: o a lane and via outward, O a plane pin's lane and via outward, c a pair's lane, I a plane pin's via inward, . no connection to make, ! no room\n";
    for (const EscapedRow& row : rows) {
        out << "  " << row.part << " " << row.codes << ": " << row.room.levels << " via levels " << layout::to_mm(row.room.step) << " mm apart, " << layout::to_mm(row.room.front) << " mm in front of the pads, "
            << layout::to_mm(row.room.before) << " and " << layout::to_mm(row.room.after) << " mm beyond the row's ends" << (row.room.unfit.empty() ? std::string() : ", UNFIT: " + row.room.unfit) << "\n";
    }
    out << "  return stitching: " << stitch_contacts.size() << " signal contacts have no ground pin within " << static_cast<int>(constants::stitch_steps.value) << " pins, each needs a ground via within " << layout::to_mm(static_cast<Nm>(constants::stitch_reach.value)) << " mm; " << stitched.size() << " stitch vias added for them\n";
    if (!stitch_contacts.empty()) {
        out << "   ";
        for (const std::string& contact : stitch_contacts) out << " " << contact;
        out << "\n";
    }
    for (const EscapeFailure& failure : failures) out << "  NO ESCAPE: " << failure.pin << " of " << failure.part << ": " << failure.blocker << "\n";
    return out.str();
}

namespace {

std::vector<std::size_t> collect_bga_pads(const Board& board, const std::string& part_ref) {
    std::vector<std::size_t> ids;
    const double max_aspect = constants::bga_aspect_tolerance.value;
    for (std::size_t id = 0; id < board.fixed.size(); ++id) {
        const Item& item = board.fixed[id];
        if (item.kind != ItemKind::pad || item.first != item.last) continue;
        if (part_of(item.owner) != part_ref) continue;
        const Box bound = item.shape.bound();
        const Nm w = bound.x1 - bound.x0, h = bound.y1 - bound.y0;
        const Nm lo = std::min(w, h), hi = std::max(w, h);
        if (lo <= 0 || static_cast<double>(hi) > static_cast<double>(lo) * max_aspect) continue;
        ids.push_back(id);
    }
    return ids;
}

std::vector<Nm> cluster_grid_axis(std::vector<Nm> coords, Nm tol) {
    if (coords.empty()) return {};
    std::sort(coords.begin(), coords.end());
    std::vector<Nm> centers;
    double sum = static_cast<double>(coords.front());
    std::size_t count = 1;
    Nm anchor = coords.front();
    for (std::size_t i = 1; i < coords.size(); ++i) {
        if (coords[i] - anchor <= tol) {
            sum += static_cast<double>(coords[i]);
            ++count;
        } else {
            centers.push_back(static_cast<Nm>(std::llround(sum / static_cast<double>(count))));
            sum = static_cast<double>(coords[i]);
            count = 1;
            anchor = coords[i];
        }
    }
    centers.push_back(static_cast<Nm>(std::llround(sum / static_cast<double>(count))));
    return centers;
}

Nm min_axis_pitch(const std::vector<Nm>& axis) {
    Nm pitch = 0;
    for (std::size_t i = 1; i < axis.size(); ++i) {
        const Nm step = axis[i] - axis[i - 1];
        if (step > 0 && (pitch == 0 || step < pitch)) pitch = step;
    }
    return pitch;
}

std::vector<std::size_t> collect_inner_signal_layers(const Board& board, std::size_t outer_layer) {
    std::vector<std::size_t> inner;
    for (std::size_t layer = 1; layer + 1 < board.rules.layers.size(); ++layer) {
        if (layer != outer_layer && board.rules.layers[layer].kind == LayerKind::signal)
            inner.push_back(layer);
    }
    return inner;
}

void populate_bga_vippo_metrics(const Board& board, const std::vector<std::size_t>& pad_ids, BgaEscapePlan& plan) {
    Nm min_track = board.rules.least_track;
    Nm min_clear = 0;
    bool have_via = false;
    for (const std::size_t id : pad_ids) {
        const Item& pad = board.fixed[id];
        const Box bound = pad.shape.bound();
        plan.pad_diameter = std::max(plan.pad_diameter, std::max(bound.x1 - bound.x0, bound.y1 - bound.y0));
        if (board.rules.classes.empty()) continue;
        const std::size_t cls_idx = pad.net == no_net ? 0 : board.nets.at(static_cast<std::size_t>(pad.net)).net_class;
        const NetClass& cls = board.rules.classes.at(cls_idx);
        if (cls.track > 0 && (min_track == 0 || cls.track < min_track)) min_track = cls.track;
        if (cls.clearance > 0 && (min_clear == 0 || cls.clearance < min_clear)) min_clear = cls.clearance;
        if (cls.via < board.rules.vias.size()) {
            const ViaKind& vk = board.rules.vias[cls.via];
            if (!have_via || vk.pad < plan.vippo_pad) {
                plan.vippo_pad = vk.pad;
                plan.vippo_drill = vk.drill;
                have_via = true;
            }
        }
    }
    if (!have_via && !board.rules.vias.empty()) {
        plan.vippo_pad = board.rules.vias.front().pad;
        plan.vippo_drill = board.rules.vias.front().drill;
    }
    const Nm min_pitch = std::min(plan.pitch_x, plan.pitch_y);
    plan.channel_width = std::max<Nm>(0, min_pitch - plan.vippo_pad);
    const Nm trace_w = std::max(board.rules.least_track, min_track);
    const Nm pitch_unit = trace_w + min_clear;
    if (pitch_unit > 0 && plan.channel_width >= min_clear)
        plan.tracks_per_channel = static_cast<std::size_t>((plan.channel_width - min_clear) / pitch_unit);
    if (plan.vippo_drill > plan.pad_diameter && plan.pad_diameter > 0)
        plan.diagnostics.push_back("VIPPO drill exceeds BGA pad diameter");
}

void classify_bga_pads(const Board& board, const std::vector<std::size_t>& pad_ids,
                       const std::vector<std::size_t>& inner_layers, Nm x0, Nm y0, BgaEscapePlan& plan) {
    std::map<int, std::size_t> pads_on;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad && item.net != no_net) ++pads_on[item.net];
    const auto is_planar = [&](int net) {
        return std::any_of(board.rules.layers.begin(), board.rules.layers.end(),
                           [&](const Layer& layer) { return layer.carries(net); });
    };
    const std::size_t outer_rings = static_cast<std::size_t>(constants::bga_outer_escape_rings.value);
    plan.pads.reserve(pad_ids.size());
    for (const std::size_t id : pad_ids) {
        const Item& pad = board.fixed[id];
        const Point at = centre(pad);
        const std::size_t col = static_cast<std::size_t>(std::max<long long>(
            0, std::llround(static_cast<double>(at.x - x0) / static_cast<double>(plan.pitch_x))));
        const std::size_t row = static_cast<std::size_t>(std::max<long long>(
            0, std::llround(static_cast<double>(at.y - y0) / static_cast<double>(plan.pitch_y))));
        const std::size_t ring = std::min({row, plan.rows - 1 - row, col, plan.cols - 1 - col});
        const std::size_t dot = pad.owner.find('.');
        const std::string pin = dot == std::string::npos ? pad.owner : pad.owner.substr(dot + 1);
        BgaPadPlan entry{id, pin, pad.net, row, col, ring, BgaEscapeMode::unused, plan.outer_layer, at};
        if (pad.net != no_net && is_planar(pad.net)) {
            entry.mode = BgaEscapeMode::vippo_plane;
        } else if (pad.net != no_net && pads_on[pad.net] >= 2) {
            if (ring < outer_rings) {
                entry.mode = BgaEscapeMode::outer_fanout;
            } else {
                entry.mode = BgaEscapeMode::vippo_signal;
                if (!inner_layers.empty())
                    entry.target_layer = inner_layers[(ring - outer_rings) % inner_layers.size()];
            }
        }
        plan.pads.push_back(std::move(entry));
    }
}

void init_bga_ring_summaries(const std::vector<std::size_t>& inner_layers, std::size_t layer_cap,
                             BgaEscapePlan& plan) {
    const std::size_t outer_rings = static_cast<std::size_t>(constants::bga_outer_escape_rings.value);
    plan.rings.resize(plan.ring_count);
    for (std::size_t r = 0; r < plan.ring_count; ++r) {
        plan.rings[r].ring = r;
        if (r < outer_rings) {
            plan.rings[r].assigned_layer = plan.outer_layer;
            const std::size_t rr = plan.rows > 2 * r ? plan.rows - 2 * r : 1;
            const std::size_t rc = plan.cols > 2 * r ? plan.cols - 2 * r : 1;
            const std::size_t ring_perim = (rr == 1 && rc == 1) ? 1 : (rr == 1 ? rc : (rc == 1 ? rr : 2 * (rr - 1) + 2 * (rc - 1)));
            plan.rings[r].channel_capacity = r == 0 ? ring_perim : layer_cap;
        } else {
            plan.rings[r].assigned_layer = inner_layers.empty() ? plan.outer_layer : inner_layers[(r - outer_rings) % inner_layers.size()];
            plan.rings[r].channel_capacity = layer_cap;
        }
    }
}

void summarize_bga_rings(const Board& board, const std::vector<std::size_t>& inner_layers, BgaEscapePlan& plan) {
    const std::size_t outer_rings = static_cast<std::size_t>(constants::bga_outer_escape_rings.value);
    const std::size_t outer_perimeter = 2 * (plan.rows - 1) + 2 * (plan.cols - 1);
    const std::size_t layer_cap = outer_perimeter * plan.tracks_per_channel;
    init_bga_ring_summaries(inner_layers, layer_cap, plan);
    std::map<std::size_t, std::size_t> inner_layer_demand;
    bool has_inner_signals = false;
    for (const BgaPadPlan& pad : plan.pads) {
        BgaRingSummary& summary = plan.rings[pad.ring];
        ++summary.total_pads;
        if (pad.mode == BgaEscapeMode::vippo_plane) {
            ++summary.plane_pads;
        } else if (pad.mode == BgaEscapeMode::outer_fanout || pad.mode == BgaEscapeMode::vippo_signal) {
            ++summary.signal_pads;
            if (pad.mode == BgaEscapeMode::vippo_signal) {
                has_inner_signals = true;
                inner_layer_demand[pad.target_layer] += 1;
            }
        }
    }
    plan.feasible = plan.diagnostics.empty();
    if (has_inner_signals && !board.rules.pad_vias) {
        plan.diagnostics.push_back("inner BGA rings require VIPPO but pad_vias is disabled");
        plan.feasible = false;
    }
    if (has_inner_signals && inner_layers.empty()) {
        plan.diagnostics.push_back("inner BGA rings require inner signal layers but none exist");
        plan.feasible = false;
    }
    if (has_inner_signals && plan.tracks_per_channel == 0) {
        plan.diagnostics.push_back("VIPPO channel width cannot accommodate a single signal trace with clearance");
        plan.feasible = false;
    }
    for (BgaRingSummary& summary : plan.rings) {
        if (summary.ring >= outer_rings && summary.signal_pads > 0) {
            const std::size_t demand = inner_layer_demand[summary.assigned_layer];
            if (inner_layers.empty() || !board.rules.pad_vias || demand > layer_cap) {
                summary.feasible = false;
                plan.feasible = false;
            }
        } else if (summary.ring > 0 && summary.ring < outer_rings && summary.signal_pads > summary.channel_capacity) {
            summary.feasible = false;
            plan.feasible = false;
        }
    }
    for (const auto& [layer, demand] : inner_layer_demand) {
        if (demand > layer_cap) {
            const std::string lname = layer < board.rules.layers.size() ? board.rules.layers[layer].name : std::to_string(layer);
            plan.diagnostics.push_back("layer " + lname + " inner BGA escape demand (" + std::to_string(demand) +
                                       ") exceeds channel capacity (" + std::to_string(layer_cap) + ")");
        }
    }
}

}

BgaEscapePlan plan_bga_escape(const Board& board, const std::string& part_ref) {
    BgaEscapePlan plan;
    plan.part = part_ref;
    const std::vector<std::size_t> pad_ids = collect_bga_pads(board, part_ref);
    if (pad_ids.empty()) {
        plan.diagnostics.push_back("no BGA-shaped SMD pads found for part " + part_ref);
        return plan;
    }
    plan.outer_layer = board.fixed[pad_ids.front()].first;
    std::vector<Nm> xs, ys;
    xs.reserve(pad_ids.size());
    ys.reserve(pad_ids.size());
    for (const std::size_t id : pad_ids) {
        const Point at = centre(board.fixed[id]);
        xs.push_back(at.x);
        ys.push_back(at.y);
    }
    const Nm tol = static_cast<Nm>(constants::bga_axis_snap_tol.value);
    const std::vector<Nm> axis_x = cluster_grid_axis(std::move(xs), tol);
    const std::vector<Nm> axis_y = cluster_grid_axis(std::move(ys), tol);
    const std::size_t min_axis = static_cast<std::size_t>(constants::bga_min_grid_axis.value);
    if (axis_x.size() < min_axis || axis_y.size() < min_axis) {
        plan.diagnostics.push_back("pad grid too small for 2D BGA classification");
        return plan;
    }
    plan.pitch_x = min_axis_pitch(axis_x);
    plan.pitch_y = min_axis_pitch(axis_y);
    const Nm min_p = static_cast<Nm>(constants::bga_min_pitch.value);
    const Nm max_p = static_cast<Nm>(constants::bga_max_pitch.value);
    if (plan.pitch_x < min_p || plan.pitch_x > max_p || plan.pitch_y < min_p || plan.pitch_y > max_p) {
        plan.diagnostics.push_back("pad pitch outside supported BGA range");
        return plan;
    }
    plan.is_bga = true;
    plan.cols = static_cast<std::size_t>(std::llround(static_cast<double>(axis_x.back() - axis_x.front()) / static_cast<double>(plan.pitch_x))) + 1;
    plan.rows = static_cast<std::size_t>(std::llround(static_cast<double>(axis_y.back() - axis_y.front()) / static_cast<double>(plan.pitch_y))) + 1;
    plan.ring_count = (std::min(plan.rows, plan.cols) + 1) / 2;
    const std::vector<std::size_t> inner_layers = collect_inner_signal_layers(board, plan.outer_layer);
    plan.inner_signal_layers = inner_layers.size();
    populate_bga_vippo_metrics(board, pad_ids, plan);
    classify_bga_pads(board, pad_ids, inner_layers, axis_x.front(), axis_y.front(), plan);
    summarize_bga_rings(board, inner_layers, plan);
    return plan;
}

std::string BgaEscapePlan::report() const {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    out << "BGA ESCAPE " << part << ": " << (is_bga ? "2D BGA" : "not BGA")
        << " (" << rows << "x" << cols << ", pitch " << layout::to_mm(pitch_x) << "x" << layout::to_mm(pitch_y)
        << " mm, " << pads.size() << " pads, " << ring_count << " rings)\n";
    out << "  VIPPO: pad " << layout::to_mm(vippo_pad) << " mm / drill " << layout::to_mm(vippo_drill)
        << " mm, channel " << layout::to_mm(channel_width) << " mm (" << tracks_per_channel
        << " tracks/ch), " << inner_signal_layers << " inner signal layers, "
        << (feasible ? "FEASIBLE" : "INFEASIBLE") << "\n";
    for (const BgaRingSummary& ring : rings) {
        out << "  ring " << ring.ring << ": total=" << ring.total_pads << " sig=" << ring.signal_pads
            << " plane=" << ring.plane_pads << " layer=" << ring.assigned_layer
            << " cap=" << ring.channel_capacity << (ring.feasible ? "" : " INFEASIBLE") << "\n";
    }
    for (const std::string& diag : diagnostics) out << "  DIAG: " << diag << "\n";
    return out.str();
}

}
