#include "floorplan_internal.hpp"
#include "schgen/board_schematic.hpp"
#include "schgen/layout_adapter.hpp"
#include "schgen/precision_ops.hpp"
#include "schgen/pcb_escape.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace schgen::floorplan_detail {
namespace {
double rotated(double value) { double r = std::fmod(value,360.0); return r < 0 ? r+360 : r; }
template<class Map> typename Map::mapped_type get(const Map& m, const typename Map::key_type& k) {
    const auto i = m.find(k); return i == m.end() ? typename Map::mapped_type{} : i->second;
}
}  // namespace

void Engine::prepare_cross() {
    prepare_escape_rows();
    const auto& zg = in.geometry;
    auto rotations = zg.conn_rot;
    for (const auto& [ref, extra] : zg.zone_extra_rot) rotations[ref] = rotated(rotations[ref]+extra);
    std::map<std::string,CrossPart> owned;
    std::map<std::string,int> bands;
    std::map<std::string,std::int64_t> bands64;
    for (const auto& [sheet,band] : in.sheet_index) { bands[sheet]=band; bands64[sheet]=band; }
    const BoardPhysicalPackages packages = board_physical_packages(in.sheets, bands64);
    for (const auto& [sheet,wh] : zg.zone_box) {
        (void)wh;
        for (const auto* map : {&zg.top_off,&zg.bot_off}) {
            const auto off = map->find(sheet);
            if (off == map->end()) continue;
            for (const auto& [ref,xy] : off->second) {
                CrossPart part{};
                part.owner=CrossPart::Owner::Zone; part.ref=ref; part.sheet=sheet;
                part.key=sheet; part.offset=xy;
                const auto mod=zg.resolvable.find(ref);
                if (mod==zg.resolvable.end()) throw FloorplanError("floorplan: zone offset has no resolved footprint for "+ref);
                part.footprint=mod->second;
                part.base_side = zg.side_of.count(ref) ? zg.side_of.at(ref) : "top";
                owned[ref]=std::move(part);
            }
        }
    }
    std::map<std::string,const ModuleConnectorGeom*> jacks;
    for (const auto& j : plan.som.js) jacks[j.ref]=&j;
    std::vector<std::string> dec_refs;
    for (std::size_t i=0; i<in.sheets.size(); ++i) {
        const auto& sc=in.sheets[i];
        const int band=bands.count(sc.name) ? bands.at(sc.name) : static_cast<int>(i+1);
        std::vector<const CircuitPartIr*> parts;
        for (const auto& p:sc.parts) parts.push_back(&p);
        std::sort(parts.begin(),parts.end(),[](const auto* a,const auto* b){return a->ref<b->ref;});
        for (const auto* p:parts) {
            if (packages.is_secondary(sc.name, p->ref)) continue;
            const std::string ref=packages.ref_of(sc.name,p->ref,board_renamed_ref(p->ref,band,sc.name));
            const auto mod=resolved(*p);
            if (!mod) continue;
            CrossPart part{};
            part.ref=ref; part.sheet=sc.name; part.footprint=*mod; part.base_side="top";
            const auto& role=sheet_role(in.roles,sc.name);
            if (!role.module_connector.empty()) {
                const auto& jack=role.module_connector;
                if (p->ref!=jack || !jacks.count(jack)) continue;
                part.owner=CrossPart::Owner::SomJack; part.key=jack;
                const auto* j=jacks.at(jack); part.offset={j->x,j->y};
                rotations[ref]=j->turn;
            } else if (role.region==SheetRegion::under_module) {
                part.owner=CrossPart::Owner::Decoupling; part.base_side="bottom";
                dec_refs.push_back(ref);
            } else if (starts(p->lib_id,"Mechanical:MountingHole")) {
                const auto at=std::find(zg.mh_refs.begin(),zg.mh_refs.end(),ref);
                if (at==zg.mh_refs.end()) continue;
                part.owner=CrossPart::Owner::MountingHole;
                part.owner_index=static_cast<int>(at-zg.mh_refs.begin())%4;
            } else continue;
            owned[ref]=std::move(part);
        }
    }
    std::sort(dec_refs.begin(),dec_refs.end());
    for (std::size_t k=0; k<dec_refs.size(); ++k) owned.at(dec_refs[k]).owner_index=static_cast<int>(k);
    auto pads_at=[&](const std::string& key,double rot) {
        std::vector<std::tuple<std::string,double,double>> local;
        for (const auto& row:footprint(key).pads) local.emplace_back(std::get<0>(row),std::get<2>(row),std::get<3>(row));
        std::map<std::string,std::vector<FloorplanPoint>> result;
        for (const auto& [name,x,y]:inst_pad_xy(local,0,0,rot,3)) result[name].emplace_back(x,y);
        return result;
    };
    std::map<std::string,std::size_t> part_index;
    for (auto& [ref,part]:owned) {
        part.pad_positions[0]=pads_at(part.footprint,get(rotations,ref));
        const auto shapes=zg.shapes.find(part.sheet);
        if (shapes!=zg.shapes.end()) for (std::size_t k=1;k<shapes->second.size();++k) {
            if (part.owner!=CrossPart::Owner::Zone) { part.pad_positions[static_cast<int>(k)]=part.pad_positions.at(0); continue; }
            const auto& s=shapes->second[k];
            if (s.bot_off.count(ref)) part.shape_offsets[static_cast<int>(k)]=s.bot_off.at(ref);
            else if (s.top_off.count(ref)) part.shape_offsets[static_cast<int>(k)]=s.top_off.at(ref);
            else throw FloorplanError("floorplan: shape "+std::to_string(k)+" of "+part.sheet+" omits "+ref);
            const auto extra=s.extra_rot.find(ref);
            const double rot=extra==s.extra_rot.end() ? 0 : rotated(get(zg.conn_rot,ref)+extra->second);
            const auto mirror=s.mirror.find(ref);
            if (mirror==s.mirror.end() && rot==get(rotations,ref)) part.pad_positions[static_cast<int>(k)]=part.pad_positions.at(0);
            else part.pad_positions[static_cast<int>(k)]=pads_at(mirror==s.mirror.end() ? part.footprint : mirror->second,rot);
        }
        part_index[ref]=cross_parts.size(); cross_parts.push_back(std::move(part));
    }
    std::map<std::string,std::vector<CrossNetPin>> by_net;
    for (std::size_t i=0;i<in.sheets.size();++i) {
        const auto& sc=in.sheets[i];
        const int band=bands.count(sc.name) ? bands.at(sc.name) : static_cast<int>(i+1);
        std::vector<const CircuitNetIr*> nets;
        for (const auto& n:sc.nets) nets.push_back(&n);
        std::sort(nets.begin(),nets.end(),[](const auto* a,const auto* b){return a->name<b->name;});
        for (const auto* n:nets) for (const auto& pin:n->pins) {
            if (starts(pin.ref,"#")) continue;
            const auto ref=packages.ref_of(sc.name,pin.ref,board_renamed_ref(pin.ref,band,sc.name));
            const auto hit=part_index.find(ref);
            if (hit==part_index.end()) continue;
            const auto& base=cross_parts[hit->second].pad_positions.at(0);
            if (!base.count(pin.pin) || base.at(pin.pin).empty()) continue;
            by_net[n->name].push_back({hit->second,pin.pin});
        }
    }
    std::set<std::string> classes;
    for (auto& [name,pins]:by_net) {
        std::set<std::string> members;
        for (const auto& p:pins) members.insert(cross_parts[p.part].sheet);
        if (members.size()<2) continue;
        const auto cls=in.impedance_net_classes.find(name);
        const bool impedance=cls!=in.impedance_net_classes.end();
        if (impedance) { ++n_impedance; classes.insert(cls->second); }
        checked_quantization_add(plan.accounting.quantization_engagements, "est_via_cost");
        for (const auto& sheet:members) nets_by_sheet[sheet].push_back(cross_nets.size());
        cross_nets.push_back({name,std::move(pins),floorplan_experiment_via_cost(
            in.experiment.get(), impedance, est_via_cost(impedance))});
    }
    for (const auto& cls:classes) { if (!impedance_classes.empty()) impedance_classes+=","; impedance_classes+=cls; }
    for (const auto& [ref,edge]:zg.conn_edge) {
        (void)edge;
        const auto p=part_index.find(ref);
        if (p==part_index.end()) continue;
        const auto box=boxes_union(pad_boxes(cross_parts[p->second].footprint,get(rotations,ref)));
        if (box) connector_pad_boxes[ref]=*box;
    }
    build_cross_index();
}

