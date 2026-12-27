#include "schematic_place_internal.hpp"

#include "schgen/occupancy.hpp"
#include "schgen/pack.hpp"
#include "schgen/place_search.hpp"
#include "schgen/turn.hpp"

#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace schgen {

SchematicSpacing SchematicSpacing::expanded(QuantizationCounts* counts) const {
    QuantizationCounts owned_counts;
    if (!counts) counts = &owned_counts;
    auto up = [counts](double v) { return schematic_place::gceil(v * 1.25, counts); };
    return {up(port_run), label_tap_gap, hang_stub, up(stagger_extra), up(cap_pitch),
            up(cluster_dx), up(cluster_dy), up(flags_dy), up(flag_pitch), compact, refine};
}

void SchematicPlacement::plan(const std::string& net, const std::vector<RoutePoint>& points) {
    std::vector<RoutePoint> rounded;
    rounded.reserve(points.size());
    for (const auto& p : points) rounded.emplace_back(py_round(p.first, 3), py_round(p.second, 3));
    for (auto& [name, paths] : plans) {
        if (name == net) { paths.push_back(std::move(rounded)); return; }
    }
    plans.push_back({net, {std::move(rounded)}});
}

namespace schematic_place {
namespace {
constexpr NamedConstant passive_pin_corridor_margin_mm{
    "passive_pin_corridor_margin_mm", 0.254, "mm", "policy",
    "wire corridor margin kept clear of already-placed multi-pin side pins when placing refined horizontal passive text"};
[[maybe_unused]] constexpr std::array schematic_place_core_registry{
    passive_pin_corridor_margin_mm};
bool signal(const CircuitNetIr& n) { return n.net_class == "signal" || n.net_class == "port"; }
std::string py_quote(const std::string& s) {
    const char quote = s.find('\'') != std::string::npos && s.find('"') == std::string::npos ? '"' : '\'';
    std::string out(1, quote);
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char ch : s) {
        if (ch == quote || ch == '\\') out += '\\';
        if (ch == '\n') out += "\\n";
        else if (ch == '\r') out += "\\r";
        else if (ch == '\t') out += "\\t";
        else if (ch < 32 || ch == 127) {
            out += "\\x"; out += hex[ch >> 4]; out += hex[ch & 15];
        } else out += static_cast<char>(ch);
    }
    return out + quote;
}
std::string component_name(const std::set<std::string>& component) {
    std::string out = "[";
    for (const auto& name : component) out += (out.size() == 1 ? "" : ", ") + py_quote(name);
    return out + "]";
}
std::string numbered(const std::string& prefix, std::size_t count) {
    std::ostringstream out;
    out << prefix << std::setfill('0') << std::setw(2) << count;
    return out.str();
}
VisualBox visual(const Box4& b, const std::string& kind, const std::string& owner) {
    return {b.x0, b.y0, b.x1, b.y1, kind, owner};
}
const Sexpr* child(const Sexpr& value, const std::string& tag) {
    const auto* list = std::get_if<SexprList>(&value.v);
    if (!list) return nullptr;
    for (const auto& entry : *list) {
        const auto* node = std::get_if<SexprList>(&entry.v);
        if (node && !node->empty()) {
            const auto* sym = std::get_if<Sexpr::Sym>(&node->front().v);
            if (sym && sym->name == tag) return &entry;
        }
    }
    return nullptr;
}
double coordinate(const Sexpr& value) {
    if (const auto* number = std::get_if<double>(&value.v)) return *number;
    const auto* str = std::get_if<std::string>(&value.v);
    const auto* sym = std::get_if<Sexpr::Sym>(&value.v);
    if (!str && !sym) throw SchematicPlaceError("symbol Value property: expected coordinate");
    const std::string& text = str ? *str : sym->name;
    try {
        std::size_t used;
        const double out = std::stod(text, &used);
        if (used == text.size() && std::isfinite(out)) return out;
    } catch (const std::exception&) {}
    throw SchematicPlaceError("symbol Value property: invalid coordinate " + py_quote(text));
}
int priority(const std::string& kind) {
    if (kind == "trunk") return 0;
    if (kind == "pin") return 1;
    if (kind == "rail") return 2;
    if (kind == "gnd") return 3;
    throw SchematicPlaceError("invalid floating-chain endpoint kind: " + kind);
}
template <typename T, typename Predicate> void remove_if(std::vector<T>& values, Predicate predicate) {
    values.erase(std::remove_if(values.begin(), values.end(), predicate), values.end());
}
std::string pin_net_name(const std::string& net, std::size_t index) {
    return net + std::string(PIN_NET_MARK) + std::to_string(index + 1);
}
}  // namespace

