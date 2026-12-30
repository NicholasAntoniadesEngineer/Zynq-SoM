#include "pcb_placement_internal.hpp"
#include "pcb_placement_orientations.hpp"
#include "schgen/board_decision_policy.hpp"
#include "schgen/layout_adapter.hpp"
#include "schgen/pcb_emit.hpp"
#include "schgen/stackup.hpp"
#include <condition_variable>
#include <limits>
#include <mutex>
#include <sstream>
#include <tuple>

namespace schgen {
namespace {
bool has_local_stage_anchor(const PcbStageInput &st) {
    const auto is_local = [&](const std::string &lib) {
        auto b = st.board_refs.find(lib);
        return b != st.board_refs.end() &&
               std::find(st.refs.begin(), st.refs.end(), b->second) != st.refs.end() &&
               st.footprints.count(b->second) != 0;
    };
    for (const auto &s : pcb_stage::optional(st.contract, "structures").array_value) {
        const auto type = pcb_stage::text(s, "type");
        if (type == "hot_loop" && is_local(pcb_stage::text(s, "ic")))
            return true;
        if (type == "proximity" && is_local(pcb_stage::text(s, "anchor")))
            return true;
    }
    return false;
}
bool sheet_has_controlled_net(const PcbPlacementInput &in, const pcb_placement::Context &ctx,
                              const std::string &sheet) {
    for (const auto &sc : in.floorplan.sheets)
        if (sc.name == sheet)
            for (const auto &n : sc.nets) {
                auto c = ctx.netclass_of.find(n.name);
                if (c != ctx.netclass_of.end() && ctx.classes.at(c->second))
                    return true;
            }
    return false;
}
bool rear_ground_referenced() {
    try {
        return board_stackup().ground_referenced(true);
    } catch (const std::runtime_error &) {
        return false;
    }
}
std::vector<pcb_placement::Shape> safe_daughter_bottom_shapes(
    pcb_placement::Context &ctx, const pcb_placement::Geometry &g, const std::string &sheet,
    const std::set<std::string> &faces, const std::optional<PcbStageResult> &tmpl,
    const std::set<std::string> &members, std::vector<std::string> &events,
    const std::vector<double> *extra_aspects = nullptr) {
    try {
        return pcb_placement::bottom_shapes(ctx, g, sheet, faces, tmpl, members, events, extra_aspects);
    } catch (const MirrorUnsupported &) {
        return {};
    }
}

pcb_placement::Shape make_zone_shape(const PcbStageResult &p, const std::string &tag) {
    pcb_placement::Shape s;
    s.w = p.w;
    s.h = p.h;
    s.top_off = p.top;
    s.bot_off = p.bottom;
    s.extra_rot = p.rotations;
    s.tag = tag;
    return s;
}

void enclose_stage_courtyards(pcb_placement::Context &ctx, const pcb_placement::Geometry &g,
                              PcbStageResult &p) {
    const double eps = board_decision_policy::breathe_epsilon_mm;
    double left = eps, top = eps, right = 0.0, bottom = 0.0;
    for (const auto *offsets : {&p.top, &p.bottom})
        for (const auto &[ref, xy] : *offsets) {
            const auto rot = p.rotations.find(ref);
            const auto box = offset_turned_box(g.bbox_of.at(ref),
                                               rot == p.rotations.end() ? 0.0 : rot->second,
                                               xy.first, xy.second);
            left = std::min(left, box.x0);
            top = std::min(top, box.y0);
            right = std::max(right, box.x1);
            bottom = std::max(bottom, box.y1);
        }
    if (left >= eps && top >= eps && right <= p.w - eps && bottom <= p.h - eps)
        return;
    const double dx = left < eps ? pcb_placement::bottom_contact_shift(eps - left, &ctx.quantization) : 0.0;
    const double dy = top < eps ? pcb_placement::bottom_contact_shift(eps - top, &ctx.quantization) : 0.0;
    if (dx > 0.0 || dy > 0.0)
        for (auto *offsets : {&p.top, &p.bottom})
            for (auto &[ref, xy] : *offsets) {
                (void)ref;
                xy.first = placement_bottom_pose_precision4dp(xy.first + dx, &ctx.quantization);
                xy.second = placement_bottom_pose_precision4dp(xy.second + dy, &ctx.quantization);
            }
    p.w = pcb_placement::bottom_contact_shift(std::max(p.w, right + eps) + dx, &ctx.quantization);
    p.h = pcb_placement::bottom_contact_shift(std::max(p.h, bottom + eps) + dy, &ctx.quantization);
}

void append_daughter_top_stage_variants(
    pcb_placement::Context &ctx, const pcb_placement::Geometry &g,
    const PcbStageInput &st, const pcb_placement::Shape &incumbent,
    std::vector<pcb_placement::Shape> &unique, PcbZoneResult &out,
    ExecutionFailureReceipt *child) {
    PcbStageInput top_in = st;
    for (const auto &r : top_in.refs)
        top_in.side_of[r] = "top";
    PcbStageResult top_p = build_pcb_stage_zone(top_in, child);
    out.fallback_events.insert(out.fallback_events.end(), top_p.fallback_events.begin(),
                               top_p.fallback_events.end());
    merge_execution_counts(out.quantization_engagements, top_p.quantization_engagements, child);
    enclose_stage_courtyards(ctx, g, top_p);
    auto ab = make_zone_shape(top_p, "top-asbuilt");
    auto tn = pcb_placement::turned(ab, &ctx.quantization);
    auto t2 = pcb_placement::turned(tn, &ctx.quantization);
    auto t3 = pcb_placement::turned(t2, &ctx.quantization);
    tn.tag = "top-turned";
    t2.tag = "top-t180";
    t3.tag = "top-t270";
    pcb_placement::append_distinct_zone_shapes(incumbent, unique, {ab, tn, t2, t3});
}

void append_daughter_top_pack_variants(
    const pcb_placement::Context &ctx, const pcb_placement::Geometry &g,
    const std::vector<std::string> &refs, const std::vector<double> &aspects,
    const pcb_placement::Shape &incumbent, std::vector<pcb_placement::Shape> &variants) {
    if (std::none_of(refs.begin(), refs.end(), [&](const auto &r) {
            return g.side_of.at(r) == "bottom";
        }))
        return;
    auto all_top = g.side_of;
    for (const auto &r : refs)
        all_top[r] = "top";
    std::set<FloorplanPoint> seen_top;
    std::vector<pcb_placement::Shape> top_only;
    for (double aspect : aspects) {
        auto v = pcb_placement::pack_zone(ctx, g, refs, aspect, {}, "", {}, &all_top);
        const FloorplanPoint key{
            placement_shape_key_precision4dp(v.w, &ctx.quantization),
            placement_shape_key_precision4dp(v.h, &ctx.quantization)};
        if (!seen_top.insert(key).second && !ctx.in.floorplan.compact_search)
            continue;
        std::ostringstream tag;
        tag << "top-a" << aspect;
        top_only.push_back(make_zone_shape(v, tag.str()));
    }
    pcb_placement::append_distinct_zone_shapes(incumbent, variants, top_only);
}

struct SheetZoneCacheKey {
    std::string sheet;
    bool is_sheet_edge = false;
    std::string sheet_edge_dir;
    std::string outer_dir;
    std::string facing;
    pcb_placement::Rotations conn_rot;
    std::string declared_layer;
    bool two_side = false;
    bool daughter = false;
    double place_clear = 0.0;
    std::set<std::string> edge_sheets_set;
    bool compact_search = false;
    bool vertical_compaction = false;
    bool owned_extent_alternatives = false;
    bool contract_group_face = false;
    bool contract_group_rot = false;
    bool owned_face_cohesion = false;
    bool dual_primary_reservations = false;