namespace {

using SlotLookup = std::vector<std::map<int, std::map<std::string, int>>>;

std::size_t register_sheet_id(std::map<std::string, std::size_t>& sheet_to_id,
                              std::size_t& next_id, const std::string& name) {
    if (name.empty()) return 0;
    auto [it, inserted] = sheet_to_id.emplace(name, next_id);
    if (inserted) ++next_id;
    return it->second;
}

void index_cross_part(Engine& eng, std::size_t i, std::size_t& next_id,
                      SlotLookup& slot_lookup) {
    auto& part = eng.cross_parts[i];
    part.key_sheet_id = register_sheet_id(eng.sheet_to_id, next_id, part.key);
    part.sheet_id = register_sheet_id(eng.sheet_to_id, next_id, part.sheet);
    part.conn_edge_dir = 0;
    part.conn_pad_box = {};
    if (const auto pb = eng.connector_pad_boxes.find(part.ref); pb != eng.connector_pad_boxes.end()) {
        part.conn_pad_box = pb->second;
        const auto& e = eng.in.geometry.conn_edge.at(part.ref);
        part.conn_edge_dir = e == "N" ? 1 : e == "S" ? 2 : e == "W" ? 3 : e == "E" ? 4 : 0;
    }
    std::size_t num_shapes = part.sheet_id ? std::max<std::size_t>(1, eng.sheet_shape_count[part.sheet_id]) : 1;
    for (const auto& [k, pt] : part.shape_offsets) {
        (void)pt;
        if (k >= 0) num_shapes = std::max(num_shapes, static_cast<std::size_t>(k) + 1);
    }
    for (const auto& [k, pmap] : part.pad_positions) {
        if (k >= 0) num_shapes = std::max(num_shapes, static_cast<std::size_t>(k) + 1);
        eng.prepared_pad_entries_total += pmap.size();
    }
    eng.prepared_shape_offsets_total += part.shape_offsets.size();
    part.shape_offsets_vec.assign(num_shapes, std::nullopt);
    for (const auto& [k, pt] : part.shape_offsets) {
        if (k >= 0) part.shape_offsets_vec[static_cast<std::size_t>(k)] = pt;
    }
    const std::uint8_t base_s = part.base_side == "top" ? 0 : 1;
    part.shape_side_vec.assign(num_shapes, base_s);
    if (part.owner == CrossPart::Owner::Zone) {
        if (const auto sit = eng.in.geometry.shapes.find(part.sheet); sit != eng.in.geometry.shapes.end()) {
            for (std::size_t k = 1; k < sit->second.size() && k < num_shapes; ++k) {
                const auto& sh = sit->second[k];
                const bool primary = sh.top_off.count(part.ref) != 0;
                part.shape_side_vec[k] = (sh.side == "top") == primary ? 0 : 1;
            }
        }
    }
    part.pad_table.clear();
    for (const auto& [k, pmap] : part.pad_positions) {
        auto& sm = slot_lookup[i][k];
        for (const auto& [pname, pts] : pmap) {
            const int slot = static_cast<int>(part.pad_table.size());
            part.pad_table.push_back(pts);
            sm.emplace(pname, slot);
        }
    }
}

void index_cross_pins(Engine& eng, const SlotLookup& slot_lookup) {
    eng.prepared_pins_total = 0;
    for (auto& net : eng.cross_nets) {
        eng.prepared_pins_total += net.pins.size();
        for (auto& pin : net.pins) {
            const std::size_t num_shapes = eng.cross_parts[pin.part].shape_side_vec.size();
            pin.pad_slot_by_shape.assign(num_shapes, -2);
            for (const auto& [k, pmap] : slot_lookup[pin.part]) {
                if (k < 0 || static_cast<std::size_t>(k) >= num_shapes) continue;
                const auto hit = pmap.find(pin.pin);
                pin.pad_slot_by_shape[static_cast<std::size_t>(k)] = hit == pmap.end() ? -1 : hit->second;
            }
        }
    }
}

}