std::pair<double, double> text_wh(const std::string& text) {
    return schgen::text_wh(text, TEXT_SIZE, CHAR_W, LINE_H);
}
Box4 centered_box(const std::string& text, double x, double y, bool vertical) {
    return schgen::centered_box(text, x, y, TEXT_SIZE, CHAR_W, LINE_H, vertical);
}
Box4 glabel_box(const std::string& text, double x, double y, int rotation) {
    return schgen::glabel_box(text, x, y, rotation, TEXT_SIZE, CHAR_W, LINE_H,
                              GLABEL_PAD_LEN, GLABEL_H, GLABEL_INSET);
}
Box4 llabel_box(const std::string& text, double x, double y, int rotation) {
    return schgen::llabel_box(text, x, y, rotation, TEXT_SIZE, CHAR_W, LINE_H, 0.7, 0.127);
}
VisualBox body_box_page(const SymbolDef& symbol, double ax, double ay, int rotation,
                        const std::string& kind, const std::string& owner, int unit) {
    const auto b = symbol_body_box_page(symbol, ax, ay, rotation, unit);
    return {b[0], b[1], b[2], b[3], kind, owner};
}
Point value_anchor(const SymbolDef& symbol, double ax, double ay, int rotation) {
    for (const auto& node : std::get<SexprList>(symbol.raw.v)) {
        const auto* property = std::get_if<SexprList>(&node.v);
        if (!property || property->size() <= 2) continue;
        const auto* tag = std::get_if<Sexpr::Sym>(&property->front().v);
        if (!tag || tag->name != "property") continue;
        const auto* name = std::get_if<std::string>(&(*property)[1].v);
        const auto* bare = std::get_if<Sexpr::Sym>(&(*property)[1].v);
        if ((!name || *name != "Value") && (!bare || bare->name != "Value")) continue;
        const auto* at = child(node, "at");
        if (!at) return sch_xform(0.0, 0.0, ax, ay, rotation);
        const auto& coords = std::get<SexprList>(at->v);
        if (coords.size() < 3) throw SchematicPlaceError(symbol.lib_id + ": malformed Value position");
        return sch_xform(coordinate(coords[1]), coordinate(coords[2]), ax, ay, rotation);
    }
    return {ax, ay - 3.556};
}
std::vector<VisualBox> pin_text_boxes(const SymbolDef& symbol, const SchematicPlacedPart& part) {
    std::vector<PinTextIn> pins;
    for (const auto& p : symbol_unit_pins(symbol, part.unit))
        pins.push_back({p.x, p.y, p.rotation, p.length, p.hidden, p.number, p.name});
    std::vector<VisualBox> boxes;
    for (const auto& b : schgen::pin_text_boxes(pins, part.x, part.y, part.rotation,
            symbol.pin_numbers_hidden, symbol.pin_names_hidden, CHAR_W, LINE_H, TEXT_SIZE))
        boxes.push_back(visual(b.box, b.kind, part.ref));
    return boxes;
}
const SymbolPin& pin(const SymbolDef& symbol, const std::string& number, int unit) {
    for (const auto& p : symbol_unit_pins(symbol, unit)) if (p.number == number) return p;
    throw SchematicPlaceError("pin " + number + " not in " + symbol.lib_id);
}
std::set<std::string> unit_pin_numbers(const SymbolDef& symbol, int unit) {
    std::set<std::string> out;
    for (const auto& p : symbol_unit_pins(symbol, unit)) out.insert(p.number);
    return out;
}
std::string side_of_rotation(int rotation) {
    switch ((rotation % 360 + 360) % 360) {
        case 0: return "left";
        case 180: return "right";
        case 270: return "top";
        case 90: return "bottom";
        default: throw SchematicPlaceError("unsupported pin side rotation " + std::to_string(rotation));
    }
}

std::set<std::string> label_drawn_nets(const CircuitSheetIr& circuit) {
    std::set<std::string> out;
    for (const auto& hint : circuit.hints) {
        if (hint.style != LABEL_STYLE) continue;
        const auto found = std::find_if(circuit.nets.begin(), circuit.nets.end(),
            [&](const auto& n) { return n.name == hint.net; });
        if (found == circuit.nets.end())
            throw std::invalid_argument("sheet " + py_quote(circuit.name) + ": label hint on " + py_quote(hint.net)
                + ", which is not a net of the sheet");
        if (found->net_class != "signal")
            throw std::invalid_argument("sheet " + py_quote(circuit.name) + ": label hint on " + py_quote(hint.net)
                + ": only a signal net is drawn by labels, and it is a " + found->net_class + " net");
        out.insert(hint.net);
    }
    return out;
}

std::map<std::string, std::string> label_pin_nets(const CircuitSheetIr& circuit) {
    const auto drawn = label_drawn_nets(circuit);
    std::set<std::string> taken;
    for (const auto& n : circuit.nets) taken.insert(n.name);
    std::map<std::string, std::string> out;
    for (const auto& n : circuit.nets) {
        if (!drawn.count(n.name)) continue;
        for (std::size_t k = 0; k < n.pins.size(); ++k) {
            const auto name = pin_net_name(n.name, k);
            if (!taken.insert(name).second)
                throw std::invalid_argument("sheet " + py_quote(circuit.name) + ": label-drawn net " + py_quote(n.name)
                    + " cannot name its pin " + n.pins[k].ref + "." + n.pins[k].pin + " " + py_quote(name)
                    + ", which is already a net of the sheet");
            out.emplace(name, n.name);
        }
    }
    return out;
}

CircuitSheetIr split_label_nets(const CircuitSheetIr& circuit) {
    const auto names = label_pin_nets(circuit);
    if (names.empty()) return circuit;
    std::set<std::string> drawn;
    for (const auto& entry : names) drawn.insert(entry.second);
    CircuitSheetIr out = circuit;
    out.nets.clear();
    for (const auto& n : circuit.nets) {
        if (!drawn.count(n.name)) { out.nets.push_back(n); continue; }
        for (std::size_t k = 0; k < n.pins.size(); ++k)
            out.nets.push_back({pin_net_name(n.name, k), n.net_class, {n.pins[k]}});
    }
    out.hints.erase(std::remove_if(out.hints.begin(), out.hints.end(),
        [&](const auto& hint) { return drawn.count(hint.net) != 0; }), out.hints.end());
    return out;
}

