#include "schgen/board_policy.hpp"

namespace schgen {
ManufacturingPipelineInput native_board_pipeline_metadata(){
    ManufacturingPipelineInput out;
    // Reviewed against Placer::seed/build/checkpoint, not discovered from events.
    out.stages={
        {"zone_pack","board","Native template feasibility, per-zone fanout reservation and shape registration; infeasible contracts fail","Construct local two-sided zone geometry",true,false},
        {"plan_lattice","board","Occupancy separation, pair recheck, composition legalizer and LAW-5 estimate","Search the outline and place subsystem blocks",true,false},
        {"shape_bind","board","Chosen shape index must exist; mirror documents and side membership rebind without moving poses","Apply the plan's registered shape choices",false,false},
        {"step3_emission","board","Exact plan origin plus zone offsets; emitted geometry is independently verified later","Seed board-frame MH, SoM, zone and decoupling poses",true,true},
        {"l4_pull","board","Bottom/THT/corridor collision set, foreign D13 floors, board margin and dispersion cap","Rigid SoM-ward pull of bottom passive clusters",true,true},
        {"edge_seat","board","Connector pad-flush axis only; final mechanical gate judges the emitted result","Seat off-board connectors at the board edge",true,true},
        {"breathe","board","Every snapped commit rechecks collision and leash; dispersion failure reverts the sheet, or the complete pass in compact mode to preserve cross-face reservations","Spread starved movable IC groups into free space",true,true},
        {"refit_facing","board","Final placement-flow, contract and DRC gates independently check the rigid turn","Turn a downstream contracted zone only when facing requires it",true,true},
        {"reorder","board","Identical footprint/rotation/side slot permutation; strict crossing-count improvement","Uncross interchangeable parts without changing occupied geometry",true,true},
        {"corridor_eviction","board","Post-gridified corridor collision, bottom/THT/edge and foreign D13 checks; counted failures","Evict bottom strays from the final DF40 stitch corridors",true,true},
        {"instantiate","board","Always-on checkpoint rejects movement of any existing board-frame part","Project frozen poses into footprint instances",false,true},
        {"emission_frame","page","Origin translation plus registered fixed-part grid; same grid used for corridor prediction","Establish the emitted page-frame snapshot including fiducials",true,true},
        {"escape_copper","page","Always-on checkpoint forbids footprint movement; final return-stitch/escape gates","Derive return stitching and lane copper from frozen footprints",false,true}};
    // These labels/stages are exact registry keys. Descriptions describe the
    // actual native producers, not historical recorded board populations.
    out.fallbacks={
        {"interior_reseat_incoming_shape_trial","plan_lattice","One alternative incoming-shape nearest-position query after all original victim/pose trials fail; every executed query is retained."},
        {"interior_reseat_shape_retry","plan_lattice","One opt-in full victim-shape strategy after the original pose portfolio failed; retain all work and final gates."},
        {"interior_reseat_shape_trial","plan_lattice","One actual alternative victim-shape relocation query after its original shape failed; retain rejected and successful queries."},
        {"interior_reseat_pair_trial","plan_lattice","One failure-only two-interior-block relocation trial after single-block strategies fail; both reseating orders count."},
        {"interior_reseat_pair_rejected","plan_lattice","One completed two-block relocation trial failed; restore participant geometry, occupancy, centres and side offers while retaining actual work."},
        {"interior_reseat_pair_recovered","plan_lattice","One two-block relocation trial seated the incoming and both displaced blocks without relaxing placement constraints."},
        {"interior_reseat_pair_pose_search","plan_lattice","One bounded first-victim position query after the nearest two-victim relocation blocked the second victim."},
        {"interior_reseat_pair_pose_trial","plan_lattice","One actual alternative first-victim pose followed by a second-victim reseating query; retain rejected work."},
        {"interior_reseat_pair_pose_budget","plan_lattice","A first-victim position query exhausted its frontier budget; this is not proof of infeasibility."},
        {"interior_reseat_pair_pose_cap","plan_lattice","A first-victim position query reached its result cap; unvisited positions remain possible."},
        {"interior_reseat_pair_pose_recovered","plan_lattice","An alternative first-victim pose seated the second victim without relaxing physical constraints."},
        {"interior_reseat_pose_search","plan_lattice","One opt-in victim reconsideration after every ordinary victim trial failed; counts even when incoming seating or bounded enumeration fails."},
        {"interior_reseat_pose_trial","plan_lattice","One executed alternative incoming pose and fixed-shape victim relocation trial. Rejected and accepted trials are retained."},
        {"interior_reseat_pose_budget","plan_lattice","A bounded alternative-position query exhausted its frontier budget. This is not proof that the remaining domain is infeasible."},
        {"interior_reseat_pose_cap","plan_lattice","A bounded alternative-position query stopped at its result limit without proving the remaining domain exhausted."},
        {"interior_reseat_pose_resume","plan_lattice","One capped full-attempt replay after downstream failure, reconsidering the first alternative-pose recovery. Preserve all executed work and final gates."},
        {"interior_reseat_pose_hint","plan_lattice","A previously successful continuation ordinal was tried ahead of ascending retries after ordinary failure. Advisory ordering only; all geometry and acceptance checks run again."},
        {"legalize_joint_retry","plan_lattice","One opt-in joint separation search after existing composer strategies fail."},
        {"legalize_neighbour_retry","plan_lattice","One failure-only interior-neighbour translation retry with explicit joint search budget. Hardware-fixed obstacles and all final checks remain; record failed and successful attempts."},
        {"legalize_joint_domain_probe","plan_lattice","One bounded unary axis solve testing a directional choice against walls and hard edges alone."},
        {"legalize_joint_domain_reject","plan_lattice","One directional choice excluded by an actual unary negative cycle; unprobed choices remain eligible."},
        {"legalize_joint_state","plan_lattice","One visited joint separation assignment, including rejected work."},
        {"legalize_joint_axis","plan_lattice","One actual axis solver invocation in joint separation search."},
        {"legalize_joint_axis_reuse","plan_lattice","One invocation-local reuse of an identical axis problem, including its cycle certificate; no solver work fabricated."},
        {"legalize_joint_proposal","plan_lattice","One two-axis proposal submitted to existing hard-term, geometry and output-grid gates."},
        {"legalize_joint_reject","plan_lattice","One proposal rejected by final qualification; no invented negative-cycle pruning."},
        {"legalize_joint_budget","plan_lattice","Joint separation search omitted unexplored states at its generation cap; not an infeasibility proof."},
        {"interior_reseat_pose_skip","plan_lattice","One locally feasible recovery choice skipped during deterministic replay of the first recovery. This is a branch exclusion, not a geometry rejection."},
        {"interior_failed_first_retry","plan_lattice","One opt-in failed-block-first restart of an explicit order; count every attempt and retain rejected work without weakening geometry or hard terms."},
        {"interior_shape_choice_replay","plan_lattice","One failure-only full packing attempt with an alternative legal shape-choice prefix; all geometry and hardware gates remain active."},
        {"interior_shape_choice_hint","plan_lattice","Promote an already generated previously successful prefix; no cached geometry acceptance or frontier pruning."},
        {"interior_shape_choice_budget","plan_lattice","Unexplored shape-choice prefixes remain after a failed bounded replay search; no infeasibility claim."},
        {"facing_replan_retry","plan_lattice","One multiscale strict-facing replan after a resolved final facing failure; retain valid incumbents and all prior model/screening work, including failed retries."},
        {"legalize_reservation_retry","plan_lattice","One failure-only child-reservation geometry solve. Count every attempt; retain all earlier work and exact final collision gates."},
        {"legalize_facing_retry","plan_lattice","One failure-only strict-facing projection solve. Count every attempt; preserve accepted incumbents and final exact gates."},
        {"contract_group_orientation_retry","plan_lattice","One opt-in suffix orientation expansion after typed packing infeasibility. Preserve failed work, count attempts even on rejection, never replace a successful initial plan."},
        {"edge_geometry_replan_retry","plan_lattice","Full model rebuilds after a typed selected-edge geometry mismatch, each regenerating zones from the edge assignments and order the packer chose, up to edge_replan_rounds. Preserve the first attempt's receipt and require all final geometry and hardware gates; the last mismatch propagates."},
        {"edge_run_translation","plan_lattice","Opt-in bounded translation repaired an invalid edge arrangement. Count all applied repairs, including later rejected candidates; no clearance waiver."},
        {"screened_incumbent_retained","plan_lattice","Final refinement failed or worsened the screened layout. Restore the actual incumbent and side offers; retain all trial accounting and re-evaluate its estimate."},
        {"legalize_only_compaction","plan_lattice","Compact placement broke a pair floor; retain the rechecked legalize-only candidate. Count each affected compact-pack invocation."},
        {"seat_node_budget","zone_pack","Template DFS exhausted its node budget without finding a placement; the widening search may retry. This is not proof that the pad is infeasible."},
        {"cand_cap_truncated","zone_pack","Ranked candidate list exceeded its cap; discard the tail and count this truncating generation call."},
        {"thermal_via_lattice","emission","A preferred thermal via site was blocked; a checked lattice candidate supplied the via. Count each such via."},
        {"bottom_variant_contract_reject","zone_pack","An eligible bottom variant failed its mirrored contract or required lifting a load-bearing contract member; do not offer that shape."},
        {"corridor_evict_moved","corridor_eviction","One event per part whose pose changes in an accepted final-frame DF40 corridor repair, including members of a rigid owned group. Executed relocations remain counted if a later failure rolls the invocation back."},
        {"thermal_repair_trial","corridor_eviction","One emitted-grid independent or contract-group movement trial to recover preferred thermal capacity; count rejected work."},
        {"thermal_repair_rejected","corridor_eviction","One thermal recovery trial rejected by complete movement legality or lack of strict capacity improvement."},
        {"thermal_repair_moved","corridor_eviction","One accepted movement strictly improves preferred capacity without reducing any subject or relaxing hardware checks."},
        {"corridor_stray_unmovable","corridor_eviction","A final-frame DF40 corridor obstruction has no permitted legal exit or remains after repair. Default retains the stray for escape coexistence proof or failure; compact rejects explicitly and rolls geometry back. Malformed input and accounting errors are not this fallback."},
        {"punch_free_plan_rejected","plan_lattice","The free-punch candidate was infeasible or failed strict area/estimate improvement; retain the conservative plan and its fallback snapshot."},
        {"interior_reseat_retry","plan_lattice","Bounded eviction and reseating found a legal interior placement after greedy seating failed. Count successful retry episodes across all candidates."},
        {"assembly_generation_failed","assembly_docs","Current-board assembly generation threw; the pipeline must fail and must not treat an older document as current evidence."}};
    NativeQuantizations q;register_native_quantizations(q);
    for(const auto& d:q.declarations())out.quantization.push_back({d.name,d.value,d.proof_class,d.basis});
    return out;
}
std::vector<CppAuditSource> native_board_policy_audit_sources(){
    // Deliberate, repository-relative scope. No regex discovery, scanner-output
    // registration, directory allowlist or baseline suppression is used here.
    std::vector<CppAuditSource> out;
    for(const auto* name:{
        "core/quantize.cpp","audit/native_audit_quantize.cpp","core/precision_ops.cpp","placement/occupancy_precision.cpp","placement/legalize_precision.cpp","core/stage_precision.cpp","placement/placement_precision.cpp","core/output_precision.cpp","placement/pack_precision.cpp","placement/pack_geometry_precision.cpp","placement/pack_search_precision.cpp","placement/pack_plain_precision.cpp","placement/pack_grid_precision.cpp",
        "placement/floorplan_internal.hpp","placement/floorplan_geometry.cpp","placement/floorplan_cross.cpp",
        "placement/floorplan_pack_internal.hpp","placement/floorplan_pack.cpp","placement/floorplan_pack_edges.cpp","placement/floorplan_pack_seat.cpp","placement/floorplan_pack_reseat.cpp","placement/floorplan_pack_legalize.cpp","placement/edge_translation_internal.hpp","placement/floorplan_compose.cpp","placement/floorplan_build.cpp",
        "placement/floorplan_svg.cpp","placement/floorplan_md.cpp","placement/floorplan_ledger.cpp",
        "placement/pcb_stage_internal.hpp","placement/pcb_stage_geometry.cpp","placement/pcb_stage_search.cpp",
        "placement/pcb_stage_power.cpp","placement/pcb_stage_zone.cpp","placement/pcb_placement_internal.hpp",
        "placement/pcb_placement_inputs.cpp","placement/pcb_placement_pack.cpp","placement/pcb_placement_variants.cpp",
        "placement/pcb_placement_zones.cpp","placement/pcb_placement_model.cpp","placement/pcb_placement_moves_internal.hpp","placement/pcb_placement_moves.cpp","placement/pcb_placement_moves_geom.cpp","placement/pcb_placement_moves_thermal.cpp","placement/pcb_placement_moves_evict.cpp","placement/pcb_placement_moves_refit.cpp","placement/pcb_owned_groups.cpp","placement/pcb_owned_groups_adapter.cpp",
        "placement/pcb_placement_breathe.cpp","placement/pcb_placement_build.cpp","pcb/pcb_escape_internal.hpp",
        "pcb/pcb_escape_copper.cpp","pcb/pcb_escape_plan.cpp","pcb/pcb_escape_model.cpp","pcb/pcb_escape_triage.cpp",
        "pcb/pcb_embed.cpp","pcb/pcb_emit.cpp","pcb/pcb_project.cpp",
        "pcb/pcb_silk_internal.hpp","pcb/pcb_silk.cpp","pcb/pcb_silk_geom.cpp","pcb/pcb_silk_obstacles.cpp","pcb/pcb_silk_clip.cpp","pcb/pcb_silk_gr_text.cpp","pcb/pcb_silk_descriptors.cpp","pcb/pcb_silk_sanitize.cpp",
        "placement/legalize_split_internal.hpp","placement/legalize.cpp","placement/legalize_geometry.cpp","placement/legalize_eval.cpp","placement/legalize_graph.cpp","placement/legalize_descend.cpp",
        "placement/occupancy.cpp","placement/occupancy_axis_order_internal.hpp",
        "placement/pack_split_internal.hpp","placement/pack.cpp","placement/pack_shelf.cpp","placement/pack_via.cpp","placement/pack_seat.cpp","placement/pack_ladder.cpp","placement/pack_grid.cpp","placement/pack_geom.cpp","placement/pack_xform.cpp","placement/pack_parts.cpp","placement/pack_cluster.cpp",
        "placement/pack_edges.cpp","placement/pack_anchor.cpp","placement/pack_refine.cpp",
        "placement/ratsnest_gate.cpp","core/accurate_norm.hpp","pcb/pcb_checks_placement.cpp"})out.push_back({std::string("tool/src/")+name});
    for(const auto* name:{"floorplan.hpp","ratsnest_gate.hpp","pack.hpp","occupancy.hpp",
        "legalize.hpp","pack_edges.hpp","pack_anchor.hpp","pack_refine.hpp","pcb_stage_templates.hpp",
        "quantize.hpp","board_decision_policy.hpp"})
        out.push_back({std::string("tool/include/schgen/")+name});
    return out;
}
}