void Engine::build_cross_index() {
    sheet_to_id.clear();
    std::size_t next_id = 1;
    for (const auto& [sh, vec] : in.geometry.shapes) { (void)vec; register_sheet_id(sheet_to_id, next_id, sh); }
    for (const auto& [sh, idxs] : nets_by_sheet) { (void)idxs; register_sheet_id(sheet_to_id, next_id, sh); }
    for (const auto& part : cross_parts) {
        register_sheet_id(sheet_to_id, next_id, part.key);
        register_sheet_id(sheet_to_id, next_id, part.sheet);
    }
    cross_sheet_count = next_id;
    sheet_has_shapes.assign(cross_sheet_count, 0);
    sheet_shape_count.assign(cross_sheet_count, 0);
    for (const auto& [sh, vec] : in.geometry.shapes) {
        const std::size_t sid = sheet_to_id.at(sh);
        sheet_has_shapes[sid] = 1;
        sheet_shape_count[sid] = vec.size();
    }
    prepared_shape_offsets_total = 0;
    prepared_pad_entries_total = 0;
    SlotLookup slot_lookup(cross_parts.size());
    for (std::size_t i = 0; i < cross_parts.size(); ++i) index_cross_part(*this, i, next_id, slot_lookup);
    index_cross_pins(*this, slot_lookup);
    prepared_parts_size = cross_parts.size();
    prepared_nets_size = cross_nets.size();
    cross_index_ready = true;
}