Engine::Engine(const CircuitSheetIr& circuit, SymbolLibrary& library, const SchematicSpacing& spacing,
        QuantizationCounts* invocation_counts)
    : counts(invocation_counts ? invocation_counts : &owned_counts), c(split_label_nets(circuit)),
      label_of(label_pin_nets(circuit)), lib(library), sp(spacing) {
    for (std::size_t i = 0; i < c.parts.size(); ++i) {
        if (!parts_.emplace(c.parts[i].ref, i).second)
            throw SchematicPlaceError("duplicate part reference " + c.parts[i].ref);
    }
    for (std::size_t i = 0; i < c.nets.size(); ++i) {
        const auto& n = c.nets[i];
        if (!nets_.emplace(n.name, i).second)
            throw SchematicPlaceError("duplicate net name " + n.name);
        for (const auto& p : n.pins) pin2net_.emplace(PinKey{p.ref, p.pin}, i);
    }
    _classify();
}
const CircuitPartIr& Engine::part(const std::string& ref) const {
    const auto found = parts_.find(ref);
    if (found == parts_.end()) throw SchematicPlaceError("unknown part " + py_quote(ref));
    return c.parts[found->second];
}
const CircuitNetIr& Engine::net(const std::string& name) const {
    const auto found = nets_.find(name);
    if (found == nets_.end()) throw SchematicPlaceError("unknown net " + py_quote(name));
    return c.nets[found->second];
}
const CircuitNetIr* Engine::net_of(const std::string& ref, const std::string& number) const {
    const auto found = pin2net_.find({ref, number});
    return found == pin2net_.end() ? nullptr : &c.nets[found->second];
}
std::string Engine::other_pin(const std::string& ref, const std::string& number) {
    const auto& p = part(ref);
    auto numbers = unit_pin_numbers(lib.get(p.lib_id), p.unit);
    numbers.erase(number);
    if (numbers.size() != 1) throw SchematicPlaceError(ref + " is not a 2-pin part");
    return *numbers.begin();
}
std::string Engine::_pin_of_net(const std::string& ref, const std::string& name) {
    const auto& p = part(ref);
    for (const auto& number : unit_pin_numbers(lib.get(p.lib_id), p.unit)) {
        const auto* n = net_of(ref, number);
        if (n && n->name == name) return number;
    }
    throw SchematicPlaceError(ref + ": no pin on net " + py_quote(name));
}
std::string Engine::_power_lib(const std::string& name) const {
    static const std::map<std::string, std::string> known{
        {"+3V3", "power:+3V3"}, {"+5V", "power:+5V"}, {"+1V8", "power:+1V8"},
        {"GND", "power:GND"}, {"VBUS", "power:VBUS"}, {"CHASSIS_GND", "schgen:CHASSIS_GND"}};
    if (const auto found = known.find(name); found != known.end()) return found->second;
    // Every remaining entry in Python POWER_LIBS is exactly schgen:<+rail>.
    if (!name.empty() && name.front() == '+') return "schgen:" + name;
    if (const auto found = nets_.find(name); found != nets_.end() && c.nets[found->second].net_class == "ground")
        return "schgen:" + name;
    throw SchematicPlaceError("no power symbol mapped for rail " + py_quote(name));
}
Point Engine::_dodge_value_off_nc(const std::string& text, Point value, double ax, double ay) const {
    return dodge_value_off_nc(text, value.first, value.second, ax, ay,
                               U, CHAR_W, LINE_H, TEXT_SIZE, _nc_boxes(), 0.2);
}
std::size_t Engine::power(const std::string& name, double x, double y, int rotation, bool show_value) {
    if (rotation == static_cast<int>(HALF_TURN.value)) {
        const Point seat = _upright_seat(name, {x, y}, show_value);
        x = seat.first;
        y = seat.second;
        rotation = 0;
    }
    ++_pwr;
    const auto id = _power_lib(name);
    const auto& symbol = lib.get(id);
    const auto ref = numbered("#PWR", _pwr);
    auto value = value_anchor(symbol, x, y, rotation);
    if (show_value) value = _dodge_value_off_nc(name, value, x, y);
    pl.powers.push_back({id, name, ref, x, y, rotation, name,
                        SchematicTextPosition{value.first, value.second, 0}, show_value});
    pl.boxes.push_back(body_box_page(symbol, x, y, rotation, "body", ref));
    pl.boxes.back().rail = name;
    pl.boxes.back().turn = rotation;
    if (show_value) pl.boxes.push_back(visual(centered_box(name, value.first, value.second), "value", ref));
    return pl.powers.size() - 1;
}
std::size_t Engine::flag(const std::string& name, double x, double y, int rotation) {
    ++_flg;
    const auto& symbol = lib.get("power:PWR_FLAG");
    const auto ref = numbered("#FLG", _flg);
    pl.powers.push_back({"power:PWR_FLAG", "PWR_FLAG", ref, x, y, rotation, name, std::nullopt, false});
    pl.boxes.push_back(body_box_page(symbol, x, y, rotation, "body", ref));
    pl.boxes.back().rail = name;
    return pl.powers.size() - 1;
}
void Engine::passive(const std::string& ref, double x, double y, int rotation, const std::string& side) {
    const auto& p = part(ref);
    const auto& symbol = lib.get(p.lib_id);
    const auto body = body_box_page(symbol, x, y, rotation, "body", ref, p.unit);
    const int half_turn = static_cast<int>(HALF_TURN.value);
    const int quarter_turn = static_cast<int>(QUARTER_TURN.value);
    const bool quarter_rotated = (rotation % half_turn + half_turn) % half_turn == quarter_turn;
    bool horizontal_body = quarter_rotated;
    const auto& unit_pins = symbol_unit_pins(symbol, p.unit);
    if (unit_pins.size() >= 2) {
        double px0 = std::numeric_limits<double>::infinity(), py0 = px0;
        double px1 = -px0, py1 = -px0;
        for (const auto& sym_pin : unit_pins) {
            const auto tip = pin_page_position(sym_pin, x, y, rotation);
            px0 = std::min(px0, tip.first); px1 = std::max(px1, tip.first);
            py0 = std::min(py0, tip.second); py1 = std::max(py1, tip.second);
        }
        horizontal_body = px1 - px0 > py1 - py0;
    }
    SchematicTextPosition rp{};
    SchematicTextPosition vp{};
    bool above_below = sp.refine && horizontal_body;
    if (above_below) {
        const Box4 ref_above = centered_box(ref, x, body.y0 - U);
        const Box4 val_below = centered_box(p.value, x, body.y1 + U);
        above_below = _spot_free(ref_above) && _spot_free(val_below);
        if (above_below) {
            const double margin = passive_pin_corridor_margin_mm.value;
            const auto blocks_pin = [&](const Box4& b, Point tip, const std::string& pin_side) {
                if (pin_side == "left") return b.x0 <= tip.first && tip.second >= b.y0 - margin && tip.second <= b.y1 + margin;
                if (pin_side == "right") return b.x1 >= tip.first && tip.second >= b.y0 - margin && tip.second <= b.y1 + margin;
                if (pin_side == "top") return b.y0 <= tip.second && tip.first >= b.x0 - margin && tip.first <= b.x1 + margin;
                return b.y1 >= tip.second && tip.first >= b.x0 - margin && tip.first <= b.x1 + margin;
            };
            for (const auto& placed : pl.parts) {
                if (std::find(multi.begin(), multi.end(), placed.ref) == multi.end()) continue;
                for (const auto& ppin : symbol_unit_pins(lib.get(placed.lib_id), placed.unit)) {
                    if (ppin.hidden) continue;
                    const auto tip = pin_page_position(ppin, placed.x, placed.y, placed.rotation);
                    const auto pin_side = side_of_rotation(ppin.rotation + placed.rotation);
                    if (blocks_pin(ref_above, tip, pin_side) || blocks_pin(val_below, tip, pin_side)) {
                        above_below = false;
                        break;
                    }
                }
                if (!above_below) break;
            }
        }
    }
    if (above_below) {
        rp = {x, body.y0 - U, 0};
        vp = {x, body.y1 + U, 0};
    } else {
        const double rw = text_wh(ref).first, vw = text_wh(p.value).first;
        const double rx = side == "right" ? body.x1 + TEXT_GAP + rw / 2 : body.x0 - TEXT_GAP - rw / 2;
        const double vx = side == "right" ? body.x1 + TEXT_GAP + vw / 2 : body.x0 - TEXT_GAP - vw / 2;
        const int ta = !sp.refine && quarter_rotated ? quarter_turn : 0;
        rp = {rx, y - U, ta};
        vp = {vx, y + U, ta};
    }
    pl.parts.push_back({ref, p.lib_id, p.value, x, y, rotation, p.footprint, rp, vp, p.unit});
    pl.boxes.push_back(body);
    pl.boxes.push_back(visual(centered_box(ref, rp.x, rp.y), "reference", ref));
    pl.boxes.push_back(visual(centered_box(p.value, vp.x, vp.y), "value", ref));
    _done.insert(ref);
}
void Engine::label(const std::string& name, double x, double y, int rotation, const std::string& shape) {
    x = py_round(x, 3); y = py_round(y, 3);
    pl.hlabels.push_back({name, x, y, rotation, shape});
    pl.boxes.push_back(visual(glabel_box(name, x, y, rotation), "label", "label:" + name));
}
void Engine::llabel(const std::string& name, double x, double y, int rotation) {
    x = py_round(x, 3); y = py_round(y, 3);
    pl.llabels.push_back({name, x, y, rotation});
    pl.boxes.push_back(visual(llabel_box(name, x, y, rotation), "label", "label:" + name));
}
std::vector<Box4> Engine::_boxes() const {
    std::vector<Box4> boxes;
    for (const auto& b : pl.boxes) boxes.push_back(b.bounds());
    return boxes;
}
std::vector<Box4> Engine::_plan_seg_boxes() const {
    std::vector<Box4> boxes;
    for (const auto& entry : pl.plans) for (const auto& path : entry.second) {
        for (std::size_t i = 1; i < path.size(); ++i) {
            const auto& a = path[i - 1]; const auto& b = path[i];
            boxes.push_back({std::min(a.first, b.first) - 0.127, std::min(a.second, b.second) - 0.127,
                             std::max(a.first, b.first) + 0.127, std::max(a.second, b.second) + 0.127});
        }
    }
    return boxes;
}
std::vector<Box4> Engine::_nc_boxes() const {
    std::vector<Box4> boxes;
    constexpr double half = NC_MARKER / 2;
    for (const auto& p : pl.no_connects) boxes.push_back({p.x - half, p.y - half, p.x + half, p.y + half});
    return boxes;
}
namespace {
bool box_eq(const Box4& a, const Box4& b) {
    return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1;
}
}

