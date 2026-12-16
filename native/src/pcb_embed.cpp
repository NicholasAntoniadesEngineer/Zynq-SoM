#include "pcb_emit_internal.hpp"
#include "schgen/embed_fp.hpp"
#include "schgen/layout_geometry.hpp"
#include "schgen/named_constant.hpp"
#include "schgen/thermal_via_planning.hpp"
#include "schgen/route_run.hpp"

#include <cctype>

namespace schgen::pcb_emission {
bool interface_label_part(const PcbFootprintInst& i,const PcbEmitPolicy& p) {
    if(connector_fact(p.connectors,i.value)||lookup(p.header_descriptions,i.ref)||
       lookup(p.switch_descriptions,i.ref))return true;
    const auto digit=i.ref.find_first_of("0123456789");
    const auto prefix=i.ref.substr(0,digit);
    for(const auto* name:{"J","P","TP","SW","JP","BT","LED","FID","H"})
        if(prefix==name)return true;
    for(const auto* family:{"Connector","TestPoint","Button_Switch","Switch","Jumper", "LED_","Display","Battery","Fuse","MountingHole","Fiducial"})
        if(i.footprint.find(family)!=std::string::npos)return true;
    return false;
}
Box4 courtyard(const PcbFootprintInst &i) {
    if (!i.mod || !i.mod->bbox)
        throw PcbEmissionError(i.ref + ": missing footprint courtyard geometry");
    auto b = inst_placed_box(*i.mod->bbox, i.x, i.y, i.rotation, 4);
    for (double v : {b.x0, b.y0, b.x1, b.y1})
        if (!std::isfinite(v))
            throw PcbEmissionError(i.ref + ": nonfinite footprint courtyard");
    return b;
}
Box4 body_box(const PcbFootprintInst &i) {
    if (!i.mod || !i.mod->body)
        throw PcbEmissionError(i.ref + ": missing footprint body geometry");
    auto b = inst_placed_box(*i.mod->body, i.x, i.y, i.rotation, 4);
    for (double v : {b.x0, b.y0, b.x1, b.y1})
        if (!std::isfinite(v))
            throw PcbEmissionError(i.ref + ": nonfinite footprint body");
    return b;
}
namespace {
constexpr NamedConstant fiducial_optical_margin_mm{"fiducial_optical_margin_mm", 0.5, "mm", "policy",
    "minimum optical vision mask-opening margin enforced around unnetted circular fiducial pads when placing thermal vias"};
constexpr NamedConstant inductor_keepout_min_span_mm{"inductor_keepout_min_span_mm", 3.0, "mm", "policy",
    "minimum total pad-to-pad body span of a two-pad SMD power inductor to block thermal vias"};
constexpr NamedConstant inductor_keepout_min_gap_mm{"inductor_keepout_min_gap_mm", 0.5, "mm", "policy",
    "minimum inner gap between the two SMD pads of a power inductor to block thermal vias"};
constexpr NamedConstant thermal_site_dedup_tol_mm{"thermal_site_dedup_tol_mm", 1e-3, "mm", "policy",
    "coordinate deduplication and alignment tolerance for structured secondary preferred thermal via sites"};
constexpr NamedConstant thermal_ic_exit_min_pins{"thermal_ic_exit_min_pins", 6, "pads", "policy",
    "minimum SMD pad count of a multi-pin IC whose non-ground perimeter pads reserve outward escape corridors against thermal vias"};
constexpr NamedConstant thermal_ic_exit_ray_mm{"thermal_ic_exit_ray_mm", 1.5, "mm", "policy",
    "outward escape corridor length reserved beyond the outer face of a non-ground IC perimeter pad"};
constexpr NamedConstant thermal_ic_exit_peer_sep_mm{"thermal_ic_exit_peer_sep_mm", 2.0, "mm", "policy",
    "minimum center-to-center distance to a same-net peer footprint required to treat a non-ground IC perimeter pad as externally routed"};
[[maybe_unused]] constexpr std::array pcb_embed_registry{
    fiducial_optical_margin_mm, inductor_keepout_min_span_mm, inductor_keepout_min_gap_mm,
    thermal_site_dedup_tol_mm, thermal_ic_exit_min_pins, thermal_ic_exit_ray_mm,
    thermal_ic_exit_peer_sep_mm};

struct PadOpticalInfo {
    bool is_circle = false;
    bool drilled = false;
    bool front_cu = false;
    bool back_cu = false;
    bool has_layers = false;
    double mask_margin = 0.0;
    double clearance = 0.0;
};

std::string sexpr_token(const Sexpr &n) {
    if (const auto *s = std::get_if<std::string>(&n.v)) return *s;
    if (const auto *sym = std::get_if<Sexpr::Sym>(&n.v)) return sym->name;
    return {};
}

const SexprList *find_sub_list(const SexprList &lst, const char *name) {
    for (const Sexpr &item : lst) {
        const auto *sub = std::get_if<SexprList>(&item.v);
        if (sub && !sub->empty() && std::holds_alternative<Sexpr::Sym>((*sub)[0].v) &&
            std::get<Sexpr::Sym>((*sub)[0].v).name == name)
            return sub;
    }
    return nullptr;
}

std::vector<PadOpticalInfo> scan_pad_optical_info(const Sexpr &doc) {
    std::vector<PadOpticalInfo> out;
    if (!std::holds_alternative<SexprList>(doc.v)) return out;
    const auto &root = std::get<SexprList>(doc.v);
    double part_clearance = 0.0;
    if (const SexprList *own = find_sub_list(root, "clearance");
        own && own->size() >= 2 && std::holds_alternative<double>((*own)[1].v))
        part_clearance = std::max(0.0, std::get<double>((*own)[1].v));
    for (const Sexpr &entry : root) {
        if (!tag(entry, "pad")) continue;
        const auto &lst = std::get<SexprList>(entry.v);
        const SexprList *at = find_sub_list(lst, "at");
        const SexprList *size = find_sub_list(lst, "size");
        if (!at || at->size() <= 2 || !std::holds_alternative<double>((*at)[1].v) ||
            !std::holds_alternative<double>((*at)[2].v) || !size || size->size() <= 2 ||
            !std::holds_alternative<double>((*size)[1].v) || !std::holds_alternative<double>((*size)[2].v))
            continue;
        PadOpticalInfo info;
        if (lst.size() > 2) {
            const std::string ptype = sexpr_token(lst[2]);
            info.drilled = ptype == "thru_hole" || ptype == "np_thru_hole";
        }
        if (lst.size() > 2 + 1) info.is_circle = sexpr_token(lst[2 + 1]) == "circle";
        if (const SexprList *mask = find_sub_list(lst, "solder_mask_margin");
            mask && mask->size() >= 2 && std::holds_alternative<double>((*mask)[1].v))
            info.mask_margin = std::max(0.0, std::get<double>((*mask)[1].v));
        if (const SexprList *clr = find_sub_list(lst, "clearance");
            clr && clr->size() >= 2 && std::holds_alternative<double>((*clr)[1].v))
            info.clearance = std::max(0.0, std::get<double>((*clr)[1].v));
        else
            info.clearance = part_clearance;
        if (const SexprList *lays = find_sub_list(lst, "layers")) {
            info.has_layers = true;
            for (std::size_t idx = 1; idx < lays->size(); ++idx) {
                const std::string lname = sexpr_token((*lays)[idx]);
                if (lname == "F.Cu" || lname == "*.Cu") info.front_cu = true;
                if (lname == "B.Cu" || lname == "*.Cu") info.back_cu = true;
            }
        }
        out.push_back(info);
    }
    return out;
}

Box4 unite_box4(const Box4 &a, const Box4 &b) {
    return {std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)};
}

std::optional<Box4> scan_fab_body_box(const Sexpr &doc, double ix, double iy, double rot) {
    if (!std::holds_alternative<SexprList>(doc.v)) return std::nullopt;
    std::optional<Box4> bound;
    const auto absorb = [&](const Box4 &box) {
        bound = bound ? unite_box4(*bound, box) : box;
    };
    const auto absorb_local = [&](double lx, double ly) {
        const auto [dx, dy] = turn_point(lx, ly, rot);
        absorb({ix + dx, iy + dy, ix + dx, iy + dy});
    };
    const auto read_xy = [](const SexprList &lst, const char *key, double &x, double &y) {
        const SexprList *pt = find_sub_list(lst, key);
        if (!pt || pt->size() <= 2 || !std::holds_alternative<double>((*pt)[1].v) ||
            !std::holds_alternative<double>((*pt)[2].v))
            return false;
        x = std::get<double>((*pt)[1].v);
        y = std::get<double>((*pt)[2].v);
        return true;
    };
    for (const Sexpr &entry : std::get<SexprList>(doc.v)) {
        const auto *lst = std::get_if<SexprList>(&entry.v);
        if (!lst || lst->empty()) continue;
        const std::string kind = sexpr_token((*lst)[0]);
        if (kind != "fp_line" && kind != "fp_rect" && kind != "fp_poly" &&
            kind != "fp_circle" && kind != "fp_arc")
            continue;
        const SexprList *lay = find_sub_list(*lst, "layer");
        if (!lay || lay->size() < 2) continue;
        const std::string lname = sexpr_token((*lay)[1]);
        if (lname != "F.Fab" && lname != "B.Fab") continue;
        if (kind == "fp_rect") {
            double sx = 0.0, sy = 0.0, ex = 0.0, ey = 0.0;
            if (!read_xy(*lst, "start", sx, sy) || !read_xy(*lst, "end", ex, ey)) continue;
            absorb_local(sx, sy);
            absorb_local(ex, sy);
            absorb_local(ex, ey);
            absorb_local(sx, ey);
        } else if (kind == "fp_circle") {
            double cx = 0.0, cy = 0.0, ex = 0.0, ey = 0.0;
            if (!read_xy(*lst, "center", cx, cy) || !read_xy(*lst, "end", ex, ey)) continue;
            const auto [dx, dy] = turn_point(cx, cy, rot);
            const double rad = std::hypot(ex - cx, ey - cy);
            absorb({ix + dx - rad, iy + dy - rad, ix + dx + rad, iy + dy + rad});
        } else if (kind == "fp_poly") {
            if (const SexprList *pts = find_sub_list(*lst, "pts")) {
                for (const Sexpr &pt : *pts) {
                    if (!tag(pt, "xy")) continue;
                    const auto &xy = std::get<SexprList>(pt.v);
                    if (xy.size() > 2 && std::holds_alternative<double>(xy[1].v) &&
                        std::holds_alternative<double>(xy[2].v))
                        absorb_local(std::get<double>(xy[1].v), std::get<double>(xy[2].v));
                }
            }
        } else {
            double px = 0.0, py = 0.0;
            for (const char *key : {"start", "mid", "end"})
                if (read_xy(*lst, key, px, py)) absorb_local(px, py);
        }
    }
    return bound;
}

const std::string silk_layer_suffix = ".SilkS";
const std::vector<std::string> silk_text_tags{"fp_text", "property"};
const std::vector<std::string> silk_line_tags{"fp_line", "fp_arc", "fp_rect", "fp_circle", "fp_poly", "fp_curve"};
bool on_silk(Sexpr &n) {
    Sexpr *layer = child(n, "layer");
    if (!layer) return false;
    const auto &a = std::get<SexprList>(layer->v);
    if (a.size() < 2 || !std::holds_alternative<std::string>(a[1].v)) return false;
    const std::string &name = std::get<std::string>(a[1].v);
    return name.size() >= silk_layer_suffix.size() &&
           name.compare(name.size() - silk_layer_suffix.size(), silk_layer_suffix.size(), silk_layer_suffix) == 0;
}
bool raise_number(Sexpr *holder, std::size_t at, double floor) {
    if (!holder) return false;
    auto &a = std::get<SexprList>(holder->v);
    if (a.size() <= at || !std::holds_alternative<double>(a[at].v)) return false;
    const double value = std::get<double>(a[at].v);
    if (value <= 0.0 || value >= floor) return false;
    a[at] = num(floor);
    return true;
}
bool unfilled(Sexpr &n) {
    Sexpr *fill = child(n, "fill");
    if (!fill) return true;
    const auto &a = std::get<SexprList>(fill->v);
    if (a.size() < 2 || !std::holds_alternative<Sexpr::Sym>(a[1].v)) return true;
    const std::string &mode = std::get<Sexpr::Sym>(a[1].v).name;
    return mode == "none" || mode == "no";
}
void raise_silk(Sexpr &doc, const DrcFloors &floors) {
    for (auto &n : std::get<SexprList>(doc.v)) {
        if (!std::holds_alternative<SexprList>(n.v) || !on_silk(n)) continue;
        const auto is = [&](const std::vector<std::string> &tags) {
            return std::any_of(tags.begin(), tags.end(), [&](const std::string &t) { return tag(n, t); });
        };
        if (is(silk_text_tags)) {
            Sexpr *effects = child(n, "effects");
            Sexpr *font = effects ? child(*effects, "font") : nullptr;
            if (!font) continue;
            Sexpr *size = child(*font, "size");
            if (size) {
                auto &a = std::get<SexprList>(size->v);
                if (a.size() > 2 && std::holds_alternative<double>(a[1].v) && std::holds_alternative<double>(a[2].v)) {
                    const double width = std::get<double>(a[1].v), height = std::get<double>(a[2].v);
                    if (height > 0.0 && height < floors.text_height) {
                        a[1] = num(width * floors.text_height / height);
                        a[2] = num(floors.text_height);
                    }
                }
            }
            raise_number(child(*font, "thickness"), 1, floors.text_thickness);
        } else if (is(silk_line_tags) && unfilled(n)) {
            if (Sexpr *stroke = child(n, "stroke")) raise_number(child(*stroke, "width"), 1, floors.text_thickness);
        }
    }
}
}
Sexpr embed(const PcbFootprintInst &i, const PcbEmitPolicy &p, const Uid &uid) {
    if (!i.mod)
        throw PcbEmissionError(i.ref + ": unresolved footprint");
    if (!tag(i.mod->document, "footprint"))
        throw PcbEmissionError(i.ref + ": footprint root required");
    if (!mirror_assert_ok(i.mirror, i.side,
                          std::filesystem::path(i.mod->source).parent_path().filename() ==
                              ".mirrored_fp"))
        throw PcbEmissionError(
            i.ref + ": mirror=True demands side=bottom + a .mirrored_fp document (got side='" +
            i.side + "', mod=" + i.mod->source +
            ") — a mirrored instance emitted any other way is chiral-wrong copper");
    Sexpr doc = i.mod->document;
    auto &root = std::get<SexprList>(doc.v);
    if (root.size() < 2)
        throw PcbEmissionError(i.ref + ": footprint name required");
    if (const ModelOverrideFact* found = part_fact_for(p.model_overrides, i.value, i.footprint); found && found->footprint == i.footprint) {
        const ModelOverrideFact& override = *found;
        if (i.mirror) throw PcbEmissionError(i.ref + ": model override requires unmirrored source geometry");
        if (override.path.empty() || !std::isfinite(override.rotation_z_deg))
            throw PcbEmissionError(i.ref + ": invalid model override");
        auto replacement = node("model", {str(override.path), node("offset", {node("xyz", {num(0),num(0),num(0)})}),
            node("scale", {node("xyz", {num(1),num(1),num(1)})}),
            node("rotate", {node("xyz", {num(0),num(0),num(override.rotation_z_deg)})})});
        auto first = std::find_if(root.begin(), root.end(), [](const auto& n) { return tag(n,"model"); });
        if (first == root.end()) root.push_back(std::move(replacement));
        else {
            *first = std::move(replacement);
            root.erase(std::remove_if(first + 1, root.end(), [](const auto& n) { return tag(n,"model"); }), root.end());
        }
    }
    const FootprintAliasFact* alias = part_fact(p.footprint_aliases, i.footprint);
    root[1] = str(alias ? alias->footprint : i.footprint);
    doc = embed_footprint_body(std::move(doc), i.x, i.y, i.rotation, i.side, uid("fp:" + i.ref));
    std::unordered_map<std::string, std::pair<int, std::string>> nets(i.pad_nets.begin(),
                                                                      i.pad_nets.end());
    std::unordered_map<int, std::pair<int, std::string>> inherited;
    for (const auto &[seq, n, name] : thermal_via_scan(doc, nets))
        inherited[seq] = {n, name};
    bool hide = connector_fact(p.connectors, i.value) || lookup(p.header_descriptions, i.ref) ||
                lookup(p.switch_descriptions, i.ref) ||
                i.footprint.find("TestPoint") != std::string::npos;
    if(p.interface_reference_labels_only)hide=!interface_label_part(i,p);
    if(!p.labels)hide=true;
    Sexpr out = embed_footprint_decorate(std::move(doc), i.ref, i.value, i.rotation, hide, nets,
                                         inherited, uid);
    if (p.silk_to_floor) {
        if (!p.drc_floors) throw PcbEmissionError(i.ref + ": raising silk to the fabricator minimum needs the fabricator floors");
        raise_silk(out, *p.drc_floors);
    }
    return out;
}

