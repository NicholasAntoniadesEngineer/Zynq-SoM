#include "floorplan_internal.hpp"
#include "schgen/layout_kernel.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <string_view>

namespace schgen::floorplan_detail {
namespace {
constexpr NamedConstant bga_min_pads{
    "bga_min_pads", 16, "pads", "physical",
    "minimum single-layer surface-mount pad count for a two-dimensional array footprint"};
constexpr NamedConstant bga_max_pitch_mm{
    "bga_max_pitch_mm", 0.85, "mm", "physical",
    "maximum modal nearest-neighbor pad pitch identifying fine-pitch array footprints requiring opposite-face via-shadow clearance"};
constexpr NamedConstant bga_max_interior_pad_mm{
    "bga_max_interior_pad_mm", 1.0, "mm", "physical",
    "maximum pad span for an interior array pad distinguishing array balls from large thermal pads"};
constexpr NamedConstant bga_min_interior_names{
    "bga_min_interior_names", 4, "pads", "physical",
    "minimum distinct interior pad names inside the outer perimeter ring confirming a two-dimensional array"};
constexpr NamedConstant bga_perimeter_inset_factor{
    "bga_perimeter_inset_factor", 0.5, "ratio", "physical",
    "fraction of modal pad pitch inset from outer pad-center bounds defining the interior array ring"};
constexpr NamedConstant bga_pitch_cluster_tol_mm{
    "bga_pitch_cluster_tol_mm", 0.02, "mm", "policy",
    "distance tolerance grouping nearest-neighbor pad pitches when finding the modal array pitch"};
constexpr NamedConstant bga_coincident_pad_eps_mm{
    "bga_coincident_pad_eps_mm", 1e-6, "mm", "policy",
    "minimum center separation ignoring coincident duplicate pads during nearest-neighbor pitch scan"};
constexpr NamedConstant bga_shadow_margin_mm{
    "bga_shadow_margin_mm", 0.24, "mm", "physical",
    "radial via-shadow margin grown around an array pad hull to keep opposite-face multi-pin pads clear of escape vias"};
constexpr NamedConstant bga_shadow_multipin_min{
    "bga_shadow_multipin_min", 8, "pins", "policy",
    "minimum pin count of an opposite-face part excluded from sitting under an array via shadow while allowing two-pin passives"};
[[maybe_unused]] constexpr std::array floorplan_geometry_local_registry{
    bga_min_pads, bga_max_pitch_mm, bga_max_interior_pad_mm, bga_min_interior_names,
    bga_perimeter_inset_factor, bga_pitch_cluster_tol_mm, bga_coincident_pad_eps_mm,
    bga_shadow_margin_mm, bga_shadow_multipin_min};

struct SmdPadCoord {
    std::string_view name;
    double cx = 0.0;
    double cy = 0.0;
    double span = 0.0;
};

double modal_smd_pitch_mm(std::vector<SmdPadCoord>& pads) {
    std::sort(pads.begin(), pads.end(), [](const SmdPadCoord& a, const SmdPadCoord& b) {
        return a.cx != b.cx ? a.cx < b.cx : a.cy < b.cy;
    });
    const double eps = bga_coincident_pad_eps_mm.value;
    const double eps2 = eps * eps;
    std::vector<double> dists;
    dists.reserve(pads.size());
    for (std::size_t i = 0; i < pads.size(); ++i) {
        double best2 = std::numeric_limits<double>::infinity();
        for (std::size_t j = i + 1; j < pads.size(); ++j) {
            const double dx = pads[j].cx - pads[i].cx;
            if (dx * dx >= best2) break;
            const double dy = pads[j].cy - pads[i].cy;
            const double d2 = dx * dx + dy * dy;
            if (d2 > eps2 && d2 < best2) best2 = d2;
        }
        for (std::size_t j = i; j > 0; --j) {
            const double dx = pads[i].cx - pads[j - 1].cx;
            if (dx * dx >= best2) break;
            const double dy = pads[i].cy - pads[j - 1].cy;
            const double d2 = dx * dx + dy * dy;
            if (d2 > eps2 && d2 < best2) best2 = d2;
        }
        if (std::isfinite(best2)) dists.push_back(std::sqrt(best2));
    }
    if (dists.empty()) return 0.0;
    std::sort(dists.begin(), dists.end());
    const double tol = bga_pitch_cluster_tol_mm.value;
    std::size_t best_start = 0, best_len = 0, left = 0;
    for (std::size_t right = 0; right < dists.size(); ++right) {
        while (dists[right] - dists[left] > tol) ++left;
        const std::size_t len = right - left + 1;
        if (len > best_len) {
            best_len = len;
            best_start = left;
        }
    }
    return dists[best_start + best_len / 2];
}

bool is_true_2d_bga(const CachedFootprint& fp) {
    if (fp.has_thru) return false;
    std::vector<SmdPadCoord> pads;
    pads.reserve(fp.pads.size());
    for (const auto& [name, type, x, y, angle, w, h] : fp.pads) {
        (void)angle;
        if (type != "smd" || name.empty()) continue;
        pads.push_back({name, x, y, std::max(w, h)});
    }
    if (static_cast<double>(pads.size()) < bga_min_pads.value) return false;
    double x0 = pads.front().cx, x1 = x0, y0 = pads.front().cy, y1 = y0;
    for (const auto& p : pads) {
        x0 = std::min(x0, p.cx);
        x1 = std::max(x1, p.cx);
        y0 = std::min(y0, p.cy);
        y1 = std::max(y1, p.cy);
    }
    std::size_t raw_interior = 0;
    for (const auto& p : pads) {
        if (p.span <= bga_max_interior_pad_mm.value && p.cx > x0 && p.cx < x1 && p.cy > y0 && p.cy < y1)
            ++raw_interior;
    }
    if (static_cast<double>(raw_interior) < bga_min_interior_names.value) return false;
    const double pitch = modal_smd_pitch_mm(pads);
    if (pitch <= bga_coincident_pad_eps_mm.value || pitch > bga_max_pitch_mm.value) return false;
    const double inset = bga_perimeter_inset_factor.value * pitch;
    std::vector<std::string_view> interior_names;
    for (const auto& p : pads) {
        if (p.span <= bga_max_interior_pad_mm.value &&
            p.cx > x0 + inset && p.cx < x1 - inset && p.cy > y0 + inset && p.cy < y1 - inset)
            interior_names.push_back(p.name);
    }
    std::sort(interior_names.begin(), interior_names.end());
    interior_names.erase(std::unique(interior_names.begin(), interior_names.end()), interior_names.end());
    return static_cast<double>(interior_names.size()) >= bga_min_interior_names.value;
}

double rotation(double value) {
    const double r = std::fmod(value, 360.0);
    return r < 0 ? r + 360 : r;
}
template<class Map> const typename Map::mapped_type& get(const Map& map, const typename Map::key_type& key) {
    const auto it = map.find(key);
    static const typename Map::mapped_type empty{};
    return it == map.end() ? empty : it->second;
}
bool tagged(const SexprList& node, const std::string& tag) {
    return !node.empty() && std::holds_alternative<Sexpr::Sym>(node.front().v) &&
        std::get<Sexpr::Sym>(node.front().v).name == tag;
}
}  // namespace

Engine::Engine(const FloorplanInput& input) : in(input) {
    if (in.experiment) validate_floorplan_experiment(*in.experiment);
    if(in.experiment)for(const auto& sheet:in.experiment->require_bottom_sheets) {
        const auto found=in.geometry.shapes.find(sheet);
        if(!in.compact_search||sheet.empty()||found==in.geometry.shapes.end()||
           std::none_of(found->second.begin(),found->second.end(),[](const auto& shape){return shape.side=="bottom";}))
            throw FloorplanError("required bottom sheet has no offered bottom shape: "+sheet);
    }
    if(in.experiment&&in.experiment->reseat_pose_limits&&!in.compact_search)
        throw FloorplanError("pose retry requires compact search");
    if(in.experiment&&in.experiment->shape_choice_replays&&!in.compact_search)
        throw FloorplanError("shape-choice replay requires compact search");
    if(in.experiment&&in.experiment->owned_shape_catalogued)
        for(const auto& [sheet,shapes]:in.geometry.shapes)for(std::size_t i=0;i<shapes.size();++i){
            if(!shapes[i].tag.empty())
                in.experiment->owned_shape_catalogued(sheet,static_cast<int>(i),shapes[i].tag);
        }
    if(in.experiment&&!in.experiment->owned_shape_tags.empty()) {
        if(!in.compact_search)throw FloorplanError("owned shape selection requires compact search");
        for(const auto& [sheet,tag]:in.experiment->owned_shape_tags) {
            const auto found=in.geometry.shapes.find(sheet);
            int selected=-1;
            if(sheet.empty()||tag.empty()||found==in.geometry.shapes.end())
                throw FloorplanError("owned shape selection: unknown sheet or empty tag");
            for(std::size_t i=0;i<found->second.size();++i)if(found->second[i].tag==tag){
                if(selected!=-1)throw FloorplanError("owned shape selection: ambiguous tag for "+sheet);
                selected=static_cast<int>(i);
            }
            const auto q=in.owned_shape_quality.find({sheet,selected});
            if(selected<0||q==in.owned_shape_quality.end()||!owned_shape_quality_comparable(q->second,q->second))
                throw FloorplanError("owned shape selection: unknown or unmeasured tag for "+sheet);
            owned_shape_choices.emplace(sheet,selected);
        }
    }
    if(in.experiment&&!in.experiment->offered_shape_tags.empty()) {
        if(!in.compact_search)throw FloorplanError("offered shape selection requires compact search");
        for(const auto& [sheet,tag]:in.experiment->offered_shape_tags) {
            if(in.experiment->owned_shape_tags.count(sheet))
                throw FloorplanError("offered and owned shape selections overlap: "+sheet);
            const auto found=in.geometry.shapes.find(sheet);
            if(sheet.empty()||tag.empty()||found==in.geometry.shapes.end())
                throw FloorplanError("offered shape selection: unknown sheet or empty tag");
            int selected=-1;
            for(std::size_t i=0;i<found->second.size();++i)if(found->second[i].tag==tag){
                if(selected!=-1)throw FloorplanError("offered shape selection: ambiguous tag for "+sheet);
                selected=static_cast<int>(i);
            }
            if(selected<0)throw FloorplanError("offered shape selection: unknown tag for "+sheet);
            if(in.experiment->require_bottom_sheets.count(sheet)&&found->second[selected].side!="bottom")
                throw FloorplanError("offered shape selection contradicts required bottom face: "+sheet);
            // Reuse the same enforced index restrictions in initial seating,
            // ordering, displaced/incoming retries and paired recovery.
            owned_shape_choices.emplace(sheet,selected);
        }
    }
    if(in.experiment&&in.experiment->multiscale_outline&&in.spec&&in.spec->outline)
        throw FloorplanError("multiscale outline search conflicts with a fixed outline");
    if(in.experiment&&in.experiment->initial_outline&&in.spec&&in.spec->outline)
        throw FloorplanError("experiment: initial outline requires automatic sizing, not a fixed outline");
    plan.som = in.som;
    plan.som_source = in.som_source;
    plan.accounting = in.accounting;
    offset = in.module_offset.value_or(FloorplanPoint{in.project.module_offset[0], in.project.module_offset[1]});
    if (!std::isfinite(in.som.w) || !std::isfinite(in.som.h) || in.som.w <= 0 || in.som.h <= 0)
        throw FloorplanError("floorplan: SoM dimensions must be finite and > 0");
    for (double v : {offset.first, offset.second, in.origin.first, in.origin.second, in.cross_budget_k, in.place_clear})
        if (!std::isfinite(v)) throw FloorplanError("floorplan: non-finite configuration value");
    if (in.cross_budget_k <= 0 || in.place_clear < 0) throw FloorplanError("floorplan: invalid cross budget/placement clearance");
    if (in.spec && in.spec->outline) {
        const auto [w,h]=*in.spec->outline;
        if (!std::isfinite(w) || !std::isfinite(h) || w<=0 || h<=0)
            throw FloorplanSpecError("floorplan: fixed outline dimensions must be finite and > 0");
    }
    auto finite_point=[](FloorplanPoint p,const std::string& where) {
        if (!std::isfinite(p.first) || !std::isfinite(p.second))
            throw FloorplanError("floorplan: non-finite geometry at "+where);
    };
    auto finite_offsets=[&](const FloorplanOffsets& rows,const std::string& where) {
        for (const auto& [ref,p]:rows) finite_point(p,where+"/"+ref);
    };
    auto finite_rotations=[](const FloorplanRotations& rows) {
        for (const auto& [ref,r]:rows) if (!std::isfinite(r))
            throw FloorplanError("floorplan: non-finite rotation for "+ref);
    };
    for (const auto& j:in.som.js) {
        for(double v:{j.pcb_x,j.pcb_y,j.rot,j.x,j.y,j.w,j.h})
            if(!std::isfinite(v))throw FloorplanError("floorplan: non-finite SoM connector "+j.ref);
        if(j.w<0 || j.h<0)throw FloorplanError("floorplan: negative SoM connector size "+j.ref);
    }
    for (const auto* rows:{&in.geometry.top_off,&in.geometry.bot_off})
        for(const auto& [name,offsets]:*rows)finite_offsets(offsets,name);
    finite_rotations(in.geometry.conn_rot);finite_rotations(in.geometry.zone_extra_rot);
    for(const auto& [ref,b]:in.geometry.bbox_of) {
        finite_point({b.x0,b.y0},ref);finite_point({b.x1,b.y1},ref);
        if(b.x0>b.x1 || b.y0>b.y1)throw FloorplanError("floorplan: inverted courtyard for "+ref);
    }
    for (const auto& sheet : in.sheets) {
        if (!sheets.emplace(sheet.name, &sheet).second) throw FloorplanError("floorplan: duplicate subsystem " + repr(sheet.name));
        (void)sheet_role(in.roles, sheet.name);
    }
    module_sheet_of = module_sheets_by_connector(in.roles);
    for (const auto& [key, fp] : in.footprints) {
        CachedFootprint cached;
        cached.bbox = footprint_bbox(fp.document, 3);
        cached.pads = scan_pad_nodes(fp.document);
        if (!std::holds_alternative<SexprList>(fp.document.v))
            throw FloorplanError("floorplan: footprint " + repr(key) + " is not a document");
        // Match the legacy pad-name count (including duplicate numbered pads),
        // independently from geometric pads, which require an (at ...) node.
        for (const auto& node : std::get<SexprList>(fp.document.v)) {
            if (!std::holds_alternative<SexprList>(node.v)) continue;
            const auto& row = std::get<SexprList>(node.v);
            if (!tagged(row, "pad")) continue;
            if (row.size() > 1 && std::holds_alternative<std::string>(row[1].v) &&
                !std::get<std::string>(row[1].v).empty()) ++cached.pins;
            if (row.size() > 2 && std::holds_alternative<Sexpr::Sym>(row[2].v)) {
                const auto& type = std::get<Sexpr::Sym>(row[2].v).name;
                cached.has_thru |= type == "thru_hole" || type == "np_thru_hole";
            }
        }
        cached.is_bga = is_true_2d_bga(cached);
        footprint_cache.emplace(key, std::move(cached));
    }
    for (const auto& [ref, key] : in.geometry.resolvable) {
        (void)ref; (void)footprint(key);
    }
    for (const auto& [name, shapes] : in.geometry.shapes) {
        for (const auto& shape : shapes) {
            if (!std::isfinite(shape.w) || !std::isfinite(shape.h) || shape.w < 0 || shape.h < 0)
                throw FloorplanError("floorplan: invalid shape dimensions for " + repr(name));
            if (shape.side != "top" && shape.side != "bottom") throw FloorplanError("floorplan: invalid shape side for " + repr(name));
            finite_offsets(shape.top_off,name);finite_offsets(shape.bot_off,name);finite_rotations(shape.extra_rot);
            for (const auto& [ref, key] : shape.mirror) { (void)ref; (void)footprint(key); }
        }
    }
}
std::vector<FloorplanBlock*> Engine::blocks() {
    std::vector<FloorplanBlock*> out;
    for (auto& b : plan.edge_blocks) out.push_back(&b);
    for (auto& b : plan.interior_blocks) out.push_back(&b);
    return out;
}
const CachedFootprint& Engine::footprint(const std::string& key) const {
    auto it = footprint_cache.find(key);
    if (it == footprint_cache.end()) throw FloorplanError("floorplan: missing resolved footprint " + repr(key));
    return it->second;
}
std::optional<std::string> Engine::resolved(const CircuitPartIr& part) const {
    const auto it = in.footprint_of.find(part.footprint);
    if (it == in.footprint_of.end()) return std::nullopt;
    (void)footprint(it->second);
    return it->second;
}
FloorplanPoint Engine::part_dims(const std::string& fp) const {
    const auto colon = fp.find(':');
    const auto lib = fp.substr(0, colon);
    const auto dim = in.courtyard_dims.find(lib);
    if (!lib.empty() && dim != in.courtyard_dims.end()) return dim->second;
    static const std::vector<std::tuple<std::string, double, double>> fixed = {
        {"MountingHole_3.2mm_M3_Pad",6.4,6.4}, {"TestPoint_Pad_D1.5mm",1.5,1.5},
        {"TSOT-23-6",2.9,2.8}, {"SOT-23-5",2.9,2.8}, {"SOT-23",2.9,2.4},
        {"D_SMA",4.3,2.6}, {"D_SMB",5.4,3.6}};
    return part_dims_from_name(colon == std::string::npos ? "" : fp.substr(colon + 1), fixed, 1.6, .8);
}
double Engine::sheet_area(const CircuitSheetIr& sheet, double factor) const {
    double total = 0;
    for (const auto& part : sheet.parts) {
        const auto wh = part_dims(part.footprint);
        const double a = wh.first * wh.second;
        total += a >= 40 ? a : a * factor;
    }
    return total;
}
std::vector<const CircuitPartIr*> Engine::zone_parts(const CircuitSheetIr& sheet) const {
    std::vector<const CircuitPartIr*> out;
    const auto& role = sheet_role(in.roles, sheet.name);
    if (role.region == SheetRegion::under_module) return out;
    for (const auto& part : sheet.parts)
        if (part.ref != role.module_connector) out.push_back(&part);
    return out;
}
std::vector<Box4> Engine::pad_boxes(const std::string& key, double rot, bool thru_only) const {
    std::vector<std::tuple<std::string, double, double, double, double, double>> rows;
    for (const auto& [name, type, x, y, angle, w, h] : footprint(key).pads) {
        (void)name;
        if (!thru_only || type == "thru_hole" || type == "np_thru_hole") rows.emplace_back(type, x, y, angle, w, h);
    }
    std::vector<Box4> boxes;
    for (const auto& [type, x0, y0, x1, y1] : pad_boxes_local(rows, rot)) {
        (void)type; boxes.push_back({x0,y0,x1,y1});
    }
    return boxes;
}

std::pair<Halo, Halo> Engine::fanout(const FloorplanZoneShape& shape) {
    auto rotations = in.geometry.conn_rot;
    // Every shape must match emitted members and occupancy children. A base
    // shape is not permission to replace the connector rotation with extra.
    for (const auto& [ref, extra] : shape.extra_rot)
        rotations[ref] = rotation(rotations[ref] + extra);
    std::vector<std::tuple<double,double,double,double,double,double,double,int>> rows;
    for (const auto* offsets : {&shape.top_off, &shape.bot_off}) {
        for (const auto& [ref, offset_xy] : *offsets) {
            auto key = get(in.geometry.resolvable, ref);
            std::optional<Box4> box;
            if (in.geometry.bbox_of.count(ref)) box = in.geometry.bbox_of.at(ref);
            if (shape.mirror.count(ref)) { key = shape.mirror.at(ref); box = footprint(key).bbox; }
            if (key.empty() || !box) continue;
            if (std::filesystem::path(in.footprints.at(key).source).stem().string().find("Fiducial") != std::string::npos || is_testpoint_ref(ref)) continue;
            rows.emplace_back(offset_xy.first, offset_xy.second, box->x0, box->y0, box->x1, box->y1,
                              get(rotations, ref), footprint(key).pins);
        }
    }
    return zone_fanout_reach(shape.w, shape.h,
        zone_fanout_members_rows_accounted(rows, min_subject_pins, {{2,.20},{8,1.50}},2.0,
            &plan.accounting.quantization_engagements), min_subject_pins, &plan.accounting.quantization_engagements);
}
std::vector<Comp> Engine::zone_components(const FloorplanZoneShape& shape, bool pad_punch, QuantizationCounts* counts, bool primary_components) const {
    auto rotations = in.geometry.conn_rot;
    for (const auto& [r, extra] : shape.extra_rot) rotations[r] = rotation(rotations[r] + extra);
    auto courtyard = [&](const std::string& r, FloorplanPoint xy) -> std::optional<Box4> {
        std::optional<Box4> box;
        if (shape.mirror.count(r)) box = footprint(shape.mirror.at(r)).bbox;
        else if (in.geometry.bbox_of.count(r)) box = in.geometry.bbox_of.at(r);
        if (box) return offset_turned_box(*box, get(rotations, r), xy.first, xy.second);
        return std::nullopt;
    };
    std::vector<Box4> minor, punches;
    for (const auto& [r, xy] : shape.bot_off) if (auto box = courtyard(r, xy)) minor.push_back(*box);
    for (const auto* offsets : {&shape.top_off, &shape.bot_off}) {
        for (const auto& [r, xy] : *offsets) {
            auto key = get(shape.mirror, r);
            if (key.empty()) key = get(in.geometry.resolvable, r);
            if (key.empty() || !footprint(key).has_thru) continue;
            if (!pad_punch) {
                if (auto box = courtyard(r, xy)) punches.push_back(*box);
            } else {
                const auto boxes = pad_boxes(key, get(rotations, r), true);
                if (boxes.empty()) throw FloorplanError("floorplan: " + r + " (" + key + ") declares through-hole pads but the pad kernel found none — the punch set would silently lose the geometry that pierces both copper faces");
                const auto shifted = offset_boxes(boxes, xy.first, xy.second);
                punches.insert(punches.end(), shifted.begin(), shifted.end());
            }
        }
    }
    const int minor_mask=shape.side=="bottom"?occ_top:occ_bottom;
    if(primary_components||(in.compact_search&&in.experiment&&in.experiment->granular_minor_occupancy)) {
        std::vector<Comp> children;
        for(const auto* offsets:{&shape.top_off,&shape.bot_off}) {
        if(offsets==&shape.top_off&&!primary_components)continue;
        for(const auto& [ref,xy]:*offsets)if(const auto box=courtyard(ref,xy)) {
            const int mask=offsets==&shape.top_off?side_mask(shape.side):minor_mask;
            auto one=zone_components_assemble({*box},{},mask,occ_punch,counts);
            auto& child=one.front();
            auto key=get(shape.mirror,ref);
            if(key.empty())key=get(in.geometry.resolvable,ref);
            if(!key.empty()&&!is_testpoint_ref(ref)&&
               std::filesystem::path(in.footprints.at(key).source).stem().string().find("Fiducial")==std::string::npos) {
                const auto members=zone_fanout_members_rows_accounted(
                    {{box->x0-child.dx,box->y0-child.dy,0,0,box->x1-box->x0,box->y1-box->y0,0,footprint(key).pins}},
                    min_subject_pins,{{2,.20},{8,1.50}},2.0,counts);
                std::tie(child.reach,child.inset)=zone_fanout_reach(child.w,child.h,members,min_subject_pins,counts);
            }
            children.push_back(child);
        }
        else if(primary_components)throw FloorplanError("component reservation has no courtyard: "+ref);
        }
        // Through-hole occupancy still pierces both faces, independently of
        // how the opposite-face courtyard reservations are partitioned.
        auto through=zone_components_assemble({},punches,minor_mask,occ_punch,counts);
        children.insert(children.end(),through.begin(),through.end());
        return children;
    }
    auto children=zone_components_assemble(minor, punches, minor_mask, occ_punch, counts);
    if (!minor.empty()) {
        // The first assembled child is the minority-face courtyard union.
        // Its halo must be measured in that rectangle's frame, not attached
        // solely to the opposite-face primary body. Rotations/mirroring are
        // already resolved by courtyard(); no pre-rotation halo is copied.
        auto& child=children.front();
        std::vector<std::tuple<double,double,double,double,double,double,double,int>> rows;
        for (const auto& [r,xy]:shape.bot_off) {
            auto key=get(shape.mirror,r);
            if (key.empty()) key=get(in.geometry.resolvable,r);
            if (key.empty() || is_testpoint_ref(r) ||
                std::filesystem::path(in.footprints.at(key).source).stem().string().find("Fiducial")!=std::string::npos) continue;
            if (const auto box=courtyard(r,xy))
                rows.emplace_back(box->x0-child.dx,box->y0-child.dy,0,0,
                    box->x1-box->x0,box->y1-box->y0,0,footprint(key).pins);
        }
        const auto members=zone_fanout_members_rows_accounted(rows,min_subject_pins,
            {{2,.20},{8,1.50}},2.0,counts);
        std::tie(child.reach,child.inset)=zone_fanout_reach(child.w,child.h,members,min_subject_pins,counts);
    }
    return children;
}

void Engine::prepare_geometry() {
    const auto& zg = in.geometry;
    component_shapes.clear();
    zbox = zg.zone_box;
    for (const auto& [name, wh] : zbox)
        if (!std::isfinite(wh.first) || !std::isfinite(wh.second) || wh.first < 0 || wh.second < 0)
            throw FloorplanError("floorplan: invalid zone dimensions for " + repr(name));
    for (auto* b : blocks()) {
        if (!zbox.count(b->name)) {
            const double root = std::sqrt(sheet_area(*sheets.at(b->name), board_decision_policy::floorplan::small_part_routing_factor));
            zbox[b->name] = {quantize("placeholder_zone_half_mm", std::max(12.0,root)),
                             quantize("placeholder_zone_half_mm", std::max(8.0,root))};
        }
        FloorplanZoneShape base;
        base.w = zbox.at(b->name).first; base.h = zbox.at(b->name).second;
        base.top_off = get(zg.top_off, b->name); base.bot_off = get(zg.bot_off, b->name);
        base.extra_rot = zg.zone_extra_rot;
        const bool requested=b->kind=="interior"&&
            (in.project.daughter_mode||(in.compact_search&&in.experiment&&
            in.experiment->component_reservation_sheets.count(b->name)));
        const auto prepare_components=[&](const FloorplanZoneShape& s,int index) {
            const FloorplanShapeKey key{b->name,index};
            if(requested&&!s.top_off.empty()) {
                // Eligibility depends on both occupancy policies. Prepare each
                // exactly once, then retain those very same checked children.
                // This reuse is confined to this shape in this invocation.
                auto physical=zone_components(s,true,&plan.accounting.quantization_engagements,true);
                auto other=zone_components(s,false,&plan.accounting.quantization_engagements,true);
                // Missing members must never be hidden behind an empty group.
                std::set<std::string> members;
                for(const auto* offsets:{&s.top_off,&s.bot_off})for(const auto& [ref,xy]:*offsets){(void)xy;members.insert(ref);}
                const auto expected=get(zg.refs_by_sheet,b->name);
                const bool complete=members.size()==s.top_off.size()+s.bot_off.size()&&
                    members==std::set<std::string>(expected.begin(),expected.end());
                const auto inside=[&](const auto& c){
                    return c.dx>=0&&c.dy>=0&&c.dx+c.w<=s.w&&c.dy+c.h<=s.h;
                };
                const bool contained=std::all_of(physical.begin(),physical.end(),inside)&&
                    std::all_of(other.begin(),other.end(),inside);
                if(complete&&contained&&!physical.empty()) {
                    component_shapes.insert(key);
                    components[1][key]=std::move(physical);
                    components[0][key]=std::move(other);
                    return;
                }
            }
            for(const int policy:{1,0})
                components[policy][key]=zone_components(s,policy!=0,&plan.accounting.quantization_engagements);
        };
        if (zg.zone_box.count(b->name)) std::tie(b->fanout_reach,b->fanout_inset) = fanout(base);
        if (zg.zone_box.count(b->name)) prepare_components(base,0);
        if(component_shapes.count({b->name,0}))b->fanout_reach=b->fanout_inset={};
        const auto variants = zg.shapes.find(b->name);
        const bool has_variants = variants != zg.shapes.end();
        if (has_variants)
            for (std::size_t k=1; k<variants->second.size(); ++k)
                prepare_components(variants->second[k],static_cast<int>(k));
        for (int policy : {1,0}) {
            auto& co = components[policy];
            const bool need_single = in.project.daughter_mode && b->kind != "edge" && zg.zone_box.count(b->name);
            if (b->kind == "edge" || (!need_single && (!has_variants || variants->second.size() < 2))) continue;
            auto& sets = shape_sets[policy][b->name];
            auto attach_emi_ic = [&](Shape& dst, const FloorplanZoneShape& src) {
                if (!in.project.daughter_mode) return;
                const double ep_span =
                    layout::constants::ep_vip_min_span.value / layout::constants::nano_scale.value;
                auto rots = zg.conn_rot;
                for (const auto& [r, ex] : src.extra_rot) rots[r] = rotation(rots[r] + ex);
                auto add_face = [&](const FloorplanOffsets& offs, bool top_face) {
                    for (const auto& [r, xy] : offs) {
                        const bool is_emi = zg.dual_face_refs.count(r) != 0;
                        const bool is_ic = zg.ic_refs.count(r) != 0;
                        const bool is_sens = zg.sens_refs.count(r) != 0;
                        const auto pour_it = zg.thermal_pour_of.find(r);
                        const bool has_pour = pour_it != zg.thermal_pour_of.end();
                        std::string key;
                        if (src.mirror.count(r)) key = src.mirror.at(r);
                        else if (zg.resolvable.count(r)) key = zg.resolvable.at(r);
                        const CachedFootprint* fp = key.empty() ? nullptr : &footprint(key);
                        const bool is_bga = fp && fp->is_bga;
                        const bool is_multipin = fp && static_cast<double>(fp->pins) >= bga_shadow_multipin_min.value;
                        if (!is_emi && !is_ic && !is_sens && !has_pour && !is_bga && !is_multipin) continue;
                        const double rot = get(rots, r);
                        const Box4 raw = src.mirror.count(r) ? footprint(key).bbox : zg.bbox_of.at(r);
                        const Box4 box = offset_turned_box(raw, rot, xy.first, xy.second);
                        if (is_emi) (top_face ? dst.emi_top : dst.emi_bot).push_back(box);
                        if (is_sens) (top_face ? dst.sens_top : dst.sens_bot).push_back(box);
                        if (has_pour) {
                            const Box4 pb = offset_turned_box(pour_it->second, rot, xy.first, xy.second);
                            (top_face ? dst.ep_top : dst.ep_bot).push_back(pb);
                            (top_face ? dst.pour_top : dst.pour_bot).push_back(pb);
                        }
                        if (is_ic || is_bga || is_multipin) {
                            const auto pads = pad_boxes(key, rot, false);
                            if (is_ic) {
                                (top_face ? dst.ic_top : dst.ic_bot).push_back(box);
                                for (const auto& pb : pads) {
                                    if (pb.x1 - pb.x0 >= ep_span && pb.y1 - pb.y0 >= ep_span)
                                        (top_face ? dst.ep_top : dst.ep_bot).push_back(
                                            {pb.x0 + xy.first, pb.y0 + xy.second, pb.x1 + xy.first, pb.y1 + xy.second});
                                }
                            }
                            if ((is_bga || is_multipin) && !pads.empty()) {
                                if (const auto local_hull = boxes_union(pads)) {
                                    const Box4 hull = offset_rect(*local_hull, xy.first, xy.second);
                                    if (is_bga)
                                        (top_face ? dst.bga_shadow_top : dst.bga_shadow_bot)
                                            .push_back(grow_rect(hull, bga_shadow_margin_mm.value));
                                    if (is_multipin)
                                        (top_face ? dst.multipin_top : dst.multipin_bot).push_back(hull);
                                }
                            }
                        }
                    }
                };
                add_face(src.top_off, src.side == "top");
                add_face(src.bot_off, src.side != "top");
            };
            Shape s0{base.w,base.h,b->fanout_reach,b->fanout_inset,"top",get(co,{b->name,0}),{},{},{},{},{},{},{},{},{},{},{},{},{},{}};
            attach_emi_ic(s0, base);
            sets.push_back(std::move(s0));
            if (has_variants) for (std::size_t k=1; k<variants->second.size(); ++k) {
                const auto& s = variants->second[k];
                const auto ri = component_shapes.count({b->name,static_cast<int>(k)})?std::pair<Halo,Halo>{}:fanout(s);
                Shape sk{s.w,s.h,ri.first,ri.second,s.side,get(co,{b->name,static_cast<int>(k)}),{},{},{},{},{},{},{},{},{},{},{},{},{},{}};
                attach_emi_ic(sk, s);
                sets.push_back(std::move(sk));
            }
        }
    }
    auto bound = [&](Halo r, Halo i) { max_reach = std::max({max_reach,r.w,r.e,r.n,r.s,-i.w,-i.e,-i.n,-i.s}); };
    for (const auto* b : blocks()) bound(b->fanout_reach,b->fanout_inset);
    for (const auto& [name, variants] : shape_sets[1]) {
        (void)name; for (const auto& s : variants) bound(s.reach,s.inset);
    }
    // Cover both courtyard-punch and pad-punch policies, including shapes not
    // present in the interior variant table, regardless of search strategy.
    for (const auto& policy:components) for (const auto& [key,children]:policy) {
        (void)key;
        for (const auto& child:children) bound(child.reach,child.inset);
    }
    for (const auto& [sheet_name, dec] : sheets) if (under_module_sheet(in.roles, sheet_name)) {
        for (const auto& p : dec->parts) if (const auto key = resolved(p)) {
            const auto box = footprint(*key).bbox;
            ++plan.dec_count;
            plan.dec_radius = std::max({plan.dec_radius,std::hypot(box.x0,box.y0),std::hypot(box.x1,box.y0),
                                        std::hypot(box.x0,box.y1),std::hypot(box.x1,box.y1)});
        }
    }
    for (const auto* terms : {&in.compose.index.hard,&in.compose.index.soft})
        for (const auto& t : *terms) if (t.kind == "far_min") far_ceil = std::max(far_ceil,t.bound.value_or(0));
}
void Engine::board_size(double w, double h) {
    if(!std::isfinite(w)||!std::isfinite(h)||w<=0||h<=0)
        throw FloorplanError("floorplan: computed board dimensions must be finite and > 0");
    plan.board_w = w; plan.board_h = h;
    if (in.project.daughter_mode) {
        if (offset.first != 0.0 || offset.second != 0.0)
            throw FloorplanError("floorplan: daughter mode requires zero module_offset");
        plan.som_x = 0.0;
        plan.som_y = 0.0;
        return;
    }
    plan.som_x = quantize("som_pose_half_mm", (w-plan.som.w)/2+offset.first);
    plan.som_y = quantize("som_pose_half_mm", (h-plan.som.h)/2+offset.second);
}
std::vector<Box4> Engine::som_keepouts() const {
    if (in.project.daughter_mode) return {};
    std::vector<std::tuple<double,double,double,double>> jacks;
    for (const auto& j : plan.som.js) jacks.emplace_back(j.x,j.y,j.w,j.h);
    return som_keepout_rects(plan.som_x,plan.som_y,plan.som.w,plan.som.h,som_pad,jacks,som_seat_band);
}
void Engine::fallback(const std::string& name) {
    static const std::set<std::string> joint{"legalize_neighbour_retry","legalize_joint_retry","legalize_joint_state","legalize_joint_axis","legalize_joint_axis_reuse","legalize_joint_proposal","legalize_joint_reject","legalize_joint_budget","legalize_joint_domain_probe","legalize_joint_domain_reject"};
    static const std::set<std::string> allowed{"interior_reseat_pose_hint","interior_reseat_pose_resume","interior_reseat_pose_skip","interior_reseat_pose_search","interior_reseat_pose_trial","interior_reseat_pose_budget","interior_reseat_pose_cap","interior_failed_first_retry","legalize_only_compaction","punch_free_plan_rejected","interior_reseat_retry","edge_run_translation","screened_incumbent_retained","legalize_reservation_retry","legalize_facing_retry"};
    static const std::set<std::string> shapes{"interior_shape_choice_hint","interior_shape_choice_replay","interior_shape_choice_budget","interior_reseat_shape_retry","interior_reseat_shape_trial","interior_reseat_incoming_shape_trial",
        "interior_reseat_pair_trial","interior_reseat_pair_rejected","interior_reseat_pair_recovered",
        "interior_reseat_pair_pose_search","interior_reseat_pair_pose_trial","interior_reseat_pair_pose_budget",
        "interior_reseat_pair_pose_cap","interior_reseat_pair_pose_recovered"};
    if (!allowed.count(name)&&!joint.count(name)&&!shapes.count(name)) throw std::logic_error("floorplan: unregistered fallback " + repr(name));
    plan.accounting.fallback_events.push_back(name);
}
double Engine::quantize(const std::string& name, double value) {
    checked_quantization_add(plan.accounting.quantization_engagements, name);
    if (name == "som_pose_half_mm") return som_pose_half_mm(value);
    if (name == "placeholder_zone_half_mm") return placeholder_zone_half_mm(value);
    if (name == "fixed_part_grid") return fixed_part_grid(value);
    if (name == "outline_snap_up") return outline_snap_up(value);
    throw std::logic_error("floorplan: unregistered quantization " + repr(name));
}
}  // namespace schgen::floorplan_detail