void SpatialBoxIndex::invalidate() {
    box_boxes_.clear();
    nc_boxes_.clear();
    seg_boxes_.clear();
    seg_owners_.clear();
    box_buckets_.clear();
    nc_buckets_.clear();
    seg_buckets_.clear();
    nc_pts_.clear();
    plan_marks_.clear();
}

int SpatialBoxIndex::cell_of(double value) {
    return static_cast<int>(std::floor(value / spatial_cell_mm.value));
}

std::uint64_t SpatialBoxIndex::pack_key(int gx, int gy) {
    const auto shift = static_cast<unsigned>(spatial_key_shift.value);
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(gx)) << shift)
        ^ static_cast<std::uint32_t>(gy);
}

void SpatialBoxIndex::insert_box(
    std::unordered_map<std::uint64_t, std::vector<std::size_t>>& buckets,
    std::vector<Box4>& storage, const Box4& box) {
    const std::size_t idx = storage.size();
    storage.push_back(box);
    const int gx0 = cell_of(box.x0);
    const int gx1 = cell_of(box.x1);
    const int gy0 = cell_of(box.y0);
    const int gy1 = cell_of(box.y1);
    for (int gx = gx0; gx <= gx1; ++gx) {
        for (int gy = gy0; gy <= gy1; ++gy) {
            buckets[pack_key(gx, gy)].push_back(idx);
        }
    }
}

void SpatialBoxIndex::pop_box(
    std::unordered_map<std::uint64_t, std::vector<std::size_t>>& buckets,
    std::vector<Box4>& storage) {
    const Box4 box = storage.back();
    storage.pop_back();
    const int gx0 = cell_of(box.x0);
    const int gx1 = cell_of(box.x1);
    const int gy0 = cell_of(box.y0);
    const int gy1 = cell_of(box.y1);
    for (int gx = gx0; gx <= gx1; ++gx) {
        for (int gy = gy0; gy <= gy1; ++gy) {
            buckets.at(pack_key(gx, gy)).pop_back();
        }
    }
}