std::vector<ViaObstacle> escape_obstacles(const std::vector<ViaObstacle> &pads, const PcbEmitPolicy &p,
                                          const std::set<std::string> &routed_nets) {
    std::vector<ViaObstacle> out;
    std::vector<const ViaObstacle *> flat;
    std::set<std::string> flat_labels;
    double middle_x = 0, middle_y = 0;
    for (const auto &pad : pads) {
        middle_x += pad.cx;
        middle_y += pad.cy;
        if (pad.drill <= 0) {
            flat.push_back(&pad);
            flat_labels.insert(pad.label);
        }
    }
    const double pin_count = static_cast<double>(flat_labels.size());
    if (pin_count < thermal_ic_exit_min_pins.value) return out;
    const bool dense_ic = pin_count >= route::constants::dense_pins.value;
    middle_x /= static_cast<double>(pads.size());
    middle_y /= static_cast<double>(pads.size());
    const double crowd = p.default_track + 2 * p.default_clearance;
    const double reach = p.signal_via_size + p.default_clearance;
    const double half = p.default_track / 2;
    const double ray = thermal_ic_exit_ray_mm.value;
    const double max_lateral = std::max(half, p.power_track / 2.0);
    const auto gap = [](const ViaObstacle &a, const ViaObstacle &b) {
        return std::hypot(std::max(0.0, std::fabs(a.cx - b.cx) - a.hx - b.hx), std::max(0.0, std::fabs(a.cy - b.cy) - a.hy - b.hy));
    };
    for (const ViaObstacle *pad : flat) {
        if (pad->nname.empty() || pad->nname == thermal_ground_net()) continue;
        const bool crowded = dense_ic && pad->hx != pad->hy &&
            std::any_of(flat.begin(), flat.end(), [&](const ViaObstacle *other) {
                return other != pad && other->nname != pad->nname && gap(*pad, *other) < crowd;
            });
        if (crowded) {
            const bool along_x = pad->hx > pad->hy;
            const double sign = (along_x ? pad->cx >= middle_x : pad->cy >= middle_y) ? 1.0 : -1.0;
            const double seat = (along_x ? pad->hx : pad->hy) + reach;
            const double run = (seat + half) / 2;
            const double sx = along_x ? pad->cx + sign * seat : pad->cx, sy = along_x ? pad->cy : pad->cy + sign * seat;
            out.push_back({along_x ? pad->cx + sign * run : pad->cx, along_x ? pad->cy : pad->cy + sign * run, along_x ? run : half, along_x ? half : run,
                           pad->nname, 0.0, "escape of " + pad->label});
            out.push_back({sx, sy, p.signal_via_size / 2, p.signal_via_size / 2, pad->nname, p.signal_via_drill, "escape via seat of " + pad->label});
        }
        const double off_x = std::fabs(pad->cx - middle_x);
        const double off_y = std::fabs(pad->cy - middle_y);
        if (routed_nets.count(pad->nname) != 0 && std::max(off_x, off_y) > std::min(pad->hx, pad->hy)) {
            const bool along_x = crowded ? (pad->hx > pad->hy) : (off_x != off_y ? off_x > off_y : pad->hx >= pad->hy);
            const double sign = (along_x ? pad->cx >= middle_x : pad->cy >= middle_y) ? 1.0 : -1.0;
            const double pad_along_half = along_x ? pad->hx : pad->hy;
            const double pad_perp_half = along_x ? pad->hy : pad->hx;
            const double lateral = std::min(std::max(half, pad_perp_half), max_lateral);
            const double ray_half = ray / 2.0;
            const double ray_center = (along_x ? pad->cx : pad->cy) + sign * (pad_along_half + ray_half);
            out.push_back({along_x ? ray_center : pad->cx, along_x ? pad->cy : ray_center,
                           along_x ? ray_half : lateral, along_x ? lateral : ray_half,
                           pad->nname, 0.0, "escape of " + pad->label});
        }
    }
    return out;
}