bool Engine::cross_index_matches() const {
    if (!cross_index_ready || cross_parts.size() != prepared_parts_size
        || cross_nets.size() != prepared_nets_size) {
        return false;
    }
    std::size_t pins_total = 0;
    for (const auto& net : cross_nets) pins_total += net.pins.size();
    if (pins_total != prepared_pins_total) return false;
    std::size_t offsets_total = 0;
    std::size_t pads_total = 0;
    for (const auto& part : cross_parts) {
        offsets_total += part.shape_offsets.size();
        for (const auto& [k, pmap] : part.pad_positions) {
            (void)k;
            pads_total += pmap.size();
        }
    }
    return offsets_total == prepared_shape_offsets_total
        && pads_total == prepared_pad_entries_total;
}

void Engine::prepare_escape_rows() {
    escape_rows.clear();
    daughter_stitch_windows.clear();
    daughter_escape_corridors.clear();
    std::map<std::string, std::tuple<const ModuleConnectorGeom*, PcbCheckFootprintPtr, std::map<std::string, FloorplanPoint>>> conn_meta;
    for(const auto& sheet:in.sheets) {
        const auto& ref=sheet_role(in.roles,sheet.name).module_connector;
        if(ref.empty())continue;
        const auto jack=std::find_if(plan.som.js.begin(),plan.som.js.end(),[&](const auto& j){return j.ref==ref;});
        for(const auto& part:sheet.parts) {
            if(part.ref!=ref)continue;
            const auto key=resolved(part);
            if(!key||jack==plan.som.js.end())throw FloorplanError("missing current escape connector geometry: "+sheet.name);
            const auto& source=in.footprints.at(*key);
            const auto fp=pcb_check_footprint(source.source,sexpr_dumps(source.document),source.document);
            const auto contacts=pcb_escape_contact_geometry(*fp,&plan.accounting.quantization_engagements);
            std::set<std::string> netted;
            for(const auto& net:sheet.nets)for(const auto& pin:net.pins)if(pin.ref==ref)
                netted.insert(pin.pin);
            std::map<std::string,FloorplanPoint> pad_positions;
            for(const auto& p:fp->pads)if(!std::get<0>(p).empty())
                pad_positions[std::get<0>(p)]={std::get<2>(p),std::get<3>(p)};
            if(in.project.daughter_mode) {
                conn_meta[ref]={&*jack,fp,pad_positions};
                Box4 ec = pcb_escape_corridor_board(*fp, jack->x, jack->y, jack->turn,
                                                    &plan.accounting.quantization_engagements);
                if (fp->bbox) {
                    const Box4 cb = corridor_board_rect(*fp->bbox, jack->x, jack->y, jack->turn,
                                                        &plan.accounting.quantization_engagements);
                    ec = {std::min(ec.x0, cb.x0), std::min(ec.y0, cb.y0),
                          std::max(ec.x1, cb.x1), std::max(ec.y1, cb.y1)};
                }
                daughter_escape_corridors.push_back(ec);
            }
            std::map<int,std::vector<double>> rows;
            for(const auto& [pad,xy]:pad_positions)if(netted.count(pad)) {
                const int row=pad_row_sign(xy.second,.5);
                if(row)rows[row].push_back(xy.first);
            }
            for(const auto& [row,positions]:rows){
                const auto [lo,hi]=std::minmax_element(positions.begin(),positions.end());
                escape_rows.push_back({"escape:"+ref+(row>0?":S":":N"),{jack->x,jack->y},
                    jack->turn,*lo,*hi,row,contacts});
            }
        }
    }
    if(in.project.daughter_mode && !in.return_path_violations.empty()) {
        const double seat = layout::constants::daughter_stitch_seat_half_mm.value;
        for(const auto& [vref, vpad] : in.return_path_violations) {
            const auto mit = conn_meta.find(vref);
            if(mit == conn_meta.end()) continue;
            const auto& [jack, fp, pads] = mit->second;
            (void)fp;
            const auto pit = pads.find(vpad);
            if(pit == pads.end()) continue;
            const Box4 local_win{pit->second.first - seat, -seat,
                                 pit->second.first + seat, seat};
            daughter_stitch_windows.push_back(corridor_board_rect(local_win, jack->x, jack->y, jack->turn));
        }
    }
}
std::vector<std::pair<std::string,Box4>> Engine::current_escape_corridors() {
    auto result=in.compose.corridors; // Explicit caller constraints, never generated history.
    for(const auto& row:escape_rows){
        const auto x=in.origin.first+plan.som_x+row.offset.first;
        const auto y=in.origin.second+plan.som_y+row.offset.second;
        const auto box=pcb_escape_row_corridor(row.contacts,row.lo,row.hi,row.row,x,y,row.rotation,
            &plan.accounting.quantization_engagements);
        result.emplace_back(row.name,Box4{box.x0-in.origin.first,box.y0-in.origin.second,
                                         box.x1-in.origin.first,box.y1-in.origin.second});
    }
    return result;
}