bool SpatialBoxIndex::query_buckets(
    const std::unordered_map<std::uint64_t, std::vector<std::size_t>>& buckets,
    const std::vector<Box4>& storage, const Box4& bx, double pad) {
    const int gx0 = cell_of(bx.x0 - pad);
    const int gx1 = cell_of(bx.x1 + pad);
    const int gy0 = cell_of(bx.y0 - pad);
    const int gy1 = cell_of(bx.y1 + pad);
    for (int gx = gx0; gx <= gx1; ++gx) {
        for (int gy = gy0; gy <= gy1; ++gy) {
            const auto it = buckets.find(pack_key(gx, gy));
            if (it == buckets.end()) continue;
            for (const std::size_t idx : it->second) {
                const Box4& b = storage[idx];
                if (bx.x0 - pad < b.x1 && bx.x1 + pad > b.x0
                    && bx.y0 - pad < b.y1 && bx.y1 + pad > b.y0) {
                    return false;
                }
            }
        }
    }
    return true;
}

bool SpatialBoxIndex::rollback_boxes_and_ncs(const SchematicPlacement& pl) {
    const std::size_t kept_boxes = std::min(pl.boxes.size(), box_boxes_.size());
    if (kept_boxes > 0 && (!box_eq(pl.boxes[0].bounds(), box_boxes_[0])
                           || !box_eq(pl.boxes[kept_boxes - 1].bounds(), box_boxes_[kept_boxes - 1]))) {
        invalidate();
        return false;
    }
    while (box_boxes_.size() > kept_boxes) pop_box(box_buckets_, box_boxes_);

    const std::size_t kept_ncs = std::min(pl.no_connects.size(), nc_boxes_.size());
    if (kept_ncs > 0) {
        const auto& first_nc = pl.no_connects[0];
        const auto& last_nc = pl.no_connects[kept_ncs - 1];
        if (first_nc.x != nc_pts_[0].first || first_nc.y != nc_pts_[0].second
            || last_nc.x != nc_pts_[kept_ncs - 1].first || last_nc.y != nc_pts_[kept_ncs - 1].second) {
            invalidate();
            return false;
        }
    }
    while (nc_boxes_.size() > kept_ncs) {
        pop_box(nc_buckets_, nc_boxes_);
        nc_pts_.pop_back();
    }
    return true;
}

bool SpatialBoxIndex::rollback_plans(const SchematicPlacement& pl) {
    const std::size_t kept_plans = std::min(pl.plans.size(), plan_marks_.size());
    if (kept_plans > 0) {
        for (const std::size_t k : {std::size_t{0}, kept_plans - 1}) {
            const auto& mark = plan_marks_[k];
            const auto& entry = pl.plans[k];
            if (entry.first != mark.net) { invalidate(); return false; }
            const std::size_t kept_paths = std::min(entry.second.size(), mark.path_segs.size());
            if (kept_paths > 0) {
                const auto& path = entry.second[kept_paths - 1];
                const auto& last_opt = mark.path_last[kept_paths - 1];
                if (path.empty() != !last_opt.has_value() || (!path.empty() && path.back() != *last_opt)) {
                    invalidate(); return false;
                }
            }
        }
    }
    std::size_t expected_removed = 0;
    for (std::size_t k = kept_plans; k < plan_marks_.size(); ++k)
        for (const std::size_t sc : plan_marks_[k].path_segs) expected_removed += sc;
    bool any_shrank = kept_plans < plan_marks_.size();
    for (std::size_t k = 0; k < kept_plans; ++k) {
        const auto& mark = plan_marks_[k];
        const std::size_t new_paths = pl.plans[k].second.size();
        if (new_paths < mark.path_segs.size()) {
            any_shrank = true;
            for (std::size_t pi = new_paths; pi < mark.path_segs.size(); ++pi) expected_removed += mark.path_segs[pi];
        }
    }
    if (!any_shrank) return true;
    if (expected_removed > 0) {
        std::size_t popped = 0;
        while (!seg_owners_.empty()) {
            const auto owner = seg_owners_.back();
            if (owner.plan_idx < kept_plans && owner.path_idx < pl.plans[owner.plan_idx].second.size()) break;
            pop_box(seg_buckets_, seg_boxes_);
            seg_owners_.pop_back();
            ++popped;
        }
        if (popped != expected_removed) { invalidate(); return false; }
    }
    if (plan_marks_.size() > kept_plans) plan_marks_.resize(kept_plans);
    for (std::size_t k = 0; k < kept_plans; ++k) {
        const std::size_t new_paths = pl.plans[k].second.size();
        if (new_paths < plan_marks_[k].path_segs.size()) {
            plan_marks_[k].path_segs.resize(new_paths);
            plan_marks_[k].path_last.resize(new_paths);
        }
    }
    return true;
}

void SpatialBoxIndex::rollback(const SchematicPlacement& pl) {
    if (rollback_boxes_and_ncs(pl)) rollback_plans(pl);
}

void SpatialBoxIndex::rollback_trusted(const SchematicPlacement& pl) {
    while (box_boxes_.size() > pl.boxes.size()) pop_box(box_buckets_, box_boxes_);
    while (nc_boxes_.size() > pl.no_connects.size()) {
        pop_box(nc_buckets_, nc_boxes_);
        nc_pts_.pop_back();
    }
    while (!seg_owners_.empty()) {
        const auto owner = seg_owners_.back();
        if (owner.plan_idx < pl.plans.size()
            && owner.path_idx < pl.plans[owner.plan_idx].second.size()) break;
        pop_box(seg_buckets_, seg_boxes_);
        seg_owners_.pop_back();
        if (owner.plan_idx < plan_marks_.size()) {
            const std::size_t kept = owner.plan_idx < pl.plans.size()
                ? std::min(pl.plans[owner.plan_idx].second.size(), plan_marks_[owner.plan_idx].path_segs.size())
                : 0;
            if (kept < plan_marks_[owner.plan_idx].path_segs.size()) {
                plan_marks_[owner.plan_idx].path_segs.resize(kept);
                plan_marks_[owner.plan_idx].path_last.resize(kept);
            }
        }
    }
    if (plan_marks_.size() > pl.plans.size()) plan_marks_.resize(pl.plans.size());
}