std::vector<ViaObstacle> thermal_obstacles(const PcbCheckModel &m, const PcbEmitPolicy &p, QuantizationCounts* counts) {
    std::map<int, std::string> net_names;
    for (const auto &[name, n] : m.net_numbers)
        net_names[n] = name;
    // Scan each immutable source once per render, never cache by a mutable path.
    using Pads = decltype(scan_mod_pads(Sexpr{}));
    std::map<const PcbCheckFootprint *, Pads> scans;
    using Opticals = std::vector<PadOpticalInfo>;
    std::map<const PcbCheckFootprint *, Opticals> optical_scans;
    struct IndPadSpan {
        Box4 bound{};
        int face = 0;
        bool same_face = true;
    };
    std::map<std::string, std::vector<std::size_t>> net_insts;
    for (std::size_t inst_idx = 0; inst_idx < m.insts.size(); ++inst_idx) {
        std::set<std::string> seen_nets;
        for (const auto &[pad_name, net_pair] : m.insts[inst_idx].pad_nets) {
            const std::string &nname = net_pair.second;
            if (!nname.empty() && nname != thermal_ground_net() && seen_nets.insert(nname).second) {
                net_insts[nname].push_back(inst_idx);
            }
        }
    }
    std::vector<ViaObstacle> obstacles;
    for (std::size_t inst_idx = 0; inst_idx < m.insts.size(); ++inst_idx) {
        const auto &other = m.insts[inst_idx];
        if (!other.mod)
            throw PcbEmissionError(other.ref + ": unresolved thermal via obstacle");
        auto found = scans.find(other.mod.get());
        if (found == scans.end())
            found = scans.emplace(other.mod.get(), scan_mod_pads(other.mod->document)).first;
        auto opt_found = optical_scans.find(other.mod.get());
        if (opt_found == optical_scans.end())
            opt_found = optical_scans.emplace(other.mod.get(), scan_pad_optical_info(other.mod->document)).first;
        const bool fiducial_inst = (other.part_class.has_value() && *other.part_class == PartClass::fiducial) ||
                                   starts(other.ref, "FID");
        const bool inductor_inst = (other.part_class.has_value() && *other.part_class == PartClass::inductor) ||
                                   (other.ref.size() >= 2 && other.ref[0] == 'L' &&
                                    std::isdigit(static_cast<unsigned char>(other.ref[1])) != 0);
        const auto &mod_opt = opt_found->second;
        std::size_t pad_idx = 0;
        bool any_drilled = false;
        std::map<std::string, IndPadSpan> ind_smd_pads;
        std::vector<ViaObstacle> pads;
        std::vector<ViaObstacle> copper_pads;
        for (const auto &[name, x, y, rot, w, h, drill] : found->second) {
            const std::size_t idx = pad_idx++;
            auto [wx, wy] = world_turned_point(other.x, other.y, x, y, other.rotation, 4);
            auto [hx, hy] = pad_half_extent(w, h, other.rotation + rot);
            auto net = other.pad_nets.find(name);
            const std::string net_name = net == other.pad_nets.end() ? "" : net->second.second;
            const PadOpticalInfo info = idx < mod_opt.size() ? mod_opt[idx] : PadOpticalInfo{};
            const bool drilled = drill > 0.0 || info.drilled;
            if (drilled) any_drilled = true;
            if (inductor_inst && !drilled && (info.front_cu != info.back_cu)) {
                const Box4 pbox{wx - hx, wy - hy, wx + hx, wy + hy};
                const int face = info.front_cu ? 0 : 1;
                const auto [it, fresh] = ind_smd_pads.emplace(name, IndPadSpan{pbox, face, true});
                if (!fresh) {
                    it->second.bound = unite_box4(it->second.bound, pbox);
                    if (it->second.face != face) it->second.same_face = false;
                }
            }
            if (net_name.empty() && !drilled && (fiducial_inst || (info.is_circle && info.mask_margin > 0.0))) {
                const double optical = std::max(info.mask_margin, fiducial_optical_margin_mm.value);
                const double route_clear =
                    std::max(info.clearance, std::max(p.default_clearance, p.power_clearance)) + optical;
                const double extra = std::max(optical, route_clear - p.thermal_via_clear);
                hx += extra;
                hy += extra;
            } else if (net_name != thermal_ground_net() && info.clearance > p.thermal_via_clear) {
                const double extra = info.clearance - p.thermal_via_clear;
                hx += extra;
                hy += extra;
            }
            pads.push_back({wx, wy, hx, hy, net_name, drill, other.ref + "." + name});
            if (drilled || info.front_cu || info.back_cu || !info.has_layers) {
                copper_pads.push_back(pads.back());
            }
        }
        std::set<std::string> routed_nets;
        for (const auto &[pad_name, net_pair] : other.pad_nets) {
            const std::string &nname = net_pair.second;
            if (nname.empty() || nname == thermal_ground_net() || routed_nets.count(nname) != 0) continue;
            const auto peers_it = net_insts.find(nname);
            if (peers_it == net_insts.end()) continue;
            for (const std::size_t peer_idx : peers_it->second) {
                if (peer_idx == inst_idx) continue;
                const auto &peer = m.insts[peer_idx];
                if (std::hypot(peer.x - other.x, peer.y - other.y) > thermal_ic_exit_peer_sep_mm.value) {
                    routed_nets.insert(nname);
                    break;
                }
            }
        }
        const std::vector<ViaObstacle> escapes = escape_obstacles(copper_pads, p, routed_nets);
        obstacles.insert(obstacles.end(), pads.begin(), pads.end());
        obstacles.insert(obstacles.end(), escapes.begin(), escapes.end());
        if (inductor_inst && !any_drilled && ind_smd_pads.size() == 2) {
            const IndPadSpan &first_pad = ind_smd_pads.begin()->second;
            const IndPadSpan &second_pad = std::next(ind_smd_pads.begin())->second;
            if (first_pad.same_face && second_pad.same_face && first_pad.face == second_pad.face) {
                const Box4 total = unite_box4(first_pad.bound, second_pad.bound);
                const double span = std::max(total.x1 - total.x0, total.y1 - total.y0);
                const double gap_x =
                    std::max(second_pad.bound.x0 - first_pad.bound.x1, first_pad.bound.x0 - second_pad.bound.x1);
                const double gap_y =
                    std::max(second_pad.bound.y0 - first_pad.bound.y1, first_pad.bound.y0 - second_pad.bound.y1);
                const double inset = p.default_clearance / 2.0;
                std::optional<Box4> core;
                if (span >= inductor_keepout_min_span_mm.value) {
                    if (gap_x >= gap_y && gap_x >= inductor_keepout_min_gap_mm.value) {
                        const double x0 = std::min(first_pad.bound.x1, second_pad.bound.x1) + inset;
                        const double x1 = std::max(first_pad.bound.x0, second_pad.bound.x0) - inset;
                        const double y0 = std::min(first_pad.bound.y0, second_pad.bound.y0);
                        const double y1 = std::max(first_pad.bound.y1, second_pad.bound.y1);
                        if (x0 < x1 && y0 < y1) core = Box4{x0, y0, x1, y1};
                    } else if (gap_y >= inductor_keepout_min_gap_mm.value) {
                        const double x0 = std::min(first_pad.bound.x0, second_pad.bound.x0);
                        const double x1 = std::max(first_pad.bound.x1, second_pad.bound.x1);
                        const double y0 = std::min(first_pad.bound.y1, second_pad.bound.y1) + inset;
                        const double y1 = std::max(first_pad.bound.y0, second_pad.bound.y0) - inset;
                        if (x0 < x1 && y0 < y1) core = Box4{x0, y0, x1, y1};
                    }
                }
                if (core) {
                    const std::optional<Box4> fab_bound =
                        scan_fab_body_box(other.mod->document, other.x, other.y, other.rotation);
                    Box4 body = fab_bound ? unite_box4(*fab_bound, *core) : total;
                    if (m.board_w > 0.0 && m.board_h > 0.0) {
                        body.x0 = std::max(body.x0, m.origin_x);
                        body.y0 = std::max(body.y0, m.origin_y);
                        body.x1 = std::min(body.x1, m.origin_x + m.board_w);
                        body.y1 = std::min(body.y1, m.origin_y + m.board_h);
                    }
                    if (body.x0 < body.x1 && body.y0 < body.y1) {
                        obstacles.push_back({(body.x0 + body.x1) / 2.0, (body.y0 + body.y1) / 2.0,
                                             (body.x1 - body.x0) / 2.0, (body.y1 - body.y0) / 2.0,
                                             "", 0.0, "inductor_core_keepout_" + other.ref});
                    }
                }
            }
        }
    }
    for (const auto &c : m.copper)
        if (c.kind == "via") {
            auto [x, y] = round_xy(c.x, c.y, 4, counts);
            double radius = c.size / 2;
            obstacles.push_back({x, y, radius, radius, net_names[c.net], c.drill,
                "escape via @(" + fmt(c.x, 3, true) + "," + fmt(c.y, 3, true) + ")"});
        }
    return obstacles;
}
ViaSiteSpec thermal_rule(const PcbCheckModel &m, const PcbEmitPolicy &p) {
    return {m.origin_x, m.origin_y, m.board_w, m.board_h, p.thermal_via_edge,
            p.thermal_via_size, p.thermal_via_drill, p.thermal_via_clear,
            p.hole_samenet_pad, p.thermal_via_h2h, p.thermal_via_spacing};
}
bool has_thermal_subjects(const PcbCheckModel& m, const PcbEmitPolicy& p) {
    return std::any_of(m.insts.begin(), m.insts.end(), [&](const auto &i) {
        return thermal_field_for(p.thermal_copper, p.regulators, i.value) != nullptr;
    });
}
Points secondary_preferred_via_sites(const PcbFootprintInst &inst, const Points &primary,
                                     const Box4 &pour, const ViaSiteSpec &rule) {
    const double tol = thermal_site_dedup_tol_mm.value;
    const double vr = rule.via_size / 2.0;
    const double x_lo = pour.x0 + vr;
    const double x_hi = pour.x1 - vr;
    const double y_lo = pour.y0 + vr;
    const double y_hi = pour.y1 - vr;
    Points out;
    if (x_lo > x_hi + tol || y_lo > y_hi + tol) return out;
    layout::Nm bucket_nm = layout::nearest_nm(tol);
    if (bucket_nm <= 0) bucket_nm = 1;
    auto key_of = [&](double x, double y) -> std::pair<layout::Nm, layout::Nm> {
        const layout::Nm nx = layout::nearest_nm(x);
        const layout::Nm ny = layout::nearest_nm(y);
        const layout::Nm half = bucket_nm / 2;
        const layout::Nm kx = nx >= 0 ? (nx + half) / bucket_nm : -((-nx + half) / bucket_nm);
        const layout::Nm ky = ny >= 0 ? (ny + half) / bucket_nm : -((-ny + half) / bucket_nm);
        return {kx, ky};
    };
    std::set<std::pair<layout::Nm, layout::Nm>> seen;
    for (const auto &[px, py] : primary) seen.insert(key_of(px, py));
    std::optional<Box4> non_gnd_hull;
    std::optional<Box4> all_pads_hull;
    std::vector<Box4> gnd_ep_boxes;
    if (inst.mod) {
        for (const auto &[pname, px, py, prot, pw, ph, pdrill] : scan_mod_pads(inst.mod->document)) {
            const auto [hx, hy] = pad_half_extent(pw, ph, prot);
            const Box4 pbox{px - hx, py - hy, px + hx, py + hy};
            all_pads_hull = all_pads_hull ? unite_box4(*all_pads_hull, pbox) : pbox;
            const auto net_it = inst.pad_nets.find(pname);
            const bool is_gnd = net_it != inst.pad_nets.end() && net_it->second.second == thermal_ground_net();
            if (is_gnd) {
                if (pdrill <= 0.0 && hx >= vr - tol && hy >= vr - tol) gnd_ep_boxes.push_back(pbox);
            } else {
                non_gnd_hull = non_gnd_hull ? unite_box4(*non_gnd_hull, pbox) : pbox;
            }
        }
    }
    auto in_gnd_ep = [&](double lx, double ly) {
        for (const Box4 &ep : gnd_ep_boxes) {
            if (lx >= ep.x0 + vr - tol && lx <= ep.x1 - vr + tol &&
                ly >= ep.y0 + vr - tol && ly <= ep.y1 - vr + tol)
                return true;
        }
        return false;
    };
    auto eligible = [&](double lx, double ly) {
        if (lx < x_lo - tol || lx > x_hi + tol || ly < y_lo - tol || ly > y_hi + tol) return false;
        if (in_gnd_ep(lx, ly)) return true;
        if (non_gnd_hull && lx > non_gnd_hull->x0 + tol && lx < non_gnd_hull->x1 - tol &&
            ly > non_gnd_hull->y0 + tol && ly < non_gnd_hull->y1 - tol)
            return false;
        return true;
    };
    auto try_push = [&](double raw_x, double raw_y, Points &dst) {
        const double lx = std::clamp(raw_x, std::min(x_lo, x_hi), std::max(x_lo, x_hi));
        const double ly = std::clamp(raw_y, std::min(y_lo, y_hi), std::max(y_lo, y_hi));
        if (!eligible(raw_x, raw_y)) return;
        if (seen.insert(key_of(lx, ly)).second) dst.emplace_back(lx, ly);
    };
    Points seeds = primary;
    const double min_span = 2.0 * rule.via_spacing - tol;
    const double max_span = 2.0 * rule.via_spacing + rule.via_size + tol;
    for (std::size_t a = 0; a < primary.size(); ++a) {
        for (std::size_t b = a + 1; b < primary.size(); ++b) {
            const double ax = primary[a].first;
            const double ay = primary[a].second;
            const double bx = primary[b].first;
            const double by = primary[b].second;
            if (std::fabs(ax - bx) <= tol || std::fabs(ay - by) <= tol) {
                const double dist = std::hypot(ax - bx, ay - by);
                if (dist >= min_span && dist <= max_span) {
                    const double mx = (ax + bx) / 2.0;
                    const double my = (ay + by) / 2.0;
                    const std::size_t prev = out.size();
                    try_push(mx, my, out);
                    if (out.size() > prev) seeds.push_back(out.back());
                }
            }
        }
    }
    for (const auto &[sx, sy] : seeds) try_push(-sx, sy, out);
    for (const auto &[sx, sy] : seeds) try_push(-sx, -sy, out);
    for (const auto &[sx, sy] : seeds) try_push(sx, -sy, out);
    for (const auto &[sx, sy] : seeds) try_push(-sy, sx, out);
    for (const auto &[sx, sy] : seeds) try_push(sy, -sx, out);
    for (const auto &[sx, sy] : seeds) try_push(sy, sx, out);
    for (const auto &[sx, sy] : seeds) try_push(-sy, -sx, out);
    const double step = std::max(rule.via_spacing, vr);
    if (step > tol) {
        for (const Box4 &ep : gnd_ep_boxes) {
            const double cx = (ep.x0 + ep.x1) / 2.0;
            const double cy = (ep.y0 + ep.y1) / 2.0;
            const double rx = std::max(0.0, (ep.x1 - ep.x0) / 2.0 - vr);
            const double ry = std::max(0.0, (ep.y1 - ep.y0) / 2.0 - vr);
            Points ep_pts;
            for (double dx = 0.0; dx <= rx + tol; dx += step) {
                for (double dy = 0.0; dy <= ry + tol; dy += step) {
                    ep_pts.emplace_back(cx + dx, cy + dy);
                    if (dy > tol) ep_pts.emplace_back(cx + dx, cy - dy);
                    if (dx > tol) ep_pts.emplace_back(cx - dx, cy + dy);
                    if (dx > tol && dy > tol) ep_pts.emplace_back(cx - dx, cy - dy);
                }
            }
            std::stable_sort(ep_pts.begin(), ep_pts.end(), [&](const auto &u, const auto &v) {
                return std::hypot(u.first - cx, u.second - cy) < std::hypot(v.first - cx, v.second - cy);
            });
            for (const auto &[ex, ey] : ep_pts) try_push(ex, ey, out);
        }
        auto axis_coords = [&](double lo, double hi) {
            std::vector<double> vals;
            if (lo <= tol && hi >= -tol) vals.push_back(std::clamp(0.0, lo, hi));
            const double span = std::max(std::fabs(lo), std::fabs(hi));
            for (double d = step; d <= span + tol; d += step) {
                if (d >= lo - tol && d <= hi + tol) vals.push_back(std::clamp(d, lo, hi));
                if (-d >= lo - tol && -d <= hi + tol) vals.push_back(std::clamp(-d, lo, hi));
            }
            vals.push_back(lo);
            vals.push_back(hi);
            return vals;
        };
        const std::vector<double> xs = axis_coords(x_lo, x_hi);
        const std::vector<double> ys = axis_coords(y_lo, y_hi);
        const Box4 ref_box = all_pads_hull.value_or(Box4{0.0, 0.0, 0.0, 0.0});
        struct RingCand {
            double box_d = 0.0;
            double orig_d = 0.0;
            double abs_y = 0.0;
            double abs_x = 0.0;
            double x = 0.0;
            double y = 0.0;
        };
        std::vector<RingCand> ring;
        for (const double lx : xs) {
            for (const double ly : ys) {
                if (!eligible(lx, ly)) continue;
                ring.push_back({point_box_dist(lx, ly, ref_box), std::hypot(lx, ly),
                                std::fabs(ly), std::fabs(lx), lx, ly});
            }
        }
        std::stable_sort(ring.begin(), ring.end(), [](const RingCand &a, const RingCand &b) {
            return std::tie(a.box_d, a.orig_d, a.abs_y, a.abs_x, a.x, a.y) <
                   std::tie(b.box_d, b.orig_d, b.abs_y, b.abs_x, b.x, b.y);
        });
        for (const RingCand &rc : ring) try_push(rc.x, rc.y, out);
    }
    return out;
}
ThermalNodes thermal_nodes(const PcbModel &m, const PcbEmitPolicy &p, const Uid &uid,
                           PcbEmissionResult &result, QuantizationCounts* counts) {
    ThermalNodes out;
    auto g = m.net_numbers.find("GND");
    if (g == m.net_numbers.end() || !g->second || !has_thermal_subjects(m, p))
        return out;
    const auto obstacles = thermal_obstacles(m, p, counts);
    const auto rule = thermal_rule(m, p);
    std::set<std::string> subject_obstacle_labels;
    for (const auto &other : m.insts) {
        if (!other.mod || thermal_field_for(p.thermal_copper, p.regulators, other.value) == nullptr) continue;
        for (const auto &pad : scan_mod_pads(other.mod->document)) {
            const std::string lbl = other.ref + "." + std::get<0>(pad);
            subject_obstacle_labels.insert(lbl);
            subject_obstacle_labels.insert("escape of " + lbl);
            subject_obstacle_labels.insert("escape via seat of " + lbl);
        }
    }
    std::vector<Points> polygons;
    std::vector<std::string> layers;
    Points placed;
    for (const auto &i : m.insts) {
        auto found = thermal_copper_spec(p, i.value);
        if (!found)
            continue;
        auto spec = std::move(*found);
        if (spec.via_sites.empty())
            throw PcbEmissionError(i.ref + ": thermal copper requires preferred via sites");
        spec.pour = thermal_pour_local(spec.pour, i.mirror);
        if (i.mirror)
            for (auto &xy : spec.via_sites)
                xy.second = 0.0 - xy.second;
        if (i.side == "bottom")
            for (auto &l : spec.pour_layers) {
                if (l == "F.Cu")
                    l = "B.Cu";
                else if (l == "B.Cu")
                    l = "F.Cu";
                else
                    throw PcbEmissionError("unknown thermal copper layer: " + l);
            }
        auto corners = thermal_pour_corners(
            spec.pour, i.rotation, i.x, i.y,
            ground_plane_box(m.origin_x, m.origin_y, m.board_w, m.board_h, p.gnd_plane_edge_back));
        for (const auto &l : spec.pour_layers) {
            out.zones.push_back(emit_fill_zone(
                g->second, "GND", "thermal_pour_" + i.ref + "_" + l.substr(0, l.find('.')), l,
                corners, uid("thpour:" + i.ref + ":" + l), p.pour_clearance, true,
                p.zone_min_thickness));
            polygons.push_back(corners);
            layers.push_back(l);
        }
        auto selection = select_via_sites(i.x, i.y, i.rotation, spec.via_sites, spec.pour,
            spec.max_vias, p.thermal_lattice_pitch, false, rule, obstacles, placed, counts);
        if (selection.chosen.size() < spec.max_vias) {
            const bool external_blocked = std::any_of(
                selection.rejected.begin(), selection.rejected.end(), [&](const auto &rej) {
                    return rej.preferred && rej.blocker.kind == "obs" &&
                           subject_obstacle_labels.count(rej.blocker.label) == 0;
                });
            Points candidate_sites = spec.via_sites;
            if (external_blocked) {
                const Points ring = secondary_preferred_via_sites(i, spec.via_sites, spec.pour, rule);
                candidate_sites.insert(candidate_sites.end(), ring.begin(), ring.end());
            }
            selection = select_via_sites(i.x, i.y, i.rotation, candidate_sites, spec.pour,
                spec.max_vias, p.thermal_lattice_pitch, true, rule, obstacles, placed, counts);
        }
        const auto& chosen = selection.chosen;
        const auto n_lattice = selection.lattice_chosen;
        result.fallback_events.insert(result.fallback_events.end(), n_lattice, "thermal_via_lattice");
        std::map<std::string, int> vetoes;
        std::map<std::string, int> preferred_vetoes;
        for (const auto& rejection : selection.rejected) {
            const auto& hit = rejection.blocker;
            std::string label;
            if (hit.kind == "edge")
                label = "Edge.Cuts keep-back";
            else if (hit.kind == "thermal")
                label = "thermal via @(" + fmt(hit.x, 3, true) + "," + fmt(hit.y, 3, true) + ")";
            else
                label = hit.label + " [" + (hit.nname.empty() ? "no-net" : hit.nname) + "] @(" +
                        fmt(hit.x, 3, true) + "," + fmt(hit.y, 3, true) + ")";
            ++vetoes[label];
            if (rejection.preferred) ++preferred_vetoes[label];
        }
        if (n_lattice) {
            std::string preferred_blockers;
            for(const auto& [label,count]:preferred_vetoes) {
                if(!preferred_blockers.empty())preferred_blockers+="; ";
                preferred_blockers+=label+" x"+std::to_string(count);
            }
            result.diagnostics.push_back(
                "THERMAL VIA LATTICE: " + i.ref + " (" + i.value + ") seated " +
                std::to_string(n_lattice) + "/" + std::to_string(chosen.size()) +
                " via(s) from the exhaustive lattice — curated preferred site(s) blocked "
                "(registered fallback; alternative to authored preferred via geometry). Preferred-site blockers: "+preferred_blockers);
        }
        const ThermalPourNeed *need = nullptr;
        for (const auto &n : p.thermal_credit_needs)
            if (starts(i.value, n.value_prefix) &&
                (!need ||
                 std::tie(n.min_vias, n.radius_mm) > std::tie(need->min_vias, need->radius_mm)))
                need = &n;
        if (need) {
            int count = count_within_reach(i.x, i.y, chosen, need->radius_mm);
            if (count < need->min_vias) {
                std::vector<std::pair<std::string, int>> top(vetoes.begin(), vetoes.end());
                std::stable_sort(top.begin(), top.end(),
                                 [](const auto &a, const auto &b) { return a.second > b.second; });
                std::string blockers;
                for (std::size_t n = 0; n < std::min<std::size_t>(4, top.size()); ++n) {
                    if (n)
                        blockers += "; ";
                    blockers += top[n].first + " x" + std::to_string(top[n].second);
                }
                result.diagnostics.push_back(
                    "THERMAL VIA SHORTFALL: " + i.ref + " (" + i.value + ") at (" +
                    fmt(i.x, 3, true) + "," + fmt(i.y, 3, true) + ") rot " + fmt(i.rotation) +
                    " seated " + std::to_string(count) + "/" + std::to_string(need->min_vias) +
                    " GND vias within " + fmt(need->radius_mm) + " mm; " +
                    std::to_string(selection.preferred_examined + selection.lattice_examined) +
                    " candidate seats searched (curated + lattice), every other one blocked. Worst "
                    "blockers: " +
                    blockers +
                    ". MOVE those parts (or this one): the thermal gate WITHHOLDS the pour credit "
                    "on a short field.");
            }
        }
        placed.insert(placed.end(), chosen.begin(), chosen.end());
        for (std::size_t n = 0; n < chosen.size(); ++n)
            out.vias.push_back(emit_via(chosen[n].first, chosen[n].second, p.thermal_via_size,
                                        p.thermal_via_drill, g->second,
                                        uid("thvia:" + i.ref + ":" + std::to_string(n)), false));
    }
    std::map<std::string, std::vector<std::size_t>> groups;
    for (std::size_t n = 0; n < layers.size(); ++n)
        groups[layers[n]].push_back(n);
    for (const auto &[_, indices] : groups) {
        std::vector<Points> shapes;
        for (auto n : indices)
            shapes.push_back(polygons[n]);
        auto ranks = stagger_overlap_ranks(shapes);
        for (std::size_t k = 0; k < indices.size(); ++k)
            if (ranks[k]) {
                auto &zone = std::get<SexprList>(out.zones[indices[k]].v);
                auto hatch = std::find_if(zone.begin(), zone.end(),
                                          [](const auto &n) { return tag(n, "hatch"); });
                zone.insert(hatch + 1, node("priority", {num(ranks[k])}));
            }
    }
    return out;
}
} // namespace schgen::pcb_emission