namespace {
void add_hoisted_quantization(QuantizationCounts& counts, std::size_t*& slot, const std::string& label) {
    if (!slot) {
        auto [it, inserted] = counts.emplace(label, 0);
        (void)inserted;
        slot = &it->second;
    }
    if (*slot == std::numeric_limits<std::size_t>::max()) {
        throw std::overflow_error("quantization counter overflow: " + label);
    }
    ++(*slot);
}

double est_pos_prec(Engine& eng, std::size_t*& slot, double value) {
    static const std::string label = "estimate_position_precision";
    add_hoisted_quantization(eng.plan.accounting.quantization_engagements, slot, label);
    return estimate_position_precision(value);
}

double est_pad_prec(Engine& eng, std::size_t*& slot, double value) {
    static const std::string label = "estimate_pad_precision";
    add_hoisted_quantization(eng.plan.accounting.quantization_engagements, slot, label);
    return estimate_pad_precision(value);
}

std::vector<std::optional<FloorplanPoint>> compute_fallback_positions(
    Engine& eng, const std::map<std::string, const FloorplanBlock*>& by_name,
    const std::map<std::string, int>& selected, std::size_t*& pos_slot) {
    const std::array<FloorplanPoint, 4> corners{{{mh_inset, mh_inset}, {eng.plan.board_w - mh_inset, mh_inset},
        {eng.plan.board_w - mh_inset, eng.plan.board_h - mh_inset}, {mh_inset, eng.plan.board_h - mh_inset}}};
    const auto [rw, rh, cols, rows] = under_module_grid(
        eng.plan.som.w, eng.plan.som.h, eng.plan.dec_count, dec_inset, &eng.plan.accounting.quantization_engagements);
    std::vector<std::optional<FloorplanPoint>> positions(eng.cross_parts.size());
    for (std::size_t i = 0; i < eng.cross_parts.size(); ++i) {
        const auto& part = eng.cross_parts[i];
        double x = 0, y = 0;
        if (part.owner == CrossPart::Owner::Zone) {
            const auto block = by_name.find(part.key);
            if (block == by_name.end()) continue;
            const int k = get(selected, part.key);
            auto d = part.offset;
            if (k) {
                const auto prepared = part.shape_offsets.find(k);
                if (prepared == part.shape_offsets.end())
                    throw FloorplanError("floorplan: selected shape " + std::to_string(k) + " of " + part.sheet
                                         + " has no prepared geometry for " + part.ref);
                d = prepared->second;
            }
            x = est_pos_prec(eng, pos_slot, est_pos_prec(eng, pos_slot, eng.in.origin.first + block->second->x) + d.first);
            y = est_pos_prec(eng, pos_slot, est_pos_prec(eng, pos_slot, eng.in.origin.second + block->second->y) + d.second);
        } else if (part.owner == CrossPart::Owner::SomJack) {
            x = eng.in.origin.first + eng.plan.som_x + part.offset.first;
            y = eng.in.origin.second + eng.plan.som_y + part.offset.second;
        } else if (part.owner == CrossPart::Owner::Decoupling) {
            x = est_pos_prec(eng, pos_slot, eng.in.origin.first + eng.plan.som_x + dec_inset + rw * (part.owner_index % cols + .5) / cols);
            y = est_pos_prec(eng, pos_slot, eng.in.origin.second + eng.plan.som_y + dec_inset + rh * (part.owner_index / cols + .5) / rows);
        } else {
            x = eng.quantize("fixed_part_grid", eng.in.origin.first + corners[part.owner_index].first);
            y = eng.quantize("fixed_part_grid", eng.in.origin.second + corners[part.owner_index].second);
        }
        const auto pb = eng.connector_pad_boxes.find(part.ref);
        if (pb != eng.connector_pad_boxes.end()) {
            const auto& e = eng.in.geometry.conn_edge.at(part.ref);
            if (e == "N") y = est_pos_prec(eng, pos_slot, eng.in.origin.second + edge_pad_clear - pb->second.y0);
            else if (e == "S") y = est_pos_prec(eng, pos_slot, eng.in.origin.second + eng.plan.board_h - edge_pad_clear - pb->second.y1);
            else if (e == "W") x = est_pos_prec(eng, pos_slot, eng.in.origin.first + edge_pad_clear - pb->second.x0);
            else if (e == "E") x = est_pos_prec(eng, pos_slot, eng.in.origin.first + eng.plan.board_w - edge_pad_clear - pb->second.x1);
        }
        positions[i] = FloorplanPoint{x, y};
    }
    return positions;
}

void populate_indexed_blocks(Engine& eng, const std::vector<const FloorplanBlock*>& blocks) {
    eng.est_block_by_sheet.assign(eng.cross_sheet_count, nullptr);
    eng.est_sel_by_sheet.assign(eng.cross_sheet_count, 0);
    for (const auto* b : blocks) {
        const auto sit = eng.sheet_to_id.find(b->name);
        if (sit == eng.sheet_to_id.end()) {
            if (b->shape_idx) {
                const auto variants = eng.in.geometry.shapes.find(b->name);
                if (variants != eng.in.geometry.shapes.end()
                    && (b->shape_idx < 0 || static_cast<std::size_t>(b->shape_idx) >= variants->second.size()))
                    throw FloorplanError("floorplan: shape index out of range for " + b->name);
            }
            continue;
        }
        const std::size_t sid = sit->second;
        if (b->shape_idx && eng.sheet_has_shapes[sid]
            && (b->shape_idx < 0 || static_cast<std::size_t>(b->shape_idx) >= eng.sheet_shape_count[sid])) {
            throw FloorplanError("floorplan: shape index out of range for " + b->name);
        }
        eng.est_block_by_sheet[sid] = b;
        if (b->shape_idx) eng.est_sel_by_sheet[sid] = b->shape_idx;
    }
}

void compute_indexed_positions(Engine& eng, std::size_t*& pos_slot) {
    const std::array<FloorplanPoint, 4> corners{{{mh_inset, mh_inset}, {eng.plan.board_w - mh_inset, mh_inset},
        {eng.plan.board_w - mh_inset, eng.plan.board_h - mh_inset}, {mh_inset, eng.plan.board_h - mh_inset}}};
    const auto [rw, rh, cols, rows] = under_module_grid(
        eng.plan.som.w, eng.plan.som.h, eng.plan.dec_count, dec_inset, &eng.plan.accounting.quantization_engagements);
    eng.est_positions.assign(eng.cross_parts.size(), std::nullopt);
    for (std::size_t i = 0; i < eng.cross_parts.size(); ++i) {
        const auto& part = eng.cross_parts[i];
        double x = 0, y = 0;
        if (part.owner == CrossPart::Owner::Zone) {
            const FloorplanBlock* blk = eng.est_block_by_sheet[part.key_sheet_id];
            if (!blk) continue;
            const int k = eng.est_sel_by_sheet[part.key_sheet_id];
            auto d = part.offset;
            if (k != 0) {
                if (k < 0 || static_cast<std::size_t>(k) >= part.shape_offsets_vec.size()
                    || !part.shape_offsets_vec[static_cast<std::size_t>(k)]) {
                    throw FloorplanError("floorplan: selected shape " + std::to_string(k)
                                         + " of " + part.sheet + " has no prepared geometry for " + part.ref);
                }
                d = *part.shape_offsets_vec[static_cast<std::size_t>(k)];
            }
            x = est_pos_prec(eng, pos_slot, est_pos_prec(eng, pos_slot, eng.in.origin.first + blk->x) + d.first);
            y = est_pos_prec(eng, pos_slot, est_pos_prec(eng, pos_slot, eng.in.origin.second + blk->y) + d.second);
        } else if (part.owner == CrossPart::Owner::SomJack) {
            x = eng.in.origin.first + eng.plan.som_x + part.offset.first;
            y = eng.in.origin.second + eng.plan.som_y + part.offset.second;
        } else if (part.owner == CrossPart::Owner::Decoupling) {
            x = est_pos_prec(eng, pos_slot, eng.in.origin.first + eng.plan.som_x + dec_inset + rw * (part.owner_index % cols + .5) / cols);
            y = est_pos_prec(eng, pos_slot, eng.in.origin.second + eng.plan.som_y + dec_inset + rh * (part.owner_index / cols + .5) / rows);
        } else {
            x = eng.quantize("fixed_part_grid", eng.in.origin.first + corners[part.owner_index].first);
            y = eng.quantize("fixed_part_grid", eng.in.origin.second + corners[part.owner_index].second);
        }
        if (part.conn_edge_dir == 1) y = est_pos_prec(eng, pos_slot, eng.in.origin.second + edge_pad_clear - part.conn_pad_box.y0);
        else if (part.conn_edge_dir == 2) y = est_pos_prec(eng, pos_slot, eng.in.origin.second + eng.plan.board_h - edge_pad_clear - part.conn_pad_box.y1);
        else if (part.conn_edge_dir == 3) x = est_pos_prec(eng, pos_slot, eng.in.origin.first + edge_pad_clear - part.conn_pad_box.x0);
        else if (part.conn_edge_dir == 4) x = est_pos_prec(eng, pos_slot, eng.in.origin.first + eng.plan.board_w - edge_pad_clear - part.conn_pad_box.x1);
        eng.est_positions[i] = FloorplanPoint{x, y};
    }
}

double evaluate_indexed_net(Engine& eng, std::size_t index, bool score, std::size_t*& pad_slot) {
    const auto& net = eng.cross_nets[index];
    eng.est_flags.clear();
    eng.est_points.clear();
    for (const auto& pin : net.pins) {
        if (!eng.est_positions[pin.part]) continue;
        const auto& p = eng.cross_parts[pin.part];
        const int k = eng.est_sel_by_sheet[p.sheet_id];
        if (k < 0 || static_cast<std::size_t>(k) >= pin.pad_slot_by_shape.size()) {
            throw std::out_of_range("pad_positions");
        }
        const int slot = pin.pad_slot_by_shape[static_cast<std::size_t>(k)];
        if (slot == -2) throw std::out_of_range("pad_positions");
        if (slot < 0) continue;
        int local_id = eng.est_net_sheet_local[p.sheet_id];
        if (local_id < 0) {
            local_id = static_cast<int>(eng.est_flags.size());
            eng.est_net_sheet_local[p.sheet_id] = local_id;
            eng.est_touched_sheets.push_back(p.sheet_id);
            eng.est_flags.push_back(0);
        }
        const int side = (k != 0 && p.owner == CrossPart::Owner::Zone)
            ? p.shape_side_vec.at(static_cast<std::size_t>(k))
            : p.shape_side_vec[0];
        if (side) eng.est_flags[static_cast<std::size_t>(local_id)] = 1;
        const auto& pos = *eng.est_positions[pin.part];
        for (const auto& [rx, ry] : p.pad_table[static_cast<std::size_t>(slot)]) {
            eng.est_points.emplace_back(est_pad_prec(eng, pad_slot, pos.first + rx),
                                        est_pad_prec(eng, pad_slot, pos.second + ry), local_id, side);
        }
    }
    for (const std::size_t sid : eng.est_touched_sheets) eng.est_net_sheet_local[sid] = -1;
    eng.est_touched_sheets.clear();
    if (!score) return 0.0;
    auto& memo = eng.cross_cost_memo[index];
    if (!memo.valid || memo.via_cost != net.via_cost || memo.flags != eng.est_flags || memo.points != eng.est_points) {
        const double value = cross_net_cost(eng.est_points, net.via_cost, eng.est_flags);
        memo.points = eng.est_points;
        memo.flags = eng.est_flags;
        memo.via_cost = net.via_cost;
        memo.value = value;
        memo.valid = true;
    }
    return memo.value;
}
double evaluate_fallback_net(Engine& eng, std::size_t index, bool score,
                             const std::vector<std::optional<FloorplanPoint>>& positions,
                             const std::map<std::string, int>& selected,
                             std::size_t*& pad_slot) {
    const auto& net = eng.cross_nets[index];
    std::map<std::string, int> sheet_ids;
    std::vector<std::uint8_t> flags;
    std::vector<std::tuple<double, double, int, int>> points;
    for (const auto& pin : net.pins) {
        if (!positions[pin.part]) continue;
        const auto& p = eng.cross_parts[pin.part];
        const auto& pad_by_name = p.pad_positions.at(get(selected, p.sheet));
        const auto pad = pad_by_name.find(pin.pin);
        if (pad == pad_by_name.end()) continue;
        const auto added = sheet_ids.emplace(p.sheet, static_cast<int>(sheet_ids.size()));
        if (added.second) flags.push_back(0);
        int side = p.base_side == "top" ? 0 : 1;
        const auto chosen = selected.find(p.sheet);
        if (p.owner == CrossPart::Owner::Zone && chosen != selected.end()) {
            const auto& shape = eng.in.geometry.shapes.at(p.sheet).at(chosen->second);
            const bool primary = shape.top_off.count(p.ref) != 0;
            side = (shape.side == "top") == primary ? 0 : 1;
        }
        if (side) flags.at(static_cast<std::size_t>(added.first->second)) = 1;
        for (const auto& [rx, ry] : pad->second) {
            points.emplace_back(est_pad_prec(eng, pad_slot, positions[pin.part]->first + rx),
                                est_pad_prec(eng, pad_slot, positions[pin.part]->second + ry),
                                added.first->second, side);
        }
    }
    if (!score) return 0.0;
    auto& memo = eng.cross_cost_memo[index];
    if (!memo.valid || memo.via_cost != net.via_cost || memo.flags != flags || memo.points != points) {
        const double value = cross_net_cost(points, net.via_cost, flags);
        memo.points = std::move(points);
        memo.flags = std::move(flags);
        memo.via_cost = net.via_cost;
        memo.value = value;
        memo.valid = true;
    }
    return memo.value;
}
}