void SpatialBoxIndex::sync(const SchematicPlacement& pl) {
    rollback(pl);
    for (std::size_t i = box_boxes_.size(); i < pl.boxes.size(); ++i) {
        insert_box(box_buckets_, box_boxes_, pl.boxes[i].bounds());
    }
    const double half_nc = NC_MARKER / 2;
    for (std::size_t i = nc_boxes_.size(); i < pl.no_connects.size(); ++i) {
        const auto& p = pl.no_connects[i];
        nc_pts_.push_back({p.x, p.y});
        insert_box(nc_buckets_, nc_boxes_,
                   {p.x - half_nc, p.y - half_nc, p.x + half_nc, p.y + half_nc});
    }
    const double wire_half = route_grid_constants::schematic_wire_clearance.value;
    for (std::size_t k = 0; k < pl.plans.size(); ++k) {
        const auto& [name, paths] = pl.plans[k];
        if (k == plan_marks_.size()) {
            plan_marks_.push_back({name, {}, {}});
        }
        auto& mark = plan_marks_[k];
        for (std::size_t pi = mark.path_segs.size(); pi < paths.size(); ++pi) {
            const auto& path = paths[pi];
            std::size_t added = 0;
            for (std::size_t i = 1; i < path.size(); ++i) {
                const auto& a = path[i - 1];
                const auto& b = path[i];
                insert_box(seg_buckets_, seg_boxes_,
                           {std::min(a.first, b.first) - wire_half,
                            std::min(a.second, b.second) - wire_half,
                            std::max(a.first, b.first) + wire_half,
                            std::max(a.second, b.second) + wire_half});
                seg_owners_.push_back({k, pi});
                ++added;
            }
            mark.path_segs.push_back(added);
            mark.path_last.push_back(path.empty() ? std::nullopt : std::optional<Point>{path.back()});
        }
    }
}

bool SpatialBoxIndex::spot_free(const SchematicPlacement& pl, const Box4& bx, double pad) {
    sync(pl);
    if (pad < 0.0) {
        for (const auto* storage : {&box_boxes_, &nc_boxes_}) {
            for (const Box4& b : *storage) {
                if (bx.x0 - pad < b.x1 && bx.x1 + pad > b.x0
                    && bx.y0 - pad < b.y1 && bx.y1 + pad > b.y0) {
                    return false;
                }
            }
        }
    } else {
        if (!query_buckets(box_buckets_, box_boxes_, bx, pad)) return false;
        if (!query_buckets(nc_buckets_, nc_boxes_, bx, pad)) return false;
    }
    return query_buckets(seg_buckets_, seg_boxes_, bx, 0.0);
}

bool Engine::_spot_free(const Box4& b, double pad) const {
    return _spatial_index.spot_free(pl, b, pad);
}
Box4 Engine::_extent() const {
    std::vector<Point> points;
    for (const auto& entry : pl.plans) for (const auto& path : entry.second)
        points.insert(points.end(), path.begin(), path.end());
    return boxes_paths_extent(_boxes(), points);
}
double Engine::_band_edge(double y0, double y1, int side, double default_edge) const {
    return band_edge(y0, y1, side, default_edge, _boxes(), _plan_seg_boxes());
}

void Engine::_classify() {
    multi.clear(); multi_nets.clear(); cluster.clear(); pull.clear(); hang.clear();
    series.clear(); trunks.clear(); shunts.clear(); float_chains.clear();
    for (const auto& p : c.parts) {
        const auto& sym = lib.get(p.lib_id);
        if (sym.unit_count() > 1 || unit_pin_numbers(sym, p.unit).size() > 2) multi.push_back(p.ref);
    }
    const std::set<std::string> mset(multi.begin(), multi.end());
    for (const auto& n : c.nets) for (const auto& p : n.pins) {
        if (mset.count(p.ref)) { multi_nets.insert(n.name); break; }
    }
    for (const auto& p : c.parts) {
        if (mset.count(p.ref)) continue;
        const auto pins = unit_pin_numbers(lib.get(p.lib_id), p.unit);
        if (pins.size() != 2) throw SchematicPlaceError(p.ref + ": " + std::to_string(pins.size())
            + "-pin part is neither a multi-pin part nor a 2-pin passive");
        const auto* n1 = net_of(p.ref, *pins.begin());
        const auto* n2 = net_of(p.ref, *std::next(pins.begin()));
        if (!n1 || !n2) throw SchematicPlaceError(p.ref + ": unnetted passive");
        if (label_of.count(n1->name) || label_of.count(n2->name)) continue;
        const auto& a = n1->net_class; const auto& b = n2->net_class;
        if ((a == "power" && b == "ground") || (a == "ground" && b == "power")) {
            cluster[a == "power" ? n1->name : n2->name].push_back(p.ref);
        } else if (a == "power" || b == "power") {
            const auto* sig = b == "power" ? n1 : n2;
            const auto* rail = b == "power" ? n2 : n1;
            pull[sig->name].emplace_back(p.ref, rail->name);
        } else if (a == "ground" || b == "ground") {
            hang[b == "ground" ? n1->name : n2->name].push_back(p.ref);
        } else series.push_back({p.ref, n1->name, n2->name});
    }
    for (const auto& n : c.nets) {
        std::set<std::string> mp;
        for (const auto& p : n.pins) if (mset.count(p.ref)) mp.insert(p.ref);
        bool hinted = false;
        for (const auto& hint : c.hints) if (hint.net == n.name && hint.style == "trunk") hinted = true;
        if ((n.net_class == "signal" && (n.pins.size() >= 4 || hinted || (n.pins.size() >= 3 && mp.size() >= 2)))
            || (n.net_class == "port" && n.pins.size() >= 4 && mp.size() >= 2)) {
            auto trunk = std::make_shared<Trunk>(); trunk->net = n.name;
            trunks[n.name] = std::move(trunk);
        }
    }
    for (const auto& ref : multi) {
        bool has_signal = false, all_passive = true, ground = false, power = false;
        const auto& mp_part = part(ref);
        for (const auto& p : symbol_unit_pins(lib.get(mp_part.lib_id), mp_part.unit)) {
            const auto* n = net_of(ref, p.number);
            if (!n) continue;
            if (signal(*n)) { has_signal = true; if (p.etype != "passive") all_passive = false; }
            ground |= n->net_class == "ground"; power |= n->net_class == "power";
        }
        const bool clamp = !ref.empty() && ref.front() != 'J' && has_signal && all_passive && ground && !power;
        const std::size_t threshold = clamp ? 1 : 2;
        bool any_net = false, all_shared = true;
        for (const auto& n : c.nets) {
            if (!signal(n)) continue;
            bool owns = false;
            std::set<std::string> others;
            for (const auto& p : n.pins) {
                if (p.ref == ref) owns = true;
                else if (mset.count(p.ref)) others.insert(p.ref);
            }
            if (owns) { any_net = true; if (others.size() < threshold) all_shared = false; }
        }
        if (any_net && all_shared) shunts.push_back(ref);
    }
    _extract_float_chains();
    _detect_power_path();
}