    bool operator<(const SheetZoneCacheKey& o) const {
        return std::tie(sheet, is_sheet_edge, sheet_edge_dir, outer_dir, facing,
                        conn_rot, declared_layer, two_side, daughter, place_clear,
                        edge_sheets_set, compact_search, vertical_compaction,
                        owned_extent_alternatives, contract_group_face,
                        contract_group_rot, owned_face_cohesion,
                        dual_primary_reservations)
             < std::tie(o.sheet, o.is_sheet_edge, o.sheet_edge_dir, o.outer_dir, o.facing,
                        o.conn_rot, o.declared_layer, o.two_side, o.daughter, o.place_clear,
                        o.edge_sheets_set, o.compact_search, o.vertical_compaction,
                        o.owned_extent_alternatives, o.contract_group_face,
                        o.contract_group_rot, o.owned_face_cohesion,
                        o.dual_primary_reservations);
    }
};

struct SheetZoneCacheEntry {
    pcb_placement::Offsets top_off;
    pcb_placement::Offsets bot_off;
    FloorplanPoint zone_box{};
    pcb_placement::Rotations zone_extra_rot;
    std::optional<std::vector<pcb_placement::Shape>> shapes;
    std::vector<std::string> forced_top_refs;
    std::vector<std::pair<int, OwnedShapeQuality>> owned_shape_quality;
    std::vector<std::pair<std::string, PcbCheckFootprintPtr>> mirrored_footprints;
    std::vector<std::string> fallback_events;
    QuantizationCounts quantization_engagements;
};

std::string compute_sheet_facing(const PcbPlacementInput& in, const std::string& sheet,
                                 const std::map<std::string, std::string>& sheet_edges) {
    const auto cit = in.contracts.find(sheet);
    if (cit == in.contracts.end()) return {};
    const auto& ext = pcb_stage::optional(cit->second, "external");
    std::string facing;
    if (!pcb_stage::text(ext, "downstream").empty()) {
        const auto e = sheet_edges.find(sheet);
        std::string side = e == sheet_edges.end() ? std::string{} : e->second;
        if (in.floorplan.spec) {
            const auto i = in.floorplan.spec->interior.find(sheet);
            if (i != in.floorplan.spec->interior.end() && i->second.side) side = *i->second.side;
        }
        if (side == "N") facing = "S";
        else if (side == "S") facing = "N";
        else if (side == "E") facing = "W";
        else if (side == "W") facing = "E";
    }
    if (facing.empty() && pcb_stage::optional(ext, "media_faces_near_max").bool_value) {
        const auto& near = pcb_stage::optional(ext, "near_max").array_value;
        if (!near.empty()) {
            auto target = pcb_stage::text(near.front(), "other");
            target = target.substr(0, target.find('.'));
            const auto e = sheet_edges.find(target);
            if (e != sheet_edges.end()) facing = e->second;
        }
    }
    return facing;
}

SheetZoneCacheKey make_sheet_cache_key(
    const PcbPlacementInput& in, const std::string& sheet, bool vertical_compaction,
    const std::map<std::string, std::string>& sheet_edges,
    const std::set<std::string>& edge_sheets_set,
    const std::map<std::string, std::string>& sheet_outer,
    const std::map<std::string, pcb_placement::Rotations>& conn_rot,
    const std::map<std::string, std::string>& layers) {
    SheetZoneCacheKey key;
    key.sheet = sheet;
    const auto se = sheet_edges.find(sheet);
    key.is_sheet_edge = se != sheet_edges.end();
    if (se != sheet_edges.end()) key.sheet_edge_dir = se->second;
    if (const auto so = sheet_outer.find(sheet); so != sheet_outer.end()) key.outer_dir = so->second;
    key.facing = compute_sheet_facing(in, sheet, sheet_edges);
    if (const auto cr = conn_rot.find(sheet); cr != conn_rot.end()) key.conn_rot = cr->second;
    if (const auto lr = layers.find(sheet); lr != layers.end()) key.declared_layer = lr->second;
    key.two_side = in.two_side;
    key.daughter = in.floorplan.project.daughter_mode;
    key.place_clear = in.floorplan.place_clear;
    key.edge_sheets_set = edge_sheets_set;
    key.compact_search = in.floorplan.compact_search;
    key.vertical_compaction = vertical_compaction;
    if (in.floorplan.experiment) {
        const auto& exp = *in.floorplan.experiment;
        key.owned_extent_alternatives = exp.owned_extent_alternatives;
        key.contract_group_face = exp.contract_group_face_sheets.count(sheet) != 0;
        key.contract_group_rot = exp.contract_group_rotations
            || exp.contract_group_rotation_sheets.count(sheet) != 0;
        key.owned_face_cohesion = exp.owned_face_cohesion;
        key.dual_primary_reservations = exp.dual_primary_reservations;
    }
    return key;
}

void add_count_delta(QuantizationCounts& dst, const QuantizationCounts& after,
                     const QuantizationCounts& before) {
    for (const auto& [name, val] : after) {
        const auto it = before.find(name);
        const std::size_t prev = it == before.end() ? 0 : it->second;
        if (val > prev) checked_quantization_add(dst, name, val - prev);
    }
}

void replay_sheet_cache_entry(const std::string& sheet, const SheetZoneCacheEntry& entry,
                              pcb_placement::Context& ctx, PcbZoneResult& out,
                              ExecutionFailureReceipt* child) {
    auto& g = out.geometry;
    for (const auto& r : entry.forced_top_refs) g.side_of[r] = "top";
    for (const auto& [k, fp] : entry.mirrored_footprints) ctx.pool[k] = fp;
    if (entry.shapes) g.shapes[sheet] = *entry.shapes;
    for (const auto& [idx, q] : entry.owned_shape_quality) out.owned_shape_quality[{sheet, idx}] = q;
    g.top_off[sheet] = entry.top_off;
    g.bot_off[sheet] = entry.bot_off;
    g.zone_box[sheet] = entry.zone_box;
    g.zone_extra_rot.insert(entry.zone_extra_rot.begin(), entry.zone_extra_rot.end());
    out.fallback_events.insert(out.fallback_events.end(),
                               entry.fallback_events.begin(), entry.fallback_events.end());
    merge_execution_counts(out.quantization_engagements, entry.quantization_engagements, child);
}

SheetZoneCacheEntry capture_sheet_cache_entry(
    const std::string& sheet, const PcbStageResult& p,
    const std::set<std::string>& forced_top_members,
    const pcb_placement::Context& ctx, const PcbZoneResult& out,
    const std::set<std::string>& pool_keys_before, std::size_t fb_before,
    const QuantizationCounts& out_q_before, const QuantizationCounts& ctx_q_before) {
    SheetZoneCacheEntry entry;
    entry.top_off = p.top;
    entry.bot_off = p.bottom;
    entry.zone_box = {p.w, p.h};
    entry.zone_extra_rot = p.rotations;
    const auto& g = out.geometry;
    if (const auto sit = g.shapes.find(sheet); sit != g.shapes.end()) entry.shapes = sit->second;
    entry.forced_top_refs.assign(forced_top_members.begin(), forced_top_members.end());
    for (auto it = out.owned_shape_quality.lower_bound({sheet, std::numeric_limits<int>::min()});
         it != out.owned_shape_quality.end() && it->first.first == sheet; ++it) {
        entry.owned_shape_quality.emplace_back(it->first.second, it->second);
    }
    std::set<std::string> mirror_keys;
    for (const auto& [k, fp] : ctx.pool) {
        (void)fp;
        if (!pool_keys_before.count(k)) mirror_keys.insert(k);
    }
    if (entry.shapes) {
        for (const auto& s : *entry.shapes) {
            for (const auto& [r, mk] : s.mirror) {
                (void)r;
                mirror_keys.insert(mk);
            }
        }
    }
    for (const auto& mk : mirror_keys) {
        if (const auto pit = ctx.pool.find(mk); pit != ctx.pool.end()) {
            entry.mirrored_footprints.emplace_back(mk, pit->second);
        }
    }
    if (out.fallback_events.size() > fb_before) {
        entry.fallback_events.assign(out.fallback_events.begin() + static_cast<std::ptrdiff_t>(fb_before),
                                     out.fallback_events.end());
    }
    add_count_delta(entry.quantization_engagements, out.quantization_engagements, out_q_before);
    add_count_delta(entry.quantization_engagements, ctx.quantization, ctx_q_before);
    return entry;
}
}

struct PcbZoneCache {
    std::mutex mu;
    std::condition_variable cv;
    std::map<SheetZoneCacheKey, SheetZoneCacheEntry> entries;
    std::set<SheetZoneCacheKey> in_flight;
};

std::shared_ptr<PcbZoneCache> make_pcb_zone_cache() {
    return std::make_shared<PcbZoneCache>();
}

namespace {
struct InFlightGuard {
    PcbZoneCache* cache = nullptr;
    const SheetZoneCacheKey* key = nullptr;
    bool active = false;
    InFlightGuard() = default;
    InFlightGuard(const InFlightGuard&) = delete;
    InFlightGuard& operator=(const InFlightGuard&) = delete;
    void arm(PcbZoneCache* c, const SheetZoneCacheKey* k) {
        cache = c;
        key = k;
        active = true;
    }
    ~InFlightGuard() {
        if (!active || !cache || !key) return;
        {
            std::lock_guard<std::mutex> lock(cache->mu);
            cache->in_flight.erase(*key);
        }
        cache->cv.notify_all();
    }
};

bool cache_lookup_or_claim(PcbZoneCache& cache, const SheetZoneCacheKey& key,
                           std::optional<SheetZoneCacheEntry>& hit) {
    std::unique_lock<std::mutex> lock(cache.mu);
    cache.cv.wait(lock, [&] {
        return cache.entries.count(key) != 0 || cache.in_flight.count(key) == 0;
    });
    if (const auto it = cache.entries.find(key); it != cache.entries.end()) {
        hit = it->second;
        return true;
    }
    cache.in_flight.insert(key);
    return false;
}

void cache_publish(PcbZoneCache& cache, const SheetZoneCacheKey& key,
                   SheetZoneCacheEntry&& entry, InFlightGuard& guard) {
    {
        std::lock_guard<std::mutex> lock(cache.mu);
        cache.entries.emplace(key, std::move(entry));
        cache.in_flight.erase(key);
        guard.active = false;
    }
    cache.cv.notify_all();
}
}

PcbZoneResult pcb_placement::build_zones_for_search(const PcbPlacementInput &in, bool vertical_compaction,
                                                  ExecutionFailureReceipt* failure, PcbZoneCache* cache) {
    using namespace pcb_placement;
    vertical_compaction=vertical_compaction||(in.floorplan.experiment&&in.floorplan.experiment->vertical_compaction);
    Context ctx(in);
    PcbZoneResult out;
    ExecutionFailureReceipt child;
    try {
    if(in.floorplan.experiment) {
        const auto& policy=*in.floorplan.experiment;
        if(policy.contract_group_rotations&&!policy.contract_group_rotation_sheets.empty())
            throw std::invalid_argument("group rotations cannot mix all-sheet and scoped selection");
        for(const auto& sheet:policy.contract_group_rotation_sheets)
            if(!in.floorplan.compact_search||!policy.contract_group_face_sheets.count(sheet))
                throw std::invalid_argument("rotation sheet requires compact mode and explicit contract-group sheet: "+sheet);
    }
    if(in.floorplan.experiment&&in.floorplan.experiment->dual_primary_reservations&&
       (!in.floorplan.compact_search||!in.floorplan.experiment->granular_minor_occupancy))
        throw std::invalid_argument("dual primary reservations require compact mode and granular minority occupancy");
    if(vertical_compaction&&(!in.floorplan.compact_search||!in.floorplan.experiment||
                            in.floorplan.experiment->contract_group_face_sheets.empty()))
        throw std::invalid_argument("vertical compaction requires compact mode and explicit contract-group sheets");
    if(in.floorplan.experiment)for(const auto& selected:in.floorplan.experiment->contract_group_face_sheets) {
        if(!in.floorplan.compact_search||!ctx.board_refs.count(selected))
            throw PcbZoneInfeasible("contract-group face candidates require compact mode and a known sheet: "+selected);
    }
    auto &g = out.geometry;
    const bool daughter = in.floorplan.project.daughter_mode;
    std::set<std::string> edges;
    std::map<std::string, std::set<std::string>> faces;
    std::map<std::string, std::string> connector_class;
    std::map<std::string, Rotations> conn_rot;
    std::map<std::string, std::string> sheet_outer;
    std::map<std::string, std::string> sheet_edges;
    std::map<std::string, bool> daughter_sheet_rear_ok;
    std::set<std::string> edge_sheets_set;
    for (const auto &[sheet, row] : floorplan_sheet_edges(in.floorplan)) {
        sheet_edges.emplace(sheet, row.edge);
        edge_sheets_set.insert(sheet);
    }
    auto layers =
        in.floorplan.spec ? in.floorplan.spec->layer_of() : std::map<std::string, std::string>{};
    std::map<std::string, std::set<std::string>> decoupling;
    for (const auto &sheet : in.floorplan.sheets) {
        std::vector<std::tuple<std::string, std::vector<std::string>>> nets;
        for (const auto &n : sheet.nets) {
            std::vector<std::string> refs;
            for (const auto &p : n.pins)
                refs.push_back(!p.ref.empty() && p.ref[0] == '#'
                                   ? p.ref
                                   : ctx.board_refs.at(sheet.name).at(p.ref));
            nets.emplace_back(n.name, refs);
        }
        auto caps = decoupling_caps(nets);
        decoupling[sheet.name] = {caps.begin(), caps.end()};
    }
    const auto emit_policy = daughter ? std::optional<PcbEmitPolicy>(pcb_emit_policy(in.floorplan.project))
                                      : std::nullopt;
    for (const auto &p : ctx.parts) {
        const auto &role = sheet_role(in.floorplan.roles, p.sheet);
        if (role.region == SheetRegion::under_module || p.lib_ref == role.module_connector)
            continue;
        if (edge_family(in.floorplan.project.connectors, p.value))
            edges.insert(p.sheet);
        if (p.lib_id.rfind("Mechanical:MountingHole", 0) == 0) {
            g.mh_refs.push_back(p.ref);
            continue;
        }
        auto fp = ctx.resolve(p.footprint);
        if (!fp) {
            g.deferred.push_back(p.ref + " (" + p.sheet + "): footprint '" + p.footprint +
                                 "' not found");
            continue;
        }
        auto bb = footprint_bbox(fp->document, 3);
        g.resolvable[p.ref] = ctx.key(p.footprint);
        g.bbox_of[p.ref] = bb;
        const bool daughter_low_profile =
            daughter && p.fact && layout::daughter_rear_class(p.fact->part_class) &&
            !has_thru_pads_from_text(fp->bytes) &&
            p.fact->height.mm <= layout::constants::daughter_rear_height_limit.value;
        if (daughter) {
            auto &ok = daughter_sheet_rear_ok.emplace(p.sheet, true).first->second;
            ok = ok && daughter_low_profile && !face_top(p);
            if (ctx.field(p.ref).source)
                g.dual_face_refs.insert(p.ref);
            if (p.fact && p.fact->part_class == PartClass::integrated_circuit)
                g.ic_refs.insert(p.ref);
            if (p.fact && p.fact->part_class == PartClass::crystal)
                g.xtal_refs.insert(p.ref);
            if (ctx.field(p.ref).sensitive ||
                (p.fact && p.fact->part_class == PartClass::crystal))
                g.sens_refs.insert(p.ref);
            if (emit_policy) {
                if (const auto spec = thermal_copper_spec(*emit_policy, p.value))
                    g.thermal_pour_of[p.ref] = spec->pour;
            }
        }
        g.side_of[p.ref] =
            classify_side(p.ref, p.lib_id, bb, decoupling[p.sheet].count(p.ref),
                          in.two_side && (!daughter || daughter_low_profile) &&
                              (!daughter || !ctx.field(p.ref).source),
                          12,
                          {"DF40C", "MountingHole", "Mechanical:", "TestPoint", "PinHeader",
                           "PinSocket", "Connector", "Conn_"});
        g.refs_by_sheet[p.sheet].push_back(p.ref);
        if (face_top(p))
            faces[p.sheet].insert(p.ref);
        else if (!connector_class.count(p.sheet)) {
            bool conn = connector_value(in.floorplan.project.connectors, p.value);
            for (const auto &token : {"PinHeader", "PinSocket", "Conn", "DF40"})
                conn |= p.lib_id.find(token) != std::string::npos ||
                        p.footprint.find(token) != std::string::npos;
            for (const auto &[r, desc] : in.floorplan.project.header_desc) {
                (void)desc;
                conn |= r == p.ref;
            }
            if (conn)
                connector_class[p.sheet] = p.ref;
        }
        if (connector_value(in.floorplan.project.connectors, p.value) && sheet_edges.count(p.sheet)) {
            double rot = connector_rotation(in.floorplan.project.connectors, p.value, sheet_edges.at(p.sheet), ctx.quantization);
            g.conn_rot[p.ref] = rot;
            g.conn_edge[p.ref] = sheet_edges.at(p.sheet);
            conn_rot[p.sheet][p.ref] = rot;
            sheet_outer[p.sheet] = sheet_edges.at(p.sheet);
        }
    }
    std::sort(g.mh_refs.begin(), g.mh_refs.end());
    for (const auto &[sheet, layer] : layers)
        if (layer == "bottom" || layer == "either") {
            if (daughter && (!daughter_sheet_rear_ok.count(sheet) || !daughter_sheet_rear_ok.at(sheet)))
                throw PcbZoneInfeasible("floorplan.json: " + sheet + " declares copper-face " +
                                        layer + "; daughter mode requires all bottom-face parts to be low-profile SMD within the stack clearance limit");
            if (!g.refs_by_sheet.count(sheet))
                throw PcbZoneInfeasible("floorplan.json: " + sheet + " declares copper-face " +
                                        layer + " but it has no packable zone");
            if (edges.count(sheet) || conn_rot.count(sheet) || sheet_edges.count(sheet))
                throw PcbZoneInfeasible("floorplan.json: " + sheet +
                                        " carries a seated off-board connector; top required");
            if (connector_class.count(sheet))
                throw PcbZoneInfeasible("floorplan.json: " + sheet +
                                        " contains connector-class part " +
                                        connector_class.at(sheet) + "; top required");
            if (sheet_has_controlled_net(in, ctx, sheet) && (!daughter || !rear_ground_referenced()))
                throw PcbZoneInfeasible("floorplan.json: " + sheet +
                                        " carries impedance-controlled net class; B.Cu has no emitted reference plane");
        }
    for (const auto &[sheet, refs] : g.refs_by_sheet) {
        std::optional<SheetZoneCacheKey> cache_key;
        InFlightGuard flight_guard;
        std::set<std::string> pool_keys_before;
        std::size_t fb_before = 0;
        QuantizationCounts out_q_before;
        QuantizationCounts ctx_q_before;
        if (cache) {
            cache_key = make_sheet_cache_key(in, sheet, vertical_compaction, sheet_edges,
                                             edge_sheets_set, sheet_outer, conn_rot, layers);
            std::optional<SheetZoneCacheEntry> hit;
            if (cache_lookup_or_claim(*cache, *cache_key, hit)) {
                replay_sheet_cache_entry(sheet, *hit, ctx, out, &child);
                continue;
            }
            flight_guard.arm(cache, &*cache_key);
            for (const auto& [k, fp] : ctx.pool) {
                (void)fp;
                pool_keys_before.insert(k);
            }
            fb_before = out.fallback_events.size();
            out_q_before = out.quantization_engagements;
            ctx_q_before = ctx.quantization;
        }
        bool edge = edges.count(sheet);
        const bool daughter_rear_ok =
            daughter && !edge && !conn_rot.count(sheet) && !sheet_edges.count(sheet) &&
            !connector_class.count(sheet) && daughter_sheet_rear_ok.count(sheet) &&
            daughter_sheet_rear_ok.at(sheet) &&
            (!sheet_has_controlled_net(in, ctx, sheet) || rear_ground_referenced());
        const bool forced_bottom = layers[sheet] == "bottom";
        const bool explicit_bottom = forced_bottom || layers[sheet] == "either";
        const bool eligible = (!daughter && explicit_bottom) || daughter_rear_ok;
        const bool daughter_interior = daughter && !edge && !conn_rot.count(sheet) && !sheet_edges.count(sheet);
        PcbStageResult p;
        bool templated = ctx.wired.count(sheet) && in.contracts.count(sheet);
        std::set<std::string> members;
        PcbStageInput st;
        if (templated) {
            st = ctx.stage_input(sheet, g);
            if (!has_local_stage_anchor(st))
                templated = false;
        }
        if (templated) {
            members = pcb_contract_members(st);
            for (const auto &r : members) {
                g.side_of[r] = "top";
                st.side_of[r] = "top";
            }
            st.outer_dir = sheet_outer.count(sheet) ? sheet_outer.at(sheet) : "";
            p = build_pcb_stage_zone(st,&child);
            out.fallback_events.insert(out.fallback_events.end(), p.fallback_events.begin(),
                                       p.fallback_events.end());
            merge_execution_counts(out.quantization_engagements, p.quantization_engagements,&child);
            if (daughter_interior)
                enclose_stage_courtyards(ctx, g, p);
            auto ab = make_zone_shape(p, "asbuilt"), tn = turned(ab, &ctx.quantization), t2 = turned(tn, &ctx.quantization), t3 = turned(t2, &ctx.quantization);
            tn.tag = "turned";
            t2.tag = "t180";
            t3.tag = "t270";
            bool turn_now = !edge && p.h > board_decision_policy::interior_band_target && p.w <= board_decision_policy::interior_band_target && p.w < p.h;
            if (turn_now) {
                p.top = tn.top_off;
                p.bottom = tn.bot_off;
                p.w = tn.w;
                p.h = tn.h;
                p.rotations = tn.extra_rot;
            }
            if (!edge && !conn_rot.count(sheet)) {
                std::vector<Shape> variants = turn_now ? std::vector<Shape>{tn, ab, t2, t3}
                                                       : std::vector<Shape>{ab, tn, t2, t3},
                                   unique;
                for (const auto &s : variants)
                    if (std::none_of(unique.begin(), unique.end(), [&](const auto &u) {
                            return s.w == u.w && s.h == u.h && s.top_off == u.top_off &&
                                   s.bot_off == u.bot_off && s.extra_rot == u.extra_rot;
                        }))
                        unique.push_back(s);
                if (daughter_interior && in.two_side && !forced_bottom && !p.bottom.empty())
                    append_daughter_top_stage_variants(ctx, g, st, unique.front(), unique, out, &child);
                if (eligible && (!daughter || !p.top.empty())) {
                    auto bottom = daughter && !explicit_bottom
                        ? safe_daughter_bottom_shapes(ctx, g, sheet, faces[sheet], p, members, out.fallback_events)
                        : bottom_shapes(ctx, g, sheet, faces[sheet], p, members, out.fallback_events);
                    unique.insert(unique.end(), bottom.begin(), bottom.end());
                }
                if (unique.size() >= 2)
                    g.shapes[sheet] = std::move(unique);
            } else if (!daughter && conn_rot.count(sheet)) {
                auto mirror = member_mirror(ctx, g, sheet, p, conn_rot.at(sheet));
                if (mirror)
                    g.shapes[sheet] = {make_zone_shape(p, "asbuilt"), *mirror};
            }
        } else {
            p = pack_zone(ctx, g, refs, edge ? board_decision_policy::edge_zone_aspect : 1.,
                          conn_rot.count(sheet) ? conn_rot.at(sheet) : Rotations{},
                          sheet_outer.count(sheet) ? sheet_outer.at(sheet) : "");
            if (!edge && p.h > board_decision_policy::interior_band_target) {
                auto alternative = pack_zone(ctx, g, refs, board_decision_policy::interior_zone_aspect);
                if (alternative.h <= board_decision_policy::interior_band_target && alternative.h < p.h)
                    p = alternative;
                else if (p.w <= board_decision_policy::interior_band_target && p.w < p.h) {
                    auto t = turned(make_zone_shape(p, ""), &ctx.quantization);
                    p.top = t.top_off;
                    p.bottom = t.bot_off;
                    p.w = t.w;
                    p.h = t.h;
                    p.rotations = t.extra_rot;
                }
            }
            if (!edge && !conn_rot.count(sheet)) {
                const std::vector<double> aspects = daughter
                    ? std::vector<double>{4.5, 3.5, 2.8, 2.2, 1.5, 1.35, 1.18, 1., .88, .75, .45, .28, .2}
                    : std::vector<double>{2.2, 1., .45};
                std::set<FloorplanPoint> seen{{placement_shape_key_precision4dp(p.w, &ctx.quantization), placement_shape_key_precision4dp(p.h, &ctx.quantization)}};
                std::vector<Shape> variants;
                std::vector<Shape> same_box_alternatives;
                for (double aspect : aspects) {
                    auto v = pack_zone(ctx, g, refs, aspect);
                    const bool new_box=seen.insert({placement_shape_key_precision4dp(v.w, &ctx.quantization), placement_shape_key_precision4dp(v.h, &ctx.quantization)}).second;
                    if(!new_box&&!in.floorplan.compact_search)continue;
                    std::ostringstream tag;
                    tag << "a" << aspect;
                    auto candidate=make_zone_shape(v, tag.str());
                    if (new_box)
                        variants.push_back(std::move(candidate));
                    else if(in.floorplan.compact_search)
                        same_box_alternatives.push_back(std::move(candidate));
                }
                if (daughter_interior && in.two_side && !forced_bottom)
                    append_daughter_top_pack_variants(ctx, g, refs, aspects, make_zone_shape(p, "base"), variants);
                if (eligible && (!daughter || !p.top.empty())) {
                    auto bottom = daughter && !explicit_bottom
                        ? safe_daughter_bottom_shapes(ctx, g, sheet, faces[sheet], std::nullopt, {}, out.fallback_events, &aspects)
                        : bottom_shapes(ctx, g, sheet, faces[sheet], std::nullopt, {}, out.fallback_events, daughter ? &aspects : nullptr);
                    variants.insert(variants.end(), bottom.begin(), bottom.end());
                }
                if(!same_box_alternatives.empty())
                    append_distinct_zone_shapes(make_zone_shape(p,"base"),variants,same_box_alternatives);
                if (!variants.empty()) {
                    variants.insert(variants.begin(), make_zone_shape(p, "base"));
                    g.shapes[sheet] = std::move(variants);
                }
            } else if (!daughter && conn_rot.count(sheet)) {
                auto mirror = member_mirror(ctx, g, sheet, p, conn_rot.at(sheet));
                if (mirror)
                    g.shapes[sheet] = {make_zone_shape(p, "asbuilt"), *mirror};
            }
        }
        if ((in.floorplan.compact_search || daughter) && !edge && !conn_rot.count(sheet) &&
            !sheet_edges.count(sheet) && !connector_class.count(sheet))
            append_rigid_zone_orientations(ctx, g, sheet, make_zone_shape(p, "base"));
        if (in.floorplan.compact_search)
            append_owned_group_zone_shapes(ctx, out, sheet, make_zone_shape(p, "base"),
                !templated && !edge && !conn_rot.count(sheet) &&
                !sheet_edges.count(sheet) && !connector_class.count(sheet), &child);
        if(in.floorplan.experiment&&in.floorplan.experiment->contract_group_face_sheets.count(sheet))
            append_contract_group_faces(ctx,g,sheet,make_zone_shape(p,"base"),in.floorplan.experiment->contract_group_rotations||
                                        in.floorplan.experiment->contract_group_rotation_sheets.count(sheet),
                                        vertical_compaction);
        if(in.floorplan.experiment&&in.floorplan.experiment->owned_face_cohesion)
            append_owned_face_zone_shapes(ctx,out,sheet,make_zone_shape(p,"base"),
                !templated&&!edge&&!conn_rot.count(sheet)&&!sheet_edges.count(sheet)&&!connector_class.count(sheet),
                !daughter&&layers[sheet]!="bottom",eligible,faces[sheet],&child);
        if(!daughter&&in.floorplan.experiment&&in.floorplan.experiment->dual_primary_reservations&&!edge) {
            auto found=g.shapes.find(sheet);
            if(found!=g.shapes.end()) {
                const auto count=found->second.size();
                for(std::size_t i=0;i<count;++i)
                    if(auto candidate=opposite_primary_reservation(found->second[i])) {
                        candidate->reservation_source_index=i;
                        if(std::none_of(found->second.begin(),found->second.end(),[&](const auto& old){
                            return same_zone_shape_geometry(old,*candidate);
                        }))found->second.push_back(std::move(*candidate));
                    }
            }
        }
        g.top_off[sheet] = p.top;
        g.bot_off[sheet] = p.bottom;
        g.zone_box[sheet] = {p.w, p.h};
        g.zone_extra_rot.insert(p.rotations.begin(), p.rotations.end());
        if (cache && cache_key) {
            auto entry = capture_sheet_cache_entry(
                sheet, p, templated ? members : std::set<std::string>{},
                ctx, out, pool_keys_before, fb_before, out_q_before, ctx_q_before);
            cache_publish(*cache, *cache_key, std::move(entry), flight_guard);
        }
    }
    merge_execution_counts(out.quantization_engagements, ctx.quantization,&child);
    out.footprints = std::move(ctx.pool);
    return out;
    } catch (...) {
        ExecutionAccounting prefix{out.quantization_engagements,out.fallback_events};
        append_execution_accounting(prefix,{ctx.quantization,{}},failure);
        capture_execution_failure(failure,std::move(prefix),&child);
        throw;
    }
}
PcbZoneResult build_pcb_zone_geometry(const PcbPlacementInput &in,ExecutionFailureReceipt* failure) {
    return pcb_placement::build_zones_for_search(in,false,failure);
}
FloorplanZoneGeometry bind_pcb_zone_shapes(const PcbZoneResult &zones,
                                           const std::map<std::string, int> &chosen) {
    using namespace pcb_placement;
    auto g = zones.geometry;
    for (const auto &[sheet, index] : chosen) {
        if (!index)
            continue;
        auto variants = g.shapes.find(sheet);
        if (index < 0 || variants == g.shapes.end() ||
            static_cast<std::size_t>(index) >= variants->second.size())
            throw PcbZoneInfeasible("apply_chosen_shapes: " + sheet + " chose unregistered shape " +
                                    std::to_string(index));
        const auto &s = variants->second[index];
        if(s.reservation_source_index) {
            const auto source=*s.reservation_source_index;
            if(source>=static_cast<std::size_t>(index))
                throw PcbZoneInfeasible("reservation rebase must reference an earlier shape");
            const auto expected=opposite_primary_reservation(variants->second.at(source));
            if(!expected||!same_zone_shape_geometry(*expected,s))
                throw PcbZoneInfeasible("reservation rebase changed physical geometry");
        }
        if(s.side!="top"&&s.side!="bottom")throw PcbZoneInfeasible("apply_chosen_shapes: invalid primary face");
        for (const auto *offsets : {&g.top_off[sheet], &g.bot_off[sheet]})
            for (const auto &[r, p] : *offsets) {
                (void)p;
                g.zone_extra_rot.erase(r);
            }
        g.zone_box[sheet] = {s.w, s.h};
        g.top_off[sheet] = s.top_off;
        g.bot_off[sheet] = s.bot_off;
        g.zone_extra_rot.insert(s.extra_rot.begin(), s.extra_rot.end());
        if(s.side=="top") {
            // A selected shape may carry an explicitly different soft side
            // assignment. Bind its physical faces, not the original heuristic.
            for(const auto& [r,p]:s.top_off){(void)p;g.side_of[r]="top";}
            for(const auto& [r,p]:s.bot_off){(void)p;g.side_of[r]="bottom";}
        }
        if (s.side == "bottom") {
            if (!s.reservation_source_index&&s.mirror.size() != s.top_off.size())
                throw PcbZoneInfeasible("bottom primary pack and mirror map disagree");
            for (const auto &[r, p] : s.top_off) {
                (void)p;
                if (!s.reservation_source_index&&!s.mirror.count(r))
                    throw PcbZoneInfeasible("bottom primary member has no mirrored document: " + r);
                g.side_of[r] = "bottom";
            }
            for (const auto &[r, p] : s.bot_off) {
                (void)p;
                g.side_of[r] = "top";
            }
        }
        // Mixed-face top-primary variants also carry mirrored bottom members.
        // Bind the selected document independently of the primary pack face.
        for (const auto &[r, key] : s.mirror) {
            if(g.side_of.at(r)!="bottom"||(!s.top_off.count(r)&&!s.bot_off.count(r)))
                throw PcbZoneInfeasible("mirrored member is not a selected bottom-side part: "+r);
            g.resolvable[r] = key;
            g.bbox_of[r] = footprint_bbox(zones.footprints.at(key)->document, 3);
            g.mirror_refs.insert(r);
        }
    }
    return g;
}
} // namespace schgen