double Engine::estimate(const std::vector<const FloorplanBlock*>& blocks, const std::string& only_sheet) {
    return evaluate_estimate(blocks, only_sheet, true).value();
}

std::optional<double> Engine::evaluate_estimate_fallback(
    const std::vector<const FloorplanBlock*>& blocks,
    const std::string& only_sheet, bool score) {
    std::size_t* pos_slot = nullptr;
    std::size_t* pad_slot = nullptr;
    std::map<std::string, const FloorplanBlock*> by_name;
    std::map<std::string, int> selected;
    for (const auto* b : blocks) {
        by_name[b->name] = b;
        if (b->shape_idx) {
            const auto variants = in.geometry.shapes.find(b->name);
            if (variants != in.geometry.shapes.end()
                && (b->shape_idx < 0 || static_cast<std::size_t>(b->shape_idx) >= variants->second.size()))
                throw FloorplanError("floorplan: shape index out of range for " + b->name);
            selected[b->name] = b->shape_idx;
        }
    }
    const auto positions = compute_fallback_positions(*this, by_name, selected, pos_slot);
    std::vector<std::size_t> net_indices;
    if (only_sheet.empty()) { net_indices.resize(cross_nets.size()); std::iota(net_indices.begin(), net_indices.end(), 0); }
    else net_indices = get(nets_by_sheet, only_sheet);
    if (score) cross_cost_memo.resize(cross_nets.size());
    double cross = 0;
    for (const auto index : net_indices) {
        cross += evaluate_fallback_net(*this, index, score, positions, selected, pad_slot);
    }
    if (!score) return std::nullopt;
    observe_floorplan_experiment_estimate(in.experiment.get(), cross, only_sheet.empty());
    return cross;
}