void Engine::_extract_float_chains() {
    std::set<std::string> floating;
    for (const auto& n : c.nets)
        if (signal(n) && !multi_nets.count(n.name) && !trunks.contains(n.name)) floating.insert(n.name);
    FloatLegs legs;
    for (const auto& name : floating) legs[name];
    auto kind_of = [&](const std::string& name) -> std::string {
        const auto& cls = net(name).net_class;
        if (cls == "power") return "rail";
        if (cls == "ground") return "gnd";
        if (trunks.contains(name)) return "trunk";
        return floating.count(name) ? "float" : "pin";
    };
    for (const auto& [sig, pulls] : pull) if (floating.count(sig))
        for (const auto& [ref, rail] : pulls) legs.at(sig).push_back({ref, rail, "rail"});
    for (const auto& [sig, hangs] : hang) if (floating.count(sig)) {
        for (const auto& ref : hangs) {
            std::optional<std::string> far;
            const auto& hp = part(ref);
            for (const auto& number : unit_pin_numbers(lib.get(hp.lib_id), hp.unit)) {
                const auto* n = net_of(ref, number);
                if (n && n->name != sig) { far = n->name; break; }
            }
            if (!far) throw SchematicPlaceError(ref + ": no far net for floating leg " + py_quote(sig));
            legs.at(sig).push_back({ref, *far, "gnd"});
        }
    }
    for (const auto& s : series) {
        if (floating.count(s.a)) legs.at(s.a).push_back({s.ref, s.b, kind_of(s.b)});
        if (floating.count(s.b)) legs.at(s.b).push_back({s.ref, s.a, kind_of(s.a)});
    }
    float_chains.clear();
    std::set<std::string> beside_labels;
    for (const auto& p : c.parts) {
        if (std::find(multi.begin(), multi.end(), p.ref) != multi.end()) continue;
        std::vector<const CircuitNetIr*> ends;
        for (const auto& number : unit_pin_numbers(lib.get(p.lib_id), p.unit)) ends.push_back(net_of(p.ref, number));
        if (std::none_of(ends.begin(), ends.end(), [&](const auto* n) { return n && label_of.count(n->name); })) continue;
        for (const auto* n : ends) if (n && !label_of.count(n->name)) beside_labels.insert(n->name);
    }
    std::set<std::string> seen, unmatched;
    for (const auto& f : floating) {
        if (seen.count(f) || legs.at(f).empty()) continue;
        std::set<std::string> component{f};
        Refs todo{f};
        while (!todo.empty()) {
            const auto cur = todo.back(); todo.pop_back();
            for (const auto& leg : legs.at(cur))
                if (leg.kind == "float" && component.insert(leg.far).second) todo.push_back(leg.far);
        }
        seen.insert(component.begin(), component.end());
        if (std::any_of(component.begin(), component.end(), [&](const auto& n) { return beside_labels.count(n) != 0; })) {
            for (const auto& n : component) for (const auto& leg : legs.at(n)) unmatched.insert(leg.ref);
            continue;
        }
        if (component.size() == 1 && net(f).net_class == "port" && legs.at(f).size() == 1
            && legs.at(f).front().kind == "pin") continue;
        try { float_chains.push_back(_linearise(component, legs)); }
        catch (const UnmatchedTopology&) {
            for (const auto& n : component) for (const auto& leg : legs.at(n)) unmatched.insert(leg.ref);
        }
    }
    std::set<std::string> used = unmatched;
    for (const auto& chain : float_chains) {
        for (const auto& leg : chain->legs) used.insert(leg.ref);
        for (const auto& entry : chain->hangs) used.insert(entry.second.begin(), entry.second.end());
    }
    Refs empty;
    for (auto& [key, values] : pull) {
        remove_if(values, [&](const auto& v) { return used.count(v.first); });
        if (values.empty()) empty.push_back(key);
    }
    for (const auto& key : empty) pull.erase(key);
    empty.clear();
    for (auto& [key, values] : hang) {
        remove_if(values, [&](const auto& v) { return used.count(v); });
        if (values.empty()) empty.push_back(key);
    }
    for (const auto& key : empty) hang.erase(key);
    remove_if(series, [&](const auto& v) { return used.count(v.ref); });
}