namespace schgen {
const char* thermal_ground_net() { return "GND"; }
std::vector<PreferredThermalField> plan_preferred_thermal_vias(
    const PcbCheckModel& m, const PcbEmitPolicy& p, QuantizationCounts* counts) {
    using namespace pcb_emission;
    std::vector<PreferredThermalField> result;
    if (!has_thermal_subjects(m,p)) return result;
    const auto ground = m.net_numbers.find("GND");
    if (ground == m.net_numbers.end() || !ground->second)
        throw PcbEmissionError("thermal planning requires a resolved GND net");
    const auto obstacles = thermal_obstacles(m,p,counts);
    const auto rule = thermal_rule(m,p);
    Points occupied;
    for (const auto& i : m.insts) {
        auto found = thermal_copper_spec(p,i.value);
        if (!found) continue;
        auto spec = std::move(*found);
        if (spec.via_sites.empty()) throw PcbEmissionError(i.ref+": thermal copper requires preferred via sites");
        if (i.mirror) {
            for (auto& xy : spec.via_sites) xy.second = -xy.second;
            spec.pour = {spec.pour.x0,-spec.pour.y1,spec.pour.x1,-spec.pour.y0};
        }
        auto sites = select_via_sites(i.x,i.y,i.rotation,spec.via_sites,spec.pour,
            spec.max_vias,p.thermal_lattice_pitch,false,rule,obstacles,occupied,counts);
        occupied.insert(occupied.end(),sites.chosen.begin(),sites.chosen.end());
        result.push_back({i.ref,spec.max_vias,std::move(sites)});
    }
    return result;
}
std::vector<ThermalPadMove> thermal_pad_move_candidates(
    const PcbCheckModel& model, const PcbEmitPolicy& policy,
    const std::vector<PreferredThermalField>& fields, QuantizationCounts* counts) {
    if (std::none_of(fields.begin(),fields.end(),[](const auto& field) {
            return field.sites.chosen.size()<field.requested;
        })) return {};
    const auto obstacles=pcb_emission::thermal_obstacles(model,policy,counts);
    const auto rule=pcb_emission::thermal_rule(model,policy);
    std::map<std::string,std::set<std::string>> owners;
    for (const auto& part : model.insts)
        for (const auto& pad : scan_mod_pads(part.mod->document))
            owners[part.ref+"."+std::get<0>(pad)].insert(part.ref);
    std::set<std::tuple<std::string,double,double>> seen;
    std::vector<ThermalPadMove> result;
    std::vector<ThermalPadMove> subject_moves;
    std::set<std::tuple<std::string,double,double>> subject_seen;
    for (const auto& field : fields) {
        if (field.sites.chosen.size()>=field.requested) continue;
        for (const auto& rejected : field.sites.rejected) {
            if (!rejected.preferred || rejected.blocker.kind!="obs") continue;
            const auto found=owners.find(rejected.blocker.label);
            if (found==owners.end() || found->second.size()!=1) continue;
            const auto& ref=*found->second.begin();
            if (ref==field.ref) continue; // Moving the subject also moves its sites.
            for (const auto& obstacle : obstacles) {
                if (obstacle.label!=rejected.blocker.label) continue;
                for (const auto& [x,y] : via_obstacle_axis_exits(
                        rejected.candidate.first,rejected.candidate.second,rule,obstacle)) {
                    const double dx=x-obstacle.cx, dy=y-obstacle.cy;
                    if (seen.emplace(ref,dx,dy).second) result.push_back({ref,dx,dy});
                    // Equivalent relative displacement with the obstacle held
                    // still. The caller must move the subject's complete group
                    // when required and recheck all fields and hardware gates.
                    if (subject_seen.emplace(field.ref,-dx,-dy).second)
                        subject_moves.push_back({field.ref,-dx,-dy});
                }
            }
        }
    }
    std::stable_sort(result.begin(),result.end(),[](const auto& a,const auto& b) {
        return std::hypot(a.dx,a.dy)<std::hypot(b.dx,b.dy);
    });
    std::stable_sort(subject_moves.begin(),subject_moves.end(),[](const auto& a,const auto& b) {
        return std::hypot(a.dx,a.dy)<std::hypot(b.dx,b.dy);
    });
    for(const auto& move:subject_moves)
        if(seen.emplace(move.ref,move.dx,move.dy).second)result.push_back(move);
    return result;
}
bool preserves_preferred_thermal_vias(const std::vector<PreferredThermalField>& before,
                                      const std::vector<PreferredThermalField>& after) {
    if (before.size()!=after.size()) return false;
    std::map<std::string,const PreferredThermalField*> prior;
    for (const auto& field : before)
        if (!prior.emplace(field.ref,&field).second) return false;
    for (const auto& field : after) {
        const auto old = prior.find(field.ref);
        if (old==prior.end() || field.requested!=old->second->requested ||
            field.sites.chosen.size()<old->second->sites.chosen.size()) return false;
        prior.erase(old);
    }
    return prior.empty();
}
}