std::optional<double> Engine::evaluate_estimate(const std::vector<const FloorplanBlock*>& blocks,
                                               const std::string& only_sheet, bool score) {
    if (!cross_index_matches()) {
        return evaluate_estimate_fallback(blocks, only_sheet, score);
    }
    std::size_t* pos_slot = nullptr;
    std::size_t* pad_slot = nullptr;
    populate_indexed_blocks(*this, blocks);
    compute_indexed_positions(*this, pos_slot);
    if (est_net_sheet_local.size() != cross_sheet_count) {
        est_net_sheet_local.assign(cross_sheet_count, -1);
    } else {
        for (const std::size_t sid : est_touched_sheets) est_net_sheet_local[sid] = -1;
    }
    est_touched_sheets.clear();
    if (score) cross_cost_memo.resize(cross_nets.size());
    double cross = 0;
    if (only_sheet.empty()) {
        for (std::size_t index = 0; index < cross_nets.size(); ++index) {
            cross += evaluate_indexed_net(*this, index, score, pad_slot);
        }
    } else if (const auto it = nets_by_sheet.find(only_sheet); it != nets_by_sheet.end()) {
        for (const std::size_t index : it->second) {
            cross += evaluate_indexed_net(*this, index, score, pad_slot);
        }
    }
    if (!score) return std::nullopt;
    observe_floorplan_experiment_estimate(in.experiment.get(), cross, only_sheet.empty());
    return cross;
}
double Engine::estimate() {
    std::vector<const FloorplanBlock*> all;
    for (const auto* b:blocks()) all.push_back(b);
    return estimate(all);
}
}  // namespace schgen::floorplan_detail