ChainPtr Engine::_linearise(const std::set<std::string>& component, const FloatLegs& legs) {
    std::vector<ChainEnd> ends;
    for (const auto& n : component) for (const auto& leg : legs.at(n))
        if (leg.kind != "float") ends.push_back({leg.ref, n, leg.far, leg.kind});
    std::stable_sort(ends.begin(), ends.end(), [](const auto& a, const auto& b) {
        return priority(a.kind) < priority(b.kind);
    });
    const auto prefix = "floating nets " + component_name(component);
    if (ends.empty()) throw SchematicPlaceError(prefix + ": no rail/pin end");
    const auto top = ends.front();
    std::vector<ChainEnd> bottoms(ends.begin() + 1, ends.end());
    auto cap = [&](const std::string& ref) {
        const auto& id = part(ref).lib_id;
        return id.size() >= 2 && id.compare(id.size() - 2, 2, ":C") == 0;
    };
    std::stable_sort(bottoms.begin(), bottoms.end(), [&](const auto& a, const auto& b) {
        return std::make_pair(a.kind != "gnd", cap(a.ref)) < std::make_pair(b.kind != "gnd", cap(b.ref));
    });
    const bool port_tail = bottoms.empty() && top.kind == "trunk";
    if (bottoms.empty() && !port_tail) return _linearise_port_strap(component, legs, ends);
    auto chain = std::make_shared<FloatChain>();
    chain->root = top.far;
    chain->legs.push_back({top.ref, top.far, top.net});
    std::set<std::string> used{top.ref};
    auto cur = top.net;
    while (true) {
        const auto& choices = legs.at(cur);
        const auto next = std::find_if(choices.begin(), choices.end(), [&](const auto& leg) {
            return !used.count(leg.ref) && leg.kind == "float";
        });
        if (next != choices.end()) {
            used.insert(next->ref); chain->legs.push_back({next->ref, cur, next->far});
            cur = next->far; continue;
        }
        if (port_tail && net(cur).net_class == "port") break;
        const auto tail = std::find_if(bottoms.begin(), bottoms.end(), [&](const auto& end) {
            return end.net == cur && !used.count(end.ref);
        });
        if (tail == bottoms.end()) throw SchematicPlaceError(prefix + ": cannot close chain at " + py_quote(cur));
        used.insert(tail->ref); chain->legs.push_back({tail->ref, cur, tail->far});
        break;
    }
    for (const auto& n : component) for (const auto& leg : legs.at(n)) {
        if (used.count(leg.ref)) continue;
        if (leg.kind != "gnd") throw UnmatchedTopology(leg.ref + ": unsupported extra leg on floating net "
                                                         + py_quote(n) + " (" + leg.kind + ")");
        chain->hangs[n].push_back(leg.ref); used.insert(leg.ref);
    }
    if (top.kind != "trunk" && top.kind != "pin" && top.kind != "rail")
        throw SchematicPlaceError(prefix + ": no rail/pin end");
    chain->kind = top.kind;
    if (chain->kind == "trunk") trunks.at(top.far)->chains.push_back(chain);
    return chain;
}

ChainPtr Engine::_linearise_port_strap(const std::set<std::string>& component,
        const FloatLegs& legs, const std::vector<ChainEnd>& ends) {
    const auto prefix = "floating nets " + component_name(component);
    if (ends.size() != 1 || (ends.front().kind != "rail" && ends.front().kind != "gnd"))
        throw SchematicPlaceError(prefix + ": single-ended chain without a rail/GND end");
    const auto& end = ends.front();
    std::set<std::string> used{end.ref};
    auto chain = std::make_shared<FloatChain>();
    chain->kind = "port";
    chain->legs.push_back({end.ref, end.net, end.far});
    auto cur = end.net;
    while (true) {
        const auto& choices = legs.at(cur);
        const auto next = std::find_if(choices.begin(), choices.end(), [&](const auto& leg) {
            return !used.count(leg.ref) && leg.kind == "float";
        });
        if (next == choices.end()) break;
        used.insert(next->ref); chain->legs.push_back({next->ref, next->far, cur});
        cur = next->far;
    }
    chain->root = cur;
    if (net(cur).net_class != "port") throw SchematicPlaceError(prefix + ": single-ended chain tops out on non-PORT net "
        + py_quote(cur) + " — dangling internal net");
    for (const auto& n : component) for (const auto& leg : legs.at(n)) {
        if (used.count(leg.ref)) continue;
        if (leg.kind != "gnd") throw UnmatchedTopology(leg.ref + ": unsupported extra leg on floating net "
                                                         + py_quote(n) + " (" + leg.kind + ")");
        chain->hangs[n].push_back(leg.ref); used.insert(leg.ref);
    }
    std::reverse(chain->legs.begin(), chain->legs.end());
    return chain;
}

void Engine::_restore_label_nets(SchematicPlacement& out) {
    if (label_of.empty()) return;
    const auto drawn = [&](const std::string& name) {
        const auto found = label_of.find(name);
        return found == label_of.end() ? name : found->second;
    };
    for (const auto& h : out.hlabels)
        if (label_of.count(h.name)) throw SchematicPlaceError("label-drawn pin net " + py_quote(h.name) + " was given a sheet label");
    const std::string owner_tag = "label:";
    std::map<std::string, std::vector<std::size_t>> boxes;
    for (std::size_t i = 0; i < out.boxes.size(); ++i) {
        const auto& box = out.boxes[i];
        if (box.kind != "label" || box.owner.compare(0, owner_tag.size(), owner_tag) != 0) continue;
        const auto name = box.owner.substr(owner_tag.size());
        if (label_of.count(name)) boxes[name].push_back(i);
    }
    std::map<std::string, std::size_t> used;
    for (auto& l : out.llabels) {
        if (!label_of.count(l.name)) continue;
        auto& next = used[l.name];
        const auto& slots = boxes[l.name];
        if (next >= slots.size()) throw SchematicPlaceError("label-drawn pin net " + py_quote(l.name) + " has a label without its box");
        const auto target = drawn(l.name);
        out.boxes[slots[next++]] = visual(llabel_box(target, l.x, l.y, l.rotation), "label", owner_tag + target);
        l.name = target;
    }
    for (const auto& [name, slots] : boxes)
        if (used[name] != slots.size()) throw SchematicPlaceError("label-drawn pin net " + py_quote(name) + " has a label box without its label");
    decltype(out.plans) plans;
    for (auto& [name, paths] : out.plans) {
        const auto target = drawn(name);
        const auto found = std::find_if(plans.begin(), plans.end(), [&](const auto& entry) { return entry.first == target; });
        if (found == plans.end()) plans.push_back({target, std::move(paths)});
        else found->second.insert(found->second.end(), std::make_move_iterator(paths.begin()), std::make_move_iterator(paths.end()));
    }
    out.plans = std::move(plans);
    std::set<std::string> bridged;
    for (const auto& name : out.label_bridged) bridged.insert(drawn(name));
    for (const auto& entry : label_of) bridged.insert(entry.second);
    out.label_bridged = std::move(bridged);
    for (auto& stub : _open_stubs) stub.net = drawn(stub.net);
    if (&out == &pl) _spatial_index.invalidate();
}

}  // namespace schematic_place
}  // namespace schgen
