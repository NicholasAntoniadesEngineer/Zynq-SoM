cmake_minimum_required(VERSION 3.18)
project(schgen_native LANGUAGES CXX)
set_source_files_properties(src/placement/legalize.cpp src/placement/legalize_geometry.cpp src/placement/legalize_eval.cpp src/placement/legalize_graph.cpp src/placement/legalize_descend.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
set_source_files_properties(src/catalog/part_import_symbol.cpp src/catalog/part_import_footprint.cpp
    PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(SCHGEN_PERF_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/../perf.json" CACHE FILEPATH "Single hardware performance config JSON")
set(SCHGEN_USE_MIMALLOC "AUTO" CACHE STRING "Allocator override mode: AUTO, ON, or OFF")
set(SCHGEN_PGO_MODE "OFF" CACHE STRING "Profile-guided optimization mode: OFF, AUTO, GENERATE, or USE")
set(SCHGEN_PGO_PROFILE "" CACHE FILEPATH "Path to merged PGO profile (.profdata for Clang, profile directory for GCC)")
set(SCHGEN_PERF_PGO "off")
set(SCHGEN_PERF_ALLOCATOR "system")
if(SCHGEN_PERF_CONFIG AND EXISTS "${SCHGEN_PERF_CONFIG}")
    file(READ "${SCHGEN_PERF_CONFIG}" SCHGEN_PERF_JSON)
    string(JSON SCHGEN_PERF_PROFILE ERROR_VARIABLE _perf_err GET "${SCHGEN_PERF_JSON}" "profile")
    string(JSON SCHGEN_PERF_CPU_ARCH ERROR_VARIABLE _perf_err GET "${SCHGEN_PERF_JSON}" "build" "cpu_arch")
    string(JSON SCHGEN_PERF_THIN_LTO ERROR_VARIABLE _perf_err GET "${SCHGEN_PERF_JSON}" "build" "thin_lto")
    string(JSON _perf_pgo ERROR_VARIABLE _perf_pgo_err GET "${SCHGEN_PERF_JSON}" "build" "pgo")
    if(NOT _perf_pgo_err AND _perf_pgo)
        set(SCHGEN_PERF_PGO "${_perf_pgo}")
    endif()
    string(JSON _perf_alloc ERROR_VARIABLE _perf_alloc_err GET "${SCHGEN_PERF_JSON}" "build" "allocator")
    if(NOT _perf_alloc_err AND _perf_alloc)
        set(SCHGEN_PERF_ALLOCATOR "${_perf_alloc}")
    endif()
    if(SCHGEN_PERF_CPU_ARCH STREQUAL "native")
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64|ARM64")
            add_compile_options(-mcpu=native)
        else()
            add_compile_options(-march=native)
        endif()
    elseif(SCHGEN_PERF_CPU_ARCH AND NOT SCHGEN_PERF_CPU_ARCH STREQUAL "portable")
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64|ARM64")
            add_compile_options("-mcpu=${SCHGEN_PERF_CPU_ARCH}")
        else()
            add_compile_options("-march=${SCHGEN_PERF_CPU_ARCH}")
        endif()
    endif()
    if(SCHGEN_PERF_THIN_LTO STREQUAL "ON" OR SCHGEN_PERF_THIN_LTO STREQUAL "true")
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            add_compile_options($<$<CONFIG:Release>:-flto=thin>)
            add_link_options($<$<CONFIG:Release>:-flto=thin>)
        elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            add_compile_options($<$<CONFIG:Release>:-flto=auto>)
            add_link_options($<$<CONFIG:Release>:-flto=auto>)
        endif()
    endif()
    message(STATUS "Perf config: ${SCHGEN_PERF_PROFILE} (${SCHGEN_PERF_CONFIG}, cpu_arch=${SCHGEN_PERF_CPU_ARCH}, thin_lto=${SCHGEN_PERF_THIN_LTO}, pgo=${SCHGEN_PERF_PGO}, allocator=${SCHGEN_PERF_ALLOCATOR})")
endif()
string(TOUPPER "${SCHGEN_PGO_MODE}" _schgen_pgo_mode_upper)
string(TOUPPER "${SCHGEN_PERF_PGO}" _schgen_perf_pgo_upper)
if(_schgen_pgo_mode_upper STREQUAL "AUTO" OR (_schgen_pgo_mode_upper STREQUAL "OFF" AND _schgen_perf_pgo_upper STREQUAL "AUTO" AND SCHGEN_PGO_PROFILE AND EXISTS "${SCHGEN_PGO_PROFILE}"))
    if(SCHGEN_PGO_PROFILE AND EXISTS "${SCHGEN_PGO_PROFILE}")
        set(_schgen_pgo_effective "USE")
    else()
        set(_schgen_pgo_effective "OFF")
    endif()
else()
    set(_schgen_pgo_effective "${_schgen_pgo_mode_upper}")
endif()
if(_schgen_pgo_effective STREQUAL "GENERATE")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_compile_options($<$<CONFIG:Release>:-fprofile-instr-generate>)
        add_link_options($<$<CONFIG:Release>:-fprofile-instr-generate>)
        message(STATUS "PGO: GENERATE (Clang -fprofile-instr-generate)")
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_compile_options($<$<CONFIG:Release>:-fprofile-generate>)
        add_link_options($<$<CONFIG:Release>:-fprofile-generate>)
        message(STATUS "PGO: GENERATE (GCC -fprofile-generate)")
    else()
        message(STATUS "PGO: GENERATE requested but unsupported compiler '${CMAKE_CXX_COMPILER_ID}'; disabled")
    endif()
elseif(_schgen_pgo_effective STREQUAL "USE")
    if(SCHGEN_PGO_PROFILE AND EXISTS "${SCHGEN_PGO_PROFILE}")
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            add_compile_options(
                $<$<CONFIG:Release>:-fprofile-instr-use=${SCHGEN_PGO_PROFILE}>
                $<$<CONFIG:Release>:-Wno-profile-instr-out-of-date>
                $<$<CONFIG:Release>:-Wno-profile-instr-unprofiled>)
            add_link_options($<$<CONFIG:Release>:-fprofile-instr-use=${SCHGEN_PGO_PROFILE}>)
            message(STATUS "PGO: USE (Clang ${SCHGEN_PGO_PROFILE})")
        elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            add_compile_options(
                $<$<CONFIG:Release>:-fprofile-use=${SCHGEN_PGO_PROFILE}>
                $<$<CONFIG:Release>:-fprofile-correction>
                $<$<CONFIG:Release>:-Wno-missing-profile>)
            add_link_options($<$<CONFIG:Release>:-fprofile-use=${SCHGEN_PGO_PROFILE}>)
            message(STATUS "PGO: USE (GCC ${SCHGEN_PGO_PROFILE})")
        else()
            message(STATUS "PGO: USE requested but unsupported compiler '${CMAKE_CXX_COMPILER_ID}'; disabled")
        endif()
    else()
        message(STATUS "PGO: USE requested but profile '${SCHGEN_PGO_PROFILE}' not found; falling back to non-PGO build")
    endif()
endif()
string(TOUPPER "${SCHGEN_USE_MIMALLOC}" _schgen_mimalloc_mode_upper)
string(TOLOWER "${SCHGEN_PERF_ALLOCATOR}" _schgen_perf_alloc_lower)
set(_schgen_want_mimalloc OFF)
if(_schgen_mimalloc_mode_upper STREQUAL "ON" OR _schgen_mimalloc_mode_upper STREQUAL "TRUE" OR _schgen_mimalloc_mode_upper STREQUAL "1")
    set(_schgen_want_mimalloc ON)
elseif(_schgen_mimalloc_mode_upper STREQUAL "AUTO")
    if(_schgen_perf_alloc_lower STREQUAL "mimalloc" OR _schgen_perf_alloc_lower STREQUAL "auto")
        set(_schgen_want_mimalloc ON)
    endif()
endif()
set(SCHGEN_MIMALLOC_TARGET "")
if(_schgen_want_mimalloc)
    find_package(mimalloc CONFIG QUIET HINTS /opt/homebrew /usr/local)
    if(TARGET mimalloc)
        set(SCHGEN_MIMALLOC_TARGET mimalloc)
        message(STATUS "Allocator: mimalloc (CMake target mimalloc)")
    else()
        find_library(SCHGEN_MIMALLOC_LIBRARY NAMES mimalloc-override mimalloc HINTS /opt/homebrew/lib /usr/local/lib)
        if(SCHGEN_MIMALLOC_LIBRARY)
            set(SCHGEN_MIMALLOC_TARGET "${SCHGEN_MIMALLOC_LIBRARY}")
            message(STATUS "Allocator: mimalloc (${SCHGEN_MIMALLOC_LIBRARY})")
        else()
            message(STATUS "Allocator: mimalloc requested but not found; falling back to system allocator")
        endif()
    endif()
else()
    message(STATUS "Allocator: system (SCHGEN_USE_MIMALLOC=${SCHGEN_USE_MIMALLOC}, perf.json=${SCHGEN_PERF_ALLOCATOR})")
endif()
option(SCHGEN_BUILD_PYTHON "Retired compatibility option; must remain OFF" OFF)
if(SCHGEN_BUILD_PYTHON)
    message(FATAL_ERROR "Python bindings have been retired; use the native schgen executable (SCHGEN_BUILD_PYTHON=OFF)")
endif()

# Compile one engine shared by the standalone CLI and native contracts.
set(SCHGEN_SRC_INCLUDE_DIRS
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/catalog"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/schematic"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/placement"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/power"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/routing"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/pcb"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/manufacturing"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/audit"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/cli"
)
include(cmake/AuthoringPurity.cmake)
add_library(schgen_core STATIC
    src/placement/occupancy.cpp src/placement/occupancy_precision.cpp src/core/seat.cpp src/core/sexpr.cpp src/routing/route.cpp src/manufacturing/emit.cpp src/core/stackup.cpp src/core/perf_config.cpp src/cli/run_config.cpp src/cli/study.cpp src/schematic/board_definition.cpp src/core/sheet_roles.cpp src/schematic/board_files.cpp
    src/placement/legalize.cpp src/placement/legalize_geometry.cpp src/placement/legalize_eval.cpp src/placement/legalize_graph.cpp src/placement/legalize_descend.cpp src/core/quantize.cpp src/core/precision_ops.cpp src/core/turn.cpp
    src/placement/pack.cpp src/placement/pack_shelf.cpp src/placement/pack_via.cpp src/placement/pack_seat.cpp src/placement/pack_ladder.cpp src/placement/pack_grid.cpp src/placement/pack_geom.cpp src/placement/pack_xform.cpp src/placement/pack_parts.cpp src/placement/pack_cluster.cpp
    src/placement/legalize_precision.cpp src/core/stage_precision.cpp
    src/placement/placement_precision.cpp src/core/output_precision.cpp src/placement/pack_precision.cpp
    src/placement/pack_geometry_precision.cpp
    src/placement/pack_search_precision.cpp
    src/placement/pack_plain_precision.cpp
    src/placement/pack_grid_precision.cpp
    src/placement/pack_anchor.cpp src/placement/place_search.cpp src/manufacturing/cc.cpp src/catalog/embed_fp.cpp
    src/placement/pack_edges.cpp
    src/pcb/pcb_scan.cpp src/pcb/pcb_scan_pads.cpp src/pcb/pcb_scan_extent.cpp src/pcb/pcb_scan_text.cpp src/pcb/pcb_scan_som.cpp
    src/schematic/module_mating.cpp src/catalog/module_symbols.cpp src/pcb/ladder_stub_rule.cpp src/pcb/land_spacing.cpp src/placement/pack_refine.cpp src/placement/place_geom.cpp
    src/catalog/catalog.cpp src/catalog/part_facts.cpp src/core/json.cpp src/schematic/circuit.cpp src/schematic/circuit_parse.cpp src/schematic/circuit_compile.cpp src/schematic/circuit_catalog.cpp src/schematic/circuit_layout.cpp src/core/reorder.cpp src/core/atomic_file.cpp
    src/placement/ratsnest.cpp src/catalog/footprint_library.cpp src/schematic/xdc.cpp
    src/catalog/bom.cpp src/manufacturing/fabricator.cpp src/catalog/assembly_facts.cpp src/catalog/assembly_refresh.cpp src/cli/assembly_refresh_cli.cpp src/catalog/assembly_parts.cpp src/manufacturing/order_files.cpp src/schematic/project.cpp src/schematic/project_catalog.cpp src/schematic/project_outputs.cpp src/schematic/som_interface.cpp
    src/schematic/link.cpp src/catalog/symbols.cpp src/core/validation.cpp
    src/schematic/schematic.cpp src/schematic/schematic_route.cpp src/schematic/netlist_gate.cpp src/core/design_rules.cpp
    src/schematic/schematic_place_core.cpp src/schematic/schematic_place_fanout.cpp src/schematic/schematic_place_fanout_side.cpp src/schematic/schematic_place_fanout_rails.cpp src/schematic/schematic_place_fanout_attach.cpp src/schematic/schematic_place_fanout_trunks.cpp src/schematic/schematic_place_fanout_ladders.cpp
    src/schematic/schematic_place_templates.cpp src/schematic/schematic_place_chain.cpp src/schematic/schematic_place_pages.cpp
    src/schematic/schematic_place_path.cpp src/schematic/schematic_place_graft.cpp
    src/audit/selftest.cpp src/schematic/board_schematic.cpp src/catalog/mirror.cpp src/core/constraints.cpp
    src/power/power_checks.cpp src/power/board_power.cpp src/schematic/board_check.cpp src/power/thermal_checks.cpp src/catalog/part_checks.cpp
    src/catalog/bom_values.cpp src/catalog/footprint_pads.cpp src/catalog/pin_completeness.cpp src/catalog/symbol_law.cpp
    src/power/spice.cpp src/power/spice_process.cpp src/core/process.cpp
    src/schematic/bringup_facts.cpp src/schematic/firmware_docs_power_sequence.cpp
    src/pcb/pcb_checks_model.cpp src/pcb/pcb_checks_connectors.cpp src/pcb/pcb_checks_placement.cpp src/pcb/pcb_checks_plug_paths.cpp
    src/pcb/pcb_checks_return_path.cpp src/pcb/pcb_checks_ampacity.cpp src/pcb/pcb_checks_escape.cpp src/pcb/pcb_checks_stitch.cpp src/pcb/pcb_checks_dfm.cpp src/pcb/pcb_checks_dfm_geom.cpp src/pcb/pcb_checks_dfm_parse.cpp src/pcb/pcb_checks_dfm_copper.cpp src/pcb/pcb_checks_dfm_silk.cpp)
target_compile_definitions(schgen_core PRIVATE SCHGEN_STACKUP_CATALOG="${CMAKE_CURRENT_SOURCE_DIR}/../library/stackups.json")
target_compile_definitions(schgen_core PRIVATE SCHGEN_FABRICATOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../library/fabricators")
target_compile_definitions(schgen_core PRIVATE SCHGEN_PART_RATINGS="${CMAKE_CURRENT_SOURCE_DIR}/../library/parts/part_ratings.json")
target_compile_definitions(schgen_core PRIVATE SCHGEN_PART_FACTS="${CMAKE_CURRENT_SOURCE_DIR}/../library/parts/part_facts.json")
set(SCHGEN_FLOORPLAN_SOURCES
    src/placement/floorplan_spec.cpp src/placement/floorplan_geometry.cpp src/placement/floorplan_cross.cpp
    src/placement/floorplan_pack.cpp src/placement/floorplan_pack_edges.cpp src/placement/floorplan_pack_seat.cpp src/placement/floorplan_pack_reseat.cpp src/placement/floorplan_pack_legalize.cpp src/placement/floorplan_compose.cpp src/placement/floorplan_build.cpp
    src/placement/floorplan_ledger.cpp src/placement/floorplan_json.cpp
    src/placement/floorplan_svg.cpp src/placement/floorplan_md.cpp src/placement/floorplan_output.cpp src/placement/floorplan_export.cpp)
set(SCHGEN_PCB_EMIT_SOURCES
    src/pcb/pcb_model.cpp src/pcb/pcb_embed.cpp src/pcb/pcb_emit.cpp src/pcb/pcb_project.cpp
    src/pcb/pcb_silk.cpp src/pcb/pcb_silk_geom.cpp src/pcb/pcb_silk_obstacles.cpp src/pcb/pcb_silk_clip.cpp src/pcb/pcb_silk_gr_text.cpp src/pcb/pcb_silk_descriptors.cpp src/pcb/pcb_silk_sanitize.cpp)
target_sources(schgen_core PRIVATE ${SCHGEN_FLOORPLAN_SOURCES} ${SCHGEN_PCB_EMIT_SOURCES})
set(SCHGEN_SELFTEST_SOURCES
    src/audit/selftest_full.cpp src/audit/selftest_full_fixtures.cpp src/audit/selftest_full_models.cpp
    src/audit/selftest_full_json.cpp src/audit/selftest_full_worker.cpp src/placement/ratsnest_gate.cpp
    src/schematic/circuit_helpers.cpp)
target_sources(schgen_core PRIVATE ${SCHGEN_SELFTEST_SOURCES})
set(SCHGEN_MANUFACTURING_SOURCES
    src/manufacturing/manufacturing_assembly_plan.cpp src/manufacturing/manufacturing_assembly_documents.cpp
    src/manufacturing/manufacturing_assembly_images.cpp src/manufacturing/manufacturing_checks.cpp
    src/manufacturing/manufacturing_exports_manifest.cpp src/manufacturing/manufacturing_exports_si.cpp
    src/manufacturing/manufacturing_pipeline.cpp src/manufacturing/manufacturing_runs.cpp)
include(cmake/ManufacturingCompression.cmake)
schgen_require_manufacturing_compression()
target_sources(schgen_core PRIVATE ${SCHGEN_MANUFACTURING_SOURCES})
target_link_libraries(schgen_core PUBLIC schgen::manufacturing_compression)
include(cmake/native_audits.cmake)
schgen_add_native_audits(schgen_core)
target_sources(schgen_core PRIVATE src/catalog/procurement.cpp)
target_sources(schgen_core PRIVATE src/schematic/gallery.cpp src/schematic/diagram.cpp)
target_sources(schgen_core PRIVATE src/pcb/pcb_verification.cpp)
target_sources(schgen_core PRIVATE src/placement/placement_requirements.cpp)
target_sources(schgen_core PRIVATE src/placement/pcb_owned_groups.cpp src/placement/pcb_owned_groups_adapter.cpp)
target_sources(schgen_core PRIVATE src/pcb/pcb_drc.cpp)
target_sources(schgen_core PRIVATE src/schematic/subsystem_build.cpp)
target_sources(schgen_core PRIVATE src/core/net_contract.cpp)
target_sources(schgen_core PRIVATE src/cli/regression_cli.cpp)
target_sources(schgen_core PRIVATE src/pcb/measure_board.cpp src/pcb/measure_metrics.cpp src/pcb/measure_report.cpp src/cli/measure_cli.cpp)
target_sources(schgen_core PRIVATE src/core/json_text.cpp src/placement/layout_geometry.cpp src/placement/layout_problem.cpp src/placement/layout_problem_queries.cpp src/placement/layout_problem_ownership_helpers.cpp src/placement/layout_problem_ownership_nodes.cpp src/placement/layout_problem_ownership_assign.cpp
    src/placement/layout_kernel.cpp src/placement/layout_kernel_shapes.cpp src/placement/layout_kernel_grid.cpp src/placement/layout_kernel_state.cpp src/placement/layout_kernel_moves.cpp src/placement/layout_kernel_clearance.cpp src/placement/layout_kernel_rules.cpp src/placement/layout_kernel_breach.cpp
    src/placement/layout_adapter.cpp src/placement/layout_adapter_footprints.cpp src/placement/layout_adapter_gates.cpp src/placement/layout_adapter_paths.cpp src/placement/layout_adapter_roles.cpp src/placement/layout_json.cpp src/cli/layout_cli.cpp
    src/placement/layout_squeeze.cpp src/placement/layout_squeeze_bundle.cpp src/placement/layout_squeeze_move.cpp src/placement/layout_squeeze_settle.cpp
    src/placement/layout_arrange.cpp src/placement/layout_arrange_geom.cpp src/placement/layout_arrange_seat.cpp src/placement/layout_arrange_lay.cpp
    src/placement/layout_plan.cpp
    src/placement/layout_stage.cpp src/placement/layout_stage_connectors.cpp src/placement/layout_stage_repair.cpp src/placement/layout_stage_legalize.cpp src/placement/layout_stage_taps.cpp src/placement/layout_stage_turn.cpp src/placement/layout_stage_lay.cpp src/placement/layout_stage_warm.cpp src/placement/layout_stage_report.cpp
    src/placement/layout_path_unit.cpp src/placement/layout_path_unit_geom.cpp src/placement/layout_path_unit_seat.cpp src/placement/layout_path_unit_cluster.cpp src/placement/layout_path_unit_compose.cpp src/placement/layout_path_unit_evict.cpp src/placement/layout_path_unit_breach.cpp
    src/routing/route_geometry.cpp src/routing/route_board.cpp src/routing/route_board_layers.cpp src/routing/route_board_queries.cpp src/routing/route_board_pours.cpp src/routing/route_check.cpp
    src/routing/route_search.cpp src/routing/route_search_arena.cpp src/routing/route_search_model.cpp src/routing/route_search_costs.cpp src/routing/route_search_vias.cpp src/routing/route_search_sparse.cpp src/routing/route_search_flat.cpp src/routing/route_search_spine_init.cpp src/routing/route_search_spine_run.cpp src/routing/route_search_driver.cpp src/routing/route_search_snap.cpp src/routing/route_search_drop.cpp
    src/routing/route_run_core.cpp src/routing/route_run_core_jobs.cpp src/routing/route_run_core_commit.cpp src/routing/route_run_core_planes.cpp src/routing/route_run_core_keeper.cpp
    src/routing/route_run_state.cpp src/routing/route_run_state_plane_drops.cpp src/routing/route_run_state_plane_lean.cpp src/routing/route_run_state_plane_clusters.cpp src/routing/route_run_state_plane_hotcaps.cpp src/routing/route_run_state_signal.cpp src/routing/route_run_state_signal_goals.cpp src/routing/route_run_state_signal_pick.cpp src/routing/route_run_state_escape.cpp
    src/routing/route_run_prep.cpp src/routing/route_run_prep_stubs.cpp src/routing/route_run_prep_bga.cpp src/routing/route_run_prep_stubs_escape.cpp src/routing/route_run_prep_resume.cpp src/routing/route_run_prep_kelvin.cpp src/routing/route_run_prep_bridge_plan.cpp src/routing/route_run_prep_bridge_planar.cpp src/routing/route_run_prep_bridge.cpp
    src/routing/route_run_cleanup_common.cpp
    src/routing/route_run_cleanup_snap.cpp src/routing/route_run_cleanup_snap_audit.cpp src/routing/route_run_cleanup_snap_tips.cpp src/routing/route_run_cleanup_snap_weld.cpp src/routing/route_run_cleanup_snap_kiss.cpp src/routing/route_run_cleanup_snap_prune.cpp
    src/routing/route_run_cleanup_geom.cpp src/routing/route_run_cleanup_geom_split.cpp src/routing/route_run_cleanup_geom_acute_prune.cpp src/routing/route_run_cleanup_geom_acute_vertex.cpp src/routing/route_run_cleanup_geom_acute_notch.cpp src/routing/route_run_cleanup_geom_merge.cpp
    src/routing/route_run_returns.cpp
    src/routing/route_run.cpp src/routing/route_run_driver_lanes.cpp src/routing/route_run_driver_ckpt.cpp src/routing/route_run_driver_pairs.cpp src/routing/route_run_driver_pairs_apply.cpp src/routing/route_run_driver_senses.cpp src/routing/route_run_driver_negotiate_probe.cpp src/routing/route_run_driver_negotiate.cpp src/routing/route_run_driver_overlap_pf.cpp src/routing/route_run_driver_negotiate_passes.cpp src/routing/route_run_driver_caged.cpp src/routing/route_run_driver_caged_pour.cpp src/routing/route_run_driver_neighborhood.cpp src/routing/route_run_driver_post.cpp
    src/routing/route_checkpoint.cpp src/routing/route_bridge_pcb.cpp src/routing/route_bridge_tracks.cpp
    src/power/route_power_sweep.cpp src/power/route_power_sweep_rails.cpp src/power/route_power_sweep_lay.cpp src/power/route_power_sweep_split.cpp src/power/route_power_sweep_witness.cpp src/power/route_power_sweep_report.cpp
    src/cli/route_cli.cpp src/routing/route_pcb.cpp src/routing/route_pcb_custom_pad.cpp src/routing/route_pcb_footprints.cpp src/routing/route_pcb_iso.cpp src/routing/route_pcb_parse.cpp src/routing/route_pair.cpp src/routing/route_pair_geom.cpp src/routing/route_pair_even.cpp src/routing/route_pair_spine.cpp src/routing/route_pair_breakout.cpp src/routing/route_pair_kelvin_tier1.cpp src/routing/route_pair_kelvin_tier2.cpp src/routing/route_meander.cpp
    src/power/route_power_plan.cpp src/power/route_power_plan_geom.cpp src/power/route_power_plan_grid.cpp src/power/route_power_plan_tree.cpp src/power/route_power_plan_relief.cpp
    src/power/route_power_drops.cpp src/power/route_power_judge.cpp src/power/route_power_stitch.cpp src/routing/route_islands.cpp
    src/routing/route_guard.cpp src/routing/route_guard_admits.cpp src/routing/route_guard_admits_group.cpp src/routing/route_guard_augment.cpp src/routing/route_guard_connectivity.cpp src/routing/route_guard_diagnostics.cpp src/routing/route_guard_holds.cpp src/routing/route_guard_parallel.cpp src/routing/route_guard_refresh.cpp src/routing/route_guard_reland.cpp src/routing/route_guard_reroute_dinic.cpp src/routing/route_guard_reroute_prog.cpp src/routing/route_guard_reroute_ref.cpp
    src/power/route_ampacity.cpp src/routing/route_global.cpp src/routing/route_branch.cpp src/routing/route_ready.cpp src/routing/route_escape.cpp
    src/placement/layout_sink.cpp src/placement/layout_sink_evict.cpp src/placement/layout_sink_crossings.cpp src/placement/layout_sink_corridors.cpp src/placement/layout_sink_balance_ties.cpp src/placement/layout_sink_balance.cpp src/placement/layout_sink_order.cpp src/placement/layout_sink_orient.cpp src/placement/layout_sink_attract_eval.cpp src/placement/layout_sink_attract.cpp
    src/placement/layout_construct.cpp src/placement/layout_density.cpp src/placement/placement_integrity.cpp src/placement/label_seats.cpp
    src/placement/placement_report.cpp src/schematic/testpoint_map.cpp src/schematic/decoupling_report.cpp src/schematic/i2c_inventory.cpp src/schematic/module_pin_map.cpp src/schematic/connector_pinout.cpp src/catalog/rated_bom.cpp)
set(SCHGEN_RULE_SOURCES
    src/rules/rule_context.cpp src/core/roles.cpp src/rules/rule_book.cpp src/rules/rule_index.cpp
    src/rules/mechanical/module_clearance.cpp src/rules/mechanical/module_escape_corridor.cpp
    src/rules/mechanical/tall_part_beside_module.cpp src/rules/mechanical/module_mating.cpp src/rules/mechanical/land_spacing.cpp
    src/rules/high_speed/controlled_net_needs_ground.cpp src/rules/high_speed/termination_distance_report.cpp
    src/rules/power/regulator_loop_one_face.cpp src/rules/power/regulator_over_ground.cpp
    src/rules/power/input_capacitor_nearest.cpp src/rules/power/nothing_sensitive_under_inductor.cpp
    src/rules/protection/protect_first_after_connector.cpp src/rules/decoupling/bypass_on_pin_face_or_under.cpp
    src/rules/sensing/sense_distance_report.cpp src/rules/timing/timing_parts_on_crystal_face.cpp)
target_sources(schgen_core PRIVATE ${SCHGEN_RULE_SOURCES})
set_source_files_properties(${SCHGEN_RULE_SOURCES} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
target_sources(schgen_core PRIVATE src/cli/geometry_cli.cpp src/audit/audit_ast_projection.cpp)
target_sources(schgen_core PRIVATE src/audit/authoring_purity.cpp src/audit/authoring_purity_scope.cpp src/audit/authoring_purity_config.cpp src/audit/native_authoring_guard.cpp)
target_link_libraries(schgen_core PUBLIC ${CMAKE_DL_LIBS})
set_source_files_properties(src/audit/authoring_purity.cpp src/audit/authoring_purity_scope.cpp src/audit/authoring_purity_config.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic;-Werror;-ffp-contract=off")
set_source_files_properties(src/audit/native_authoring_guard.cpp PROPERTIES
    COMPILE_DEFINITIONS "SCHGEN_AUTHORING_PURITY_CONFIGURATION=\"${SCHGEN_AUTHORING_PURITY_CONFIGURATION}\"")
set_source_files_properties(src/cli/geometry_cli.cpp src/audit/audit_ast_projection.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic;-Werror;-ffp-contract=off")
set_source_files_properties(src/cli/regression_cli.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic;-Werror;-ffp-contract=off")
set_source_files_properties(src/core/precision_ops.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic;-Werror;-ffp-contract=off")
set_source_files_properties(src/core/net_contract.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic;-Werror;-ffp-contract=off")
target_sources(schgen_core PRIVATE src/cli/experiment_tools_json.cpp src/cli/experiment_tools_board.cpp
    src/cli/experiment_tools_probe.cpp src/cli/experiment_tools_catalog.cpp)
target_sources(schgen_core PRIVATE src/audit/board_policy.cpp src/audit/board_policy_metadata.cpp)
target_sources(schgen_core PRIVATE src/cli/experiment_observers.cpp
    src/cli/experiment_floorplan_probe.cpp src/placement/pcb_placement_observer.cpp)
set_source_files_properties(src/cli/experiment_observers.cpp src/cli/experiment_floorplan_probe.cpp
    src/placement/pcb_placement_observer.cpp src/cli/experiment_tools_json.cpp src/cli/experiment_tools_board.cpp
    src/cli/experiment_tools_probe.cpp src/cli/experiment_tools_catalog.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic;-Werror;-ffp-contract=off")
target_sources(schgen_core PRIVATE src/catalog/part_import.cpp src/catalog/part_import_symbol.cpp
    src/catalog/part_import_footprint.cpp src/catalog/part_import_io.cpp src/cli/part_import_cli.cpp src/catalog/footprint_courtyard.cpp)
target_sources(schgen_core PRIVATE
    src/audit/board_pipeline.cpp src/audit/board_build_metrics.cpp src/schematic/board_entry.cpp src/audit/board_pipeline_authoring.cpp src/audit/board_pipeline_audits.cpp
    src/audit/board_pipeline_cc.cpp src/audit/board_pipeline_checks.cpp src/audit/board_pipeline_coverage.cpp
    src/audit/board_pipeline_documents.cpp src/audit/board_pipeline_golden.cpp
    src/audit/board_pipeline_pcb.cpp src/audit/board_pipeline_schematic.cpp
    src/audit/conflict_crop.cpp src/audit/conflict_runner.cpp src/cli/conflict_cli.cpp
    src/cli/guide_cli.cpp)
set_source_files_properties(src/audit/board_build_metrics.cpp src/audit/conflict_crop.cpp
    src/audit/conflict_runner.cpp src/cli/conflict_cli.cpp src/cli/guide_cli.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic;-Werror;-ffp-contract=off")
target_sources(schgen_core PRIVATE src/placement/compose_repair_json.cpp src/placement/compose_repair_edits.cpp
    src/placement/compose_repair_measure.cpp src/placement/compose_repair_driver.cpp)
set_source_files_properties(src/placement/compose_repair_json.cpp src/placement/compose_repair_edits.cpp
    src/placement/compose_repair_measure.cpp src/placement/compose_repair_driver.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic;-Werror;-ffp-contract=off")
target_sources(schgen_core PRIVATE src/schematic/subsystem_scaffold_templates.cpp src/schematic/subsystem_scaffold_publish.cpp
    src/schematic/subsystem_registration.cpp src/schematic/subsystem_package_checks.cpp)
set_source_files_properties(src/schematic/subsystem_scaffold_templates.cpp src/schematic/subsystem_scaffold_publish.cpp
    src/schematic/subsystem_registration.cpp src/schematic/subsystem_package_checks.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic;-Werror;-ffp-contract=off")
include(cmake/NativeRendering.cmake)
target_sources(schgen_core PRIVATE src/catalog/model3d_gate.cpp src/catalog/model3d_assets.cpp src/pcb/native_render.cpp src/pcb/render_dimensions.cpp)
target_link_libraries(schgen_core PUBLIC schgen_poppler_cpp PNG::PNG)
set_source_files_properties(src/catalog/model3d_gate.cpp src/catalog/model3d_assets.cpp src/pcb/native_render.cpp src/pcb/render_dimensions.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic;-Werror;-ffp-contract=off")
target_sources(schgen_core PRIVATE src/catalog/component_basis.cpp src/power/copper_debt.cpp)
set_source_files_properties(src/catalog/component_basis.cpp src/power/copper_debt.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic;-Werror;-ffp-contract=off")
set_source_files_properties(src/pcb/pcb_verification.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
target_sources(schgen_core PRIVATE src/placement/pcb_placement_contract_gate.cpp src/placement/pcb_placement_flow_gate.cpp src/placement/pcb_placement_compose_gate.cpp)
set_source_files_properties(src/placement/pcb_placement_contract_gate.cpp src/placement/pcb_placement_flow_gate.cpp src/placement/pcb_placement_compose_gate.cpp
    PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
set_source_files_properties(src/schematic/gallery.cpp src/schematic/diagram.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
target_sources(schgen_core PRIVATE src/placement/ratsnest_documents.cpp src/placement/ratsnest_images.cpp src/placement/ratsnest_raster.cpp)
set_source_files_properties(src/placement/ratsnest_documents.cpp src/placement/ratsnest_images.cpp src/placement/ratsnest_raster.cpp
    PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
set_source_files_properties(src/catalog/procurement.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
set(SCHGEN_PCB_PLACEMENT_SOURCES
    src/pcb/pcb_escape_model.cpp src/pcb/pcb_escape_triage.cpp src/pcb/pcb_escape_triage_data.cpp src/pcb/pcb_escape_plan.cpp
    src/pcb/pcb_escape_copper.cpp src/pcb/pcb_escape_json.cpp
    src/placement/pcb_stage_geometry.cpp src/placement/pcb_stage_search.cpp src/placement/pcb_stage_power.cpp src/placement/pcb_stage_zone.cpp
    src/placement/pcb_placement_inputs.cpp src/placement/pcb_placement_pack.cpp src/placement/pcb_placement_variants.cpp
    src/placement/pcb_placement_zones.cpp src/placement/pcb_placement_model.cpp src/placement/pcb_placement_moves.cpp src/placement/pcb_placement_moves_geom.cpp src/placement/pcb_placement_moves_thermal.cpp src/placement/pcb_placement_moves_evict.cpp src/placement/pcb_placement_moves_refit.cpp
    src/placement/pcb_placement_breathe.cpp src/placement/pcb_placement_build.cpp src/schematic/board_inputs.cpp src/pcb/board_pcb.cpp src/power/rail_currents.cpp)
target_sources(schgen_core PRIVATE ${SCHGEN_PCB_PLACEMENT_SOURCES})
set_source_files_properties(${SCHGEN_PCB_PLACEMENT_SOURCES} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
set_source_files_properties(${SCHGEN_MANUFACTURING_SOURCES} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
file(GLOB authoring_builders CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/schematic/subsystem_authoring*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/schematic/project_authoring*.cpp")
set(authoring_sources src/schematic/authoring.cpp src/schematic/authoring_context.cpp src/schematic/authoring_ir.cpp src/schematic/authoring_gates.cpp ${authoring_builders})
target_sources(schgen_core PRIVATE ${authoring_sources})
set_source_files_properties(${authoring_sources} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
set_source_files_properties(${SCHGEN_SELFTEST_SOURCES} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
set_source_files_properties(${SCHGEN_FLOORPLAN_SOURCES} ${SCHGEN_PCB_EMIT_SOURCES}
    PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
find_package(Threads REQUIRED)
find_package(LibXml2 REQUIRED)
target_link_libraries(schgen_core PUBLIC LibXml2::LibXml2 Threads::Threads)
if(SCHGEN_MIMALLOC_TARGET)
    target_link_libraries(schgen_core PUBLIC ${SCHGEN_MIMALLOC_TARGET})
endif()
target_include_directories(schgen_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" ${SCHGEN_SRC_INCLUDE_DIRS})
target_compile_options(schgen_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
set_source_files_properties(src/core/turn.cpp src/placement/pack_anchor.cpp src/catalog/symbols.cpp
                            src/schematic/schematic_route.cpp src/schematic/schematic_place_core.cpp
                            src/schematic/schematic_place_fanout.cpp src/schematic/schematic_place_fanout_side.cpp src/schematic/schematic_place_fanout_rails.cpp src/schematic/schematic_place_fanout_attach.cpp src/schematic/schematic_place_fanout_trunks.cpp src/schematic/schematic_place_fanout_ladders.cpp src/schematic/schematic_place_templates.cpp
                            src/schematic/schematic_place_chain.cpp src/schematic/schematic_place_pages.cpp src/schematic/board_schematic.cpp
                            src/schematic/schematic_place_path.cpp src/schematic/schematic_place_graft.cpp
                            src/placement/pack_edges.cpp src/power/power_checks.cpp src/power/board_power.cpp src/power/thermal_checks.cpp src/catalog/part_checks.cpp
                            src/catalog/bom_values.cpp src/power/spice.cpp src/power/spice_process.cpp
                            src/pcb/pcb_checks_model.cpp src/pcb/pcb_checks_connectors.cpp src/pcb/pcb_checks_placement.cpp src/pcb/pcb_checks_plug_paths.cpp
                            src/pcb/pcb_checks_return_path.cpp src/pcb/pcb_checks_ampacity.cpp src/pcb/pcb_checks_escape.cpp src/pcb/pcb_checks_stitch.cpp src/pcb/pcb_checks_dfm.cpp src/pcb/pcb_checks_dfm_geom.cpp src/pcb/pcb_checks_dfm_parse.cpp src/pcb/pcb_checks_dfm_copper.cpp src/pcb/pcb_checks_dfm_silk.cpp src/placement/placement_integrity.cpp PROPERTIES
    COMPILE_OPTIONS "-ffp-contract=off")

add_executable(schgen src/cli/main.cpp src/cli/project_cli.cpp src/cli/run_cli.cpp src/cli/study_cli.cpp)
target_link_libraries(schgen PRIVATE schgen_core)
target_compile_options(schgen PRIVATE -Wall -Wextra -Wpedantic -Werror)
set(SCHGEN_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin" CACHE PATH "Output directory for the schgen executable")
set_target_properties(schgen PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${SCHGEN_RUNTIME_OUTPUT_DIRECTORY}")

# JSON edits must regenerate catalogs even when the executable does not relink.
file(GLOB_RECURSE part_inputs CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/../library/parts/*.json")
file(GLOB_RECURSE circuit_inputs CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/../boards/carrier/outputs/subsystems/*.json")
add_custom_command(OUTPUT "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin"
    COMMAND "$<TARGET_FILE:schgen>" catalog-compile
            "${CMAKE_CURRENT_SOURCE_DIR}/../library/parts"
            "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin"
    DEPENDS schgen ${part_inputs}
    VERBATIM)
add_custom_command(OUTPUT "${CMAKE_CURRENT_SOURCE_DIR}/circuits.bin"
    COMMAND "$<TARGET_FILE:schgen>" circuit-compile
            "${CMAKE_CURRENT_SOURCE_DIR}/../boards/carrier/outputs/subsystems"
            "${CMAKE_CURRENT_SOURCE_DIR}/circuits.bin"
    DEPENDS schgen ${circuit_inputs}
    VERBATIM)
add_custom_target(schgen_catalogs ALL DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin"
    "${CMAKE_CURRENT_SOURCE_DIR}/circuits.bin")

include(CTest)
include(cmake/SubsystemPackages.cmake)
schgen_configure_subsystem_packages(schgen_core "${CMAKE_CURRENT_SOURCE_DIR}/..")
if(BUILD_TESTING)
    function(schgen_disable_target_lto target_name)
        set_property(TARGET ${target_name} PROPERTY INTERPROCEDURAL_OPTIMIZATION FALSE)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(${target_name} PRIVATE $<$<CONFIG:Release>:-fno-lto>)
            get_target_property(_schgen_target_type ${target_name} TYPE)
            if(_schgen_target_type STREQUAL "EXECUTABLE")
                target_link_options(${target_name} PRIVATE $<$<CONFIG:Release>:-fno-lto>)
            endif()
        endif()
    endfunction()
    add_executable(schgen_measure_contracts tests/measure_contracts.cpp)
    target_link_libraries(schgen_measure_contracts PRIVATE schgen_core)
    target_compile_options(schgen_measure_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_measure_contracts COMMAND schgen_measure_contracts)
    add_test(NAME native_measure_live_contracts COMMAND schgen_measure_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_layout_geometry_contracts tests/layout_geometry_contracts.cpp)
    target_link_libraries(schgen_layout_geometry_contracts PRIVATE schgen_core)
    target_compile_options(schgen_layout_geometry_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_layout_geometry_contracts COMMAND schgen_layout_geometry_contracts)
    add_executable(schgen_route_contracts tests/route_contracts.cpp)
    target_link_libraries(schgen_route_contracts PRIVATE schgen_core)
    target_compile_options(schgen_route_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_route_contracts COMMAND schgen_route_contracts)
    add_executable(schgen_route_global_contracts tests/route_global_contracts.cpp)
    target_link_libraries(schgen_route_global_contracts PRIVATE schgen_core)
    target_compile_options(schgen_route_global_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_route_global_contracts COMMAND schgen_route_global_contracts)
    add_executable(schgen_route_fast_contracts tests/route_fast_contracts.cpp)
    target_link_libraries(schgen_route_fast_contracts PRIVATE schgen_core)
    target_compile_options(schgen_route_fast_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_route_fast_contracts COMMAND schgen_route_fast_contracts)
    add_executable(schgen_route_checkpoint_contracts tests/route_checkpoint_contracts.cpp)
    target_link_libraries(schgen_route_checkpoint_contracts PRIVATE schgen_core)
    target_compile_options(schgen_route_checkpoint_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_route_checkpoint_contracts COMMAND schgen_route_checkpoint_contracts)
    add_executable(schgen_route_branch_contracts tests/route_branch_contracts.cpp)
    target_link_libraries(schgen_route_branch_contracts PRIVATE schgen_core)
    target_compile_options(schgen_route_branch_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_route_branch_contracts COMMAND schgen_route_branch_contracts)
    add_executable(schgen_layout_kernel_contracts tests/layout_kernel_contracts.cpp)
    target_link_libraries(schgen_layout_kernel_contracts PRIVATE schgen_core)
    target_compile_options(schgen_layout_kernel_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_layout_kernel_contracts COMMAND schgen_layout_kernel_contracts)
    add_executable(schgen_layout_squeeze_contracts tests/layout_squeeze_contracts.cpp)
    target_link_libraries(schgen_layout_squeeze_contracts PRIVATE schgen_core)
    target_compile_options(schgen_layout_squeeze_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_layout_squeeze_contracts COMMAND schgen_layout_squeeze_contracts)
    add_executable(schgen_label_seats_contracts tests/label_seats_contracts.cpp)
    target_link_libraries(schgen_label_seats_contracts PRIVATE schgen_core)
    target_compile_options(schgen_label_seats_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_label_seats_contracts COMMAND schgen_label_seats_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_circuit_layout_contracts tests/circuit_layout_contracts.cpp)
    target_link_libraries(schgen_circuit_layout_contracts PRIVATE schgen_core)
    target_compile_options(schgen_circuit_layout_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_circuit_layout_contracts COMMAND schgen_circuit_layout_contracts)
    add_executable(schgen_rule_book_contracts tests/rule_book_contracts.cpp)
    target_link_libraries(schgen_rule_book_contracts PRIVATE schgen_core)
    target_compile_options(schgen_rule_book_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_rule_book_contracts COMMAND schgen_rule_book_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_vocabulary_guard_contracts tests/vocabulary_guard_contracts.cpp)
    target_link_libraries(schgen_vocabulary_guard_contracts PRIVATE schgen_core)
    target_compile_options(schgen_vocabulary_guard_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_vocabulary_guard COMMAND schgen_vocabulary_guard_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_part_facts_contracts tests/part_facts_contracts.cpp)
    target_link_libraries(schgen_part_facts_contracts PRIVATE schgen_core)
    target_compile_options(schgen_part_facts_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_part_facts_contracts COMMAND schgen_part_facts_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/part-facts-contract-output")
    add_executable(schgen_layout_replay_contracts tests/layout_replay_contracts.cpp)
    target_link_libraries(schgen_layout_replay_contracts PRIVATE schgen_core)
    target_compile_options(schgen_layout_replay_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    option(SCHGEN_DEEP_TESTS "Register the long random-walk layout tests" OFF)
    foreach(project carrier devkit_mini)
        add_test(NAME native_layout_replay_${project} COMMAND schgen_layout_replay_contracts
            "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/layout-replay-results" ${project} 200 1 1)
        set_tests_properties(native_layout_replay_${project} PROPERTIES LABELS "live-kicad" TIMEOUT 3600)
        if(SCHGEN_DEEP_TESTS)
            add_test(NAME native_layout_replay_deep_${project} COMMAND schgen_layout_replay_contracts
                "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/layout-replay-deep" ${project} 1500 4 0)
            set_tests_properties(native_layout_replay_deep_${project} PROPERTIES LABELS "live-kicad;deep")
        endif()
    endforeach()
    include(ProcessorCount)
    ProcessorCount(schgen_cores)
    math(EXPR schgen_jobs "${schgen_cores} / 2")
    if(schgen_jobs LESS 1)
        set(schgen_jobs 1)
    endif()
    add_custom_target(check COMMAND ${CMAKE_CTEST_COMMAND} --test-dir "${CMAKE_CURRENT_BINARY_DIR}" -j ${schgen_jobs}
        --output-on-failure USES_TERMINAL)
    add_executable(schgen_owned_shape_quality_engine_contracts tests/owned_shape_quality_engine_contracts.cpp)
    target_include_directories(schgen_owned_shape_quality_engine_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_owned_shape_quality_engine_contracts PRIVATE schgen_core)
    target_compile_options(schgen_owned_shape_quality_engine_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_owned_shape_quality_engine_contracts COMMAND schgen_owned_shape_quality_engine_contracts)
    add_test(NAME native_owned_shape_quality_engine_live_contracts COMMAND schgen_owned_shape_quality_engine_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin")
    add_executable(schgen_pcb_compact_strict_facing_contracts tests/pcb_compact_strict_facing_contracts.cpp)
    target_include_directories(schgen_pcb_compact_strict_facing_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pcb_compact_strict_facing_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_compact_strict_facing_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_compact_strict_facing_contracts COMMAND schgen_pcb_compact_strict_facing_contracts)
    # Diagnostic replay needs an explicitly supplied archived carrier build.
    add_executable(schgen_pcb_compact_strict_facing_replay tests/pcb_compact_strict_facing_replay.cpp)
    target_include_directories(schgen_pcb_compact_strict_facing_replay PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pcb_compact_strict_facing_replay PRIVATE schgen_core)
    target_compile_options(schgen_pcb_compact_strict_facing_replay PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_executable(schgen_owned_shape_quality_contracts tests/owned_shape_quality_contracts.cpp)
    target_link_libraries(schgen_owned_shape_quality_contracts PRIVATE schgen_core)
    target_compile_options(schgen_owned_shape_quality_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_owned_shape_quality_contracts COMMAND schgen_owned_shape_quality_contracts)
    add_executable(schgen_owned_shape_quality_live_contracts tests/owned_shape_quality_live_contracts.cpp)
    target_include_directories(schgen_owned_shape_quality_live_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_owned_shape_quality_live_contracts PRIVATE schgen_core)
    target_compile_options(schgen_owned_shape_quality_live_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_owned_shape_quality_live_contracts COMMAND schgen_owned_shape_quality_live_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin")
    add_executable(schgen_pcb_compact_owned_moves_contracts tests/pcb_compact_owned_moves_contracts.cpp)
    target_include_directories(schgen_pcb_compact_owned_moves_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pcb_compact_owned_moves_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_compact_owned_moves_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_compact_owned_moves_contracts COMMAND schgen_pcb_compact_owned_moves_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin")
    add_executable(schgen_compact_pack_borrow_contracts tests/compact_pack_borrow_contracts.cpp)
    add_executable(schgen_pcb_compact_owned_evict_contracts tests/pcb_compact_owned_evict_contracts.cpp)
    target_include_directories(schgen_pcb_compact_owned_evict_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pcb_compact_owned_evict_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_compact_owned_evict_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_compact_owned_evict_contracts COMMAND schgen_pcb_compact_owned_evict_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    target_link_libraries(schgen_compact_pack_borrow_contracts PRIVATE schgen_core)
    target_compile_options(schgen_compact_pack_borrow_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_compact_pack_borrow_contracts COMMAND schgen_compact_pack_borrow_contracts)
    add_executable(schgen_compact_seat_memo_contracts tests/compact_seat_memo_contracts.cpp)
    target_link_libraries(schgen_compact_seat_memo_contracts PRIVATE schgen_core)
    target_compile_options(schgen_compact_seat_memo_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_compact_seat_memo_contracts COMMAND schgen_compact_seat_memo_contracts)
    add_executable(schgen_occupancy_child_halo_contracts tests/occupancy_child_halo_contracts.cpp)
    target_link_libraries(schgen_occupancy_child_halo_contracts PRIVATE schgen_core)
    target_compile_options(schgen_occupancy_child_halo_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_occupancy_child_halo_contracts COMMAND schgen_occupancy_child_halo_contracts)
    add_executable(schgen_floorplan_base_rotation_contracts tests/floorplan_base_rotation_contracts.cpp)
    target_link_libraries(schgen_floorplan_base_rotation_contracts PRIVATE schgen_core)
    target_compile_options(schgen_floorplan_base_rotation_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_floorplan_base_rotation_contracts COMMAND schgen_floorplan_base_rotation_contracts)
    add_executable(schgen_pcb_child_halo_seed_contracts tests/pcb_child_halo_seed_contracts.cpp)
    target_include_directories(schgen_pcb_child_halo_seed_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pcb_child_halo_seed_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_child_halo_seed_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    # Full archived-board diagnostic: supply an unchanged historical board root
    # explicitly. Deliberate hardware edits must not silently refresh its golden.
    add_executable(schgen_pcb_child_halo_frozen_contracts tests/pcb_child_halo_frozen_contracts.cpp)
    target_include_directories(schgen_pcb_child_halo_frozen_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pcb_child_halo_frozen_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_child_halo_frozen_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_child_halo_frozen_contracts COMMAND schgen_pcb_child_halo_frozen_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/compact_sw7002_geometry_8212.txt")
    add_executable(schgen_pcb_breathe_clearance_contracts tests/pcb_breathe_clearance_contracts.cpp)
    target_include_directories(schgen_pcb_breathe_clearance_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pcb_breathe_clearance_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_breathe_clearance_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_breathe_clearance_contracts COMMAND schgen_pcb_breathe_clearance_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_pcb_breathe_owned_groups_contracts tests/pcb_breathe_owned_groups_contracts.cpp)
    add_executable(schgen_pcb_breathe_sheet_exemption_contracts tests/pcb_breathe_sheet_exemption_contracts.cpp)
    target_include_directories(schgen_pcb_breathe_sheet_exemption_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pcb_breathe_sheet_exemption_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_breathe_sheet_exemption_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_breathe_sheet_exemption_contracts COMMAND schgen_pcb_breathe_sheet_exemption_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin")
    target_include_directories(schgen_pcb_breathe_owned_groups_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pcb_breathe_owned_groups_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_breathe_owned_groups_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_breathe_owned_groups_contracts COMMAND schgen_pcb_breathe_owned_groups_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin")
    add_executable(schgen_pcb_owned_groups_adapter_contracts tests/pcb_owned_groups_adapter_contracts.cpp)
    target_include_directories(schgen_pcb_owned_groups_adapter_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pcb_owned_groups_adapter_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_owned_groups_adapter_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_owned_groups_adapter_contracts COMMAND schgen_pcb_owned_groups_adapter_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin" "${CMAKE_CURRENT_BINARY_DIR}/owned-adapter-contracts")
    add_executable(schgen_pcb_owned_groups_adapter_audit_contracts tests/pcb_owned_groups_adapter_audit_contracts.cpp)
    target_link_libraries(schgen_pcb_owned_groups_adapter_audit_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_owned_groups_adapter_audit_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_owned_groups_adapter_audit_contracts COMMAND schgen_pcb_owned_groups_adapter_audit_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_pcb_refit_fanout_contracts tests/pcb_refit_fanout_contracts.cpp)
    target_include_directories(schgen_pcb_refit_fanout_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pcb_refit_fanout_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_refit_fanout_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_refit_fanout_contracts COMMAND schgen_pcb_refit_fanout_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    # Diagnostic replay requires an explicitly supplied historical evidence directory.
    add_executable(schgen_pcb_compact_fanout_replay tests/pcb_compact_fanout_replay.cpp)
    target_include_directories(schgen_pcb_compact_fanout_replay PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pcb_compact_fanout_replay PRIVATE schgen_core)
    target_compile_options(schgen_pcb_compact_fanout_replay PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_executable(schgen_compact_breathe_tht_contracts tests/compact_breathe_tht_contracts.cpp)
    target_include_directories(schgen_compact_breathe_tht_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_compact_breathe_tht_contracts PRIVATE schgen_core)
    target_compile_options(schgen_compact_breathe_tht_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_compact_breathe_tht_contracts COMMAND schgen_compact_breathe_tht_contracts)
    add_executable(schgen_pcb_owned_groups_contracts tests/pcb_owned_groups_contracts.cpp)
    add_executable(schgen_footprint_arc_bounds_contracts tests/footprint_arc_bounds_contracts.cpp)
    target_link_libraries(schgen_footprint_arc_bounds_contracts PRIVATE schgen_core)
    target_compile_options(schgen_footprint_arc_bounds_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_footprint_arc_bounds_contracts COMMAND schgen_footprint_arc_bounds_contracts)
    target_link_libraries(schgen_pcb_owned_groups_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_owned_groups_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_owned_groups_contracts COMMAND schgen_pcb_owned_groups_contracts)
    add_executable(schgen_pcb_owned_groups_live_contracts tests/pcb_owned_groups_live_contracts.cpp)
    target_link_libraries(schgen_pcb_owned_groups_live_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_owned_groups_live_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_owned_groups_live_contracts COMMAND schgen_pcb_owned_groups_live_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin")
    add_executable(schgen_breathe_occupancy_contracts tests/breathe_occupancy_contracts.cpp)
    target_link_libraries(schgen_breathe_occupancy_contracts PRIVATE schgen_core)
    target_compile_options(schgen_breathe_occupancy_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_breathe_occupancy_contracts COMMAND schgen_breathe_occupancy_contracts)
    add_executable(schgen_compact_facing_contracts tests/pcb_compact_facing_contracts.cpp)
    target_link_libraries(schgen_compact_facing_contracts PRIVATE schgen_core)
    target_include_directories(schgen_compact_facing_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_compile_options(schgen_compact_facing_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_compact_facing_contracts COMMAND schgen_compact_facing_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_part_courtyard_contracts tests/part_courtyard_contracts.cpp)
    target_link_libraries(schgen_part_courtyard_contracts PRIVATE schgen_core)
    target_compile_options(schgen_part_courtyard_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_part_courtyard_contracts COMMAND schgen_part_courtyard_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.."
        "${CMAKE_CURRENT_SOURCE_DIR}/../library/parts/RV-3028-C7-32.768kHz-1ppm-TA-QC/RV-3028-C7-32.768kHz-1ppm-TA-QC.kicad_mod"
        "${CMAKE_CURRENT_BINARY_DIR}/part-courtyard-contract-output")
    add_executable(schgen_footprint_courtyard_contracts tests/footprint_courtyard_contracts.cpp)
    target_link_libraries(schgen_footprint_courtyard_contracts PRIVATE schgen_core)
    target_compile_options(schgen_footprint_courtyard_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_footprint_courtyard_contracts COMMAND schgen_footprint_courtyard_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "$<TARGET_FILE:schgen>")
    add_executable(schgen_compact_stage_profile tests/compact_stage_profile.cpp)
    add_executable(schgen_edge_direction_contracts tests/edge_direction_contracts.cpp)
    target_link_libraries(schgen_edge_direction_contracts PRIVATE schgen_core)
    target_compile_options(schgen_edge_direction_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_edge_direction_contracts COMMAND schgen_edge_direction_contracts)
    target_link_libraries(schgen_compact_stage_profile PRIVATE schgen_core)
    target_compile_options(schgen_compact_stage_profile PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_executable(schgen_compact_search_contracts tests/compact_search_contracts.cpp)
    target_link_libraries(schgen_compact_search_contracts PRIVATE schgen_core)
    target_compile_options(schgen_compact_search_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_compact_search_contracts COMMAND schgen_compact_search_contracts)
    add_executable(schgen_carrier_surface_requirements_contracts tests/carrier_surface_requirements_contracts.cpp)
    add_executable(schgen_board_aux_c1_contracts tests/board_aux_c1_contracts.cpp)
    target_link_libraries(schgen_board_aux_c1_contracts PRIVATE schgen_core)
    target_compile_options(schgen_board_aux_c1_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_board_aux_c1_contracts COMMAND schgen_board_aux_c1_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin" "${CMAKE_CURRENT_SOURCE_DIR}/..")
    target_link_libraries(schgen_carrier_surface_requirements_contracts PRIVATE schgen_core)
    target_compile_options(schgen_carrier_surface_requirements_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_carrier_surface_requirements_contracts COMMAND schgen_carrier_surface_requirements_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin")
    add_executable(schgen_ownership_declaration_contracts tests/ownership_declaration_contracts.cpp)
    target_link_libraries(schgen_ownership_declaration_contracts PRIVATE schgen_core)
    target_compile_options(schgen_ownership_declaration_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_ownership_declaration_contracts COMMAND schgen_ownership_declaration_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." carrier)
    add_executable(schgen_carrier_requirements_pipeline_contracts tests/carrier_requirements_pipeline_contracts.cpp)
    target_include_directories(schgen_carrier_requirements_pipeline_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_carrier_requirements_pipeline_contracts PRIVATE schgen_core)
    target_compile_options(schgen_carrier_requirements_pipeline_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_carrier_requirements_pipeline_contracts COMMAND schgen_carrier_requirements_pipeline_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin")
    add_executable(schgen_placement_requirements_closure_contracts tests/placement_requirements_closure_contracts.cpp)
    target_link_libraries(schgen_placement_requirements_closure_contracts PRIVATE schgen_core)
    target_compile_options(schgen_placement_requirements_closure_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_placement_requirements_closure_contracts COMMAND schgen_placement_requirements_closure_contracts)
    include(tests/compose_measure_accounting.cmake)
    include(tests/native_audit_queue.cmake)
    include(tests/model_failure_receipt_contracts.cmake)
    include(tests/floorplan_receipt_contracts.cmake)
    include(tests/floorplan_fallback_scope_contracts.cmake)
    add_executable(schgen_connector_incumbent_contracts tests/connector_incumbent_contracts.cpp
        $<TARGET_OBJECTS:schgen_floorplan_fallback_observed>
        $<TARGET_OBJECTS:schgen_floorplan_receipt_observed>
        $<TARGET_OBJECTS:schgen_model_failure_observed>)
    target_include_directories(schgen_connector_incumbent_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_connector_incumbent_contracts PRIVATE schgen_core)
    target_compile_options(schgen_connector_incumbent_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_connector_incumbent_contracts)
    add_test(NAME native_connector_incumbent_contracts COMMAND schgen_connector_incumbent_contracts)
    add_executable(schgen_floorplan_final_estimate_contracts tests/floorplan_final_estimate_contracts.cpp)
    add_executable(schgen_floorplan_escape_corridors_contracts tests/floorplan_escape_corridors_contracts.cpp)
    target_include_directories(schgen_floorplan_escape_corridors_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_floorplan_escape_corridors_contracts PRIVATE schgen_core)
    target_compile_options(schgen_floorplan_escape_corridors_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_floorplan_escape_corridors_contracts
        COMMAND schgen_floorplan_escape_corridors_contracts ${CMAKE_CURRENT_SOURCE_DIR}/..)
    add_executable(schgen_initial_outline_contracts tests/initial_outline_contracts.cpp)
    target_include_directories(schgen_initial_outline_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_initial_outline_contracts PRIVATE schgen_core)
    target_compile_options(schgen_initial_outline_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_initial_outline_contracts COMMAND schgen_initial_outline_contracts)
    target_include_directories(schgen_floorplan_final_estimate_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_floorplan_final_estimate_contracts PRIVATE schgen_core)
    target_compile_options(schgen_floorplan_final_estimate_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_floorplan_final_estimate_contracts
        COMMAND schgen_floorplan_final_estimate_contracts ${CMAKE_CURRENT_SOURCE_DIR}/..)
    add_executable(schgen_python_free_tree_contracts tests/python_free_tree_contracts.cpp)
    target_compile_options(schgen_python_free_tree_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_python_free_tree_contracts COMMAND schgen_python_free_tree_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    set_tests_properties(native_python_free_tree_contracts PROPERTIES TIMEOUT 120)
    foreach(compose_test compose_repair compose_kernel)
        add_executable(schgen_${compose_test}_contracts tests/${compose_test}_contracts.cpp)
        target_include_directories(schgen_${compose_test}_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
        target_link_libraries(schgen_${compose_test}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${compose_test}_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
        add_test(NAME native_${compose_test}_contracts COMMAND schgen_${compose_test}_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    endforeach()
    add_executable(schgen_legalize_precision_contracts tests/legalize_precision_contracts.cpp)
    target_include_directories(schgen_legalize_precision_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_legalize_precision_contracts PRIVATE schgen_core)
    target_compile_options(schgen_legalize_precision_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_legalize_precision_contracts COMMAND schgen_legalize_precision_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/compose_repair/kernel_regressions.json")
    add_executable(schgen_subsystem_scaffold_contracts tests/subsystem_scaffold_contracts.cpp)
    target_link_libraries(schgen_subsystem_scaffold_contracts PRIVATE schgen_core Threads::Threads)
    target_compile_options(schgen_subsystem_scaffold_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_subsystem_scaffold_contracts COMMAND schgen_subsystem_scaffold_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_subsystem_scaffold_build_contracts tests/subsystem_scaffold_build_contracts.cpp)
    target_link_libraries(schgen_subsystem_scaffold_build_contracts PRIVATE schgen_core)
    target_compile_options(schgen_subsystem_scaffold_build_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_subsystem_scaffold_build_contracts COMMAND schgen_subsystem_scaffold_build_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "$<TARGET_FILE:schgen_core>" "${CMAKE_COMMAND}"
        "${CMAKE_BINARY_DIR}/CMakeCache.txt")
    add_executable(schgen_render_models_contracts tests/render_models_contracts.cpp)
    target_include_directories(schgen_render_models_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_render_models_contracts PRIVATE schgen_core)
    target_compile_options(schgen_render_models_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_render_models_contracts COMMAND schgen_render_models_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/render-models-contract-output")
    add_test(NAME native_render_models_live_contracts COMMAND schgen_render_models_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/render-models-live-output" --live)
    set_tests_properties(native_render_models_live_contracts PROPERTIES LABELS live-kicad)
    foreach(audit component_basis copper_debt)
        add_executable(schgen_${audit}_contracts tests/${audit}_contracts.cpp)
        target_link_libraries(schgen_${audit}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${audit}_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
        add_test(NAME native_${audit}_contracts COMMAND schgen_${audit}_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    endforeach()
    add_library(schgen_observed_quantization OBJECT src/core/quantize.cpp src/audit/native_audit_quantize.cpp)
    target_include_directories(schgen_observed_quantization PRIVATE include ${SCHGEN_SRC_INCLUDE_DIRS})
    target_compile_options(schgen_observed_quantization PRIVATE -Wall -Wextra -Wpedantic -Werror
        -ffp-contract=off -finstrument-functions -fno-inline)
    schgen_disable_target_lto(schgen_observed_quantization)
    add_executable(schgen_producer_accounting_contracts tests/producer_accounting_contracts.cpp
        $<TARGET_OBJECTS:schgen_observed_quantization>)
    target_include_directories(schgen_producer_accounting_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_compile_options(schgen_producer_accounting_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    target_link_libraries(schgen_producer_accounting_contracts PRIVATE schgen_core)
    schgen_disable_target_lto(schgen_producer_accounting_contracts)
    add_test(NAME native_producer_accounting_contracts COMMAND schgen_producer_accounting_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_library(schgen_retry_quantization_observed OBJECT src/audit/native_audit_quantize.cpp)
    target_include_directories(schgen_retry_quantization_observed PRIVATE include ${SCHGEN_SRC_INCLUDE_DIRS})
    target_compile_options(schgen_retry_quantization_observed PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_retry_quantization_observed)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(schgen_retry_quantization_observed PRIVATE -finstrument-functions-after-inlining)
    else()
        target_compile_options(schgen_retry_quantization_observed PRIVATE -finstrument-functions -fno-inline)
    endif()
    add_executable(schgen_compact_retry_contracts tests/compact_retry_contracts.cpp
        $<TARGET_OBJECTS:schgen_retry_quantization_observed>)
    target_include_directories(schgen_compact_retry_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_compact_retry_contracts PRIVATE schgen_core)
    target_compile_options(schgen_compact_retry_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_compact_retry_contracts)
    add_test(NAME native_compact_retry_contracts COMMAND schgen_compact_retry_contracts)
    add_executable(schgen_constraint_order_contracts tests/constraint_order_contracts.cpp
        $<TARGET_OBJECTS:schgen_retry_quantization_observed>)
    target_include_directories(schgen_constraint_order_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_constraint_order_contracts PRIVATE schgen_core)
    target_compile_options(schgen_constraint_order_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_constraint_order_contracts)
    add_test(NAME native_constraint_order_contracts COMMAND schgen_constraint_order_contracts)
    add_executable(schgen_pcb_drc_contracts tests/pcb_drc_contracts.cpp)
    target_link_libraries(schgen_pcb_drc_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_drc_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_pcb_drc_contracts COMMAND schgen_pcb_drc_contracts)
    add_executable(schgen_manufacturing_contracts tests/manufacturing_contracts.cpp)
    add_executable(schgen_pcb_placement_gates_contracts tests/pcb_placement_gates_contracts.cpp)
    target_link_libraries(schgen_pcb_placement_gates_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_placement_gates_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_placement_gates_contracts COMMAND schgen_pcb_placement_gates_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_testpoint_map_contracts tests/testpoint_map_contracts.cpp)
    target_link_libraries(schgen_testpoint_map_contracts PRIVATE schgen_core)
    target_compile_options(schgen_testpoint_map_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_testpoint_map_contracts COMMAND schgen_testpoint_map_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_decoupling_report_contracts tests/decoupling_report_contracts.cpp)
    target_link_libraries(schgen_decoupling_report_contracts PRIVATE schgen_core)
    target_compile_options(schgen_decoupling_report_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_decoupling_report_contracts COMMAND schgen_decoupling_report_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_gallery_diagram_contracts tests/gallery_diagram_contracts.cpp)
    target_link_libraries(schgen_gallery_diagram_contracts PRIVATE schgen_core)
    target_compile_options(schgen_gallery_diagram_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_gallery_diagram_contracts COMMAND schgen_gallery_diagram_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/gallery_diagram"
        "${CMAKE_CURRENT_BINARY_DIR}/gallery-diagram-contract-output" "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_ratsnest_documents_contracts tests/ratsnest_documents_contracts.cpp)
    target_include_directories(schgen_ratsnest_documents_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_ratsnest_documents_contracts PRIVATE schgen_core)
    target_compile_options(schgen_ratsnest_documents_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_ratsnest_documents_contracts COMMAND schgen_ratsnest_documents_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/ratsnest-document-results")
    add_executable(schgen_procurement_contracts tests/procurement_contracts.cpp)
    target_link_libraries(schgen_procurement_contracts PRIVATE schgen_core)
    target_compile_options(schgen_procurement_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_procurement_contracts COMMAND schgen_procurement_contracts)
    add_executable(schgen_native_audits_contracts tests/native_audits_contracts.cpp tests/native_accounting_contracts.cpp)
    target_link_libraries(schgen_native_audits_contracts PRIVATE schgen_core)
    target_include_directories(schgen_native_audits_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_compile_options(schgen_native_audits_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_policy_audits_contracts COMMAND schgen_native_audits_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_pack_silk_contracts tests/pack_silk_contracts.cpp)
    target_link_libraries(schgen_pack_silk_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pack_silk_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pack_silk_contracts COMMAND schgen_pack_silk_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/pack_silk/cases.json")
    add_executable(schgen_board_live_contracts tests/board_live_contracts.cpp)
    target_link_libraries(schgen_board_live_contracts PRIVATE schgen_core)
    target_compile_options(schgen_board_live_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_board_live_contracts COMMAND schgen_board_live_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/board-live-contract-results")
    set_tests_properties(native_board_live_contracts PROPERTIES LABELS "live-kicad")
    foreach(family pcb_escape pcb_stage pcb_placement board_inputs)
        add_executable(schgen_${family}_contracts tests/${family}_contracts.cpp)
        target_link_libraries(schgen_${family}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${family}_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
        add_test(NAME native_${family}_contracts COMMAND schgen_${family}_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    endforeach()
    target_link_libraries(schgen_manufacturing_contracts PRIVATE schgen_core)
    target_compile_options(schgen_manufacturing_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_manufacturing_contracts COMMAND schgen_manufacturing_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/manufacturing-contract-results")
    add_executable(schgen_json_unicode_contracts tests/json_unicode_contracts.cpp)
    target_link_libraries(schgen_json_unicode_contracts PRIVATE schgen_core)
    target_compile_options(schgen_json_unicode_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_json_unicode_contracts COMMAND schgen_json_unicode_contracts)
    add_executable(schgen_authoring_values_contracts tests/authoring_values_contracts.cpp)
    target_include_directories(schgen_authoring_values_contracts PRIVATE include)
    target_compile_features(schgen_authoring_values_contracts PRIVATE cxx_std_17)
    target_compile_options(schgen_authoring_values_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_authoring_values_contracts COMMAND schgen_authoring_values_contracts)
    add_executable(schgen_render_baseline_contracts tests/render_baseline_contracts.cpp)
    target_link_libraries(schgen_render_baseline_contracts PRIVATE schgen_core)
    target_compile_options(schgen_render_baseline_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_render_baseline_contracts COMMAND schgen_render_baseline_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_si_units_contracts tests/si_units_contracts.cpp)
    target_link_libraries(schgen_si_units_contracts PRIVATE schgen_core)
    target_compile_options(schgen_si_units_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_si_units_contracts COMMAND schgen_si_units_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    set_tests_properties(native_si_units_contracts PROPERTIES TIMEOUT 120)
    add_executable(schgen_downstream_i2c_contracts tests/downstream_i2c_contracts.cpp)
    target_link_libraries(schgen_downstream_i2c_contracts PRIVATE schgen_core)
    target_compile_options(schgen_downstream_i2c_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_downstream_i2c_contracts
        COMMAND schgen_downstream_i2c_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    set_tests_properties(native_downstream_i2c_contracts PROPERTIES TIMEOUT 120)
    foreach(family authoring_context authoring_purity authoring_purity_config authoring_purity_repository)
        add_executable(schgen_${family}_contracts tests/${family}_contracts.cpp)
        target_link_libraries(schgen_${family}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${family}_contracts PRIVATE
            -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    endforeach()
    add_test(NAME native_authoring_context_contracts COMMAND schgen_authoring_context_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_native_authoring_guard_contracts tests/native_authoring_guard_contracts.cpp)
    target_link_libraries(schgen_native_authoring_guard_contracts PRIVATE schgen_example_devkit)
    target_compile_options(schgen_native_authoring_guard_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_authoring_guard_contracts COMMAND schgen_native_authoring_guard_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME native_authoring_guard_live_contracts COMMAND schgen_native_authoring_guard_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." --live "${SCHGEN_AUTHORING_PURITY_CONFIGURATION}")
    set_tests_properties(native_authoring_guard_live_contracts PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME native_authoring_purity_contracts COMMAND schgen_authoring_purity_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${SCHGEN_LIBCLANG}" ${SCHGEN_PURITY_TEST_SYSTEM_ARGUMENTS})
    add_test(NAME native_authoring_purity_config_contracts COMMAND schgen_authoring_purity_config_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CXX_COMPILER}" "${SCHGEN_LIBCLANG}" ${SCHGEN_PURITY_SYSTEM_DIRECTORIES})
    foreach(mode closure census)
        add_test(NAME native_authoring_purity_${mode} COMMAND schgen_authoring_purity_repository_contracts
            "${CMAKE_CURRENT_SOURCE_DIR}/.." "${SCHGEN_AUTHORING_PURITY_CONFIGURATION}" "${mode}")
        set_tests_properties(native_authoring_purity_${mode} PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
    endforeach()
    add_executable(schgen_placement_metadata_contracts tests/placement_metadata_contracts.cpp)
    target_link_libraries(schgen_placement_metadata_contracts PRIVATE schgen_core)
    target_compile_options(schgen_placement_metadata_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_placement_metadata_contracts
        COMMAND schgen_placement_metadata_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    set_tests_properties(native_placement_metadata_contracts PROPERTIES TIMEOUT 120)
    foreach(family subsystem_authoring authoring_gates)
        add_executable(schgen_${family}_contracts tests/${family}_contracts.cpp)
        target_link_libraries(schgen_${family}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${family}_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
        add_test(NAME native_${family}_contracts COMMAND schgen_${family}_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    endforeach()
    add_executable(schgen_selftest_full_contracts tests/selftest_full_contracts.cpp)
    target_link_libraries(schgen_selftest_full_contracts PRIVATE schgen_core)
    target_include_directories(schgen_selftest_full_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_compile_options(schgen_selftest_full_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    find_file(SCHGEN_TEST_RESISTOR_FOOTPRINT R_0603_1608Metric.kicad_mod
        PATHS /Applications/KiCad/KiCad.app/Contents/SharedSupport/footprints
              /usr/share/kicad/footprints /usr/local/share/kicad/footprints
        PATH_SUFFIXES Resistor_SMD.pretty)
    if(SCHGEN_TEST_RESISTOR_FOOTPRINT)
        add_test(NAME native_selftest_full_contracts COMMAND schgen_selftest_full_contracts
            "${CMAKE_CURRENT_SOURCE_DIR}/.." "${SCHGEN_TEST_RESISTOR_FOOTPRINT}")
        set_tests_properties(native_selftest_full_contracts PROPERTIES LABELS "live-kicad")
    endif()
    add_executable(schgen_floorplan_contracts tests/floorplan_contracts.cpp)
    add_executable(schgen_courtyard_area_contracts tests/courtyard_area_contracts.cpp)
    add_executable(schgen_component_reservation_contracts tests/component_reservation_contracts.cpp)
    target_link_libraries(schgen_component_reservation_contracts PRIVATE schgen_core)
    target_compile_options(schgen_component_reservation_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_component_reservation_contracts COMMAND schgen_component_reservation_contracts)
    target_link_libraries(schgen_courtyard_area_contracts PRIVATE schgen_core)
    target_compile_options(schgen_courtyard_area_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_courtyard_area_contracts COMMAND schgen_courtyard_area_contracts)
    add_executable(schgen_facing_projection_contracts tests/facing_projection_contracts.cpp)
    target_link_libraries(schgen_facing_projection_contracts PRIVATE schgen_core)
    target_compile_options(schgen_facing_projection_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_facing_projection_contracts COMMAND schgen_facing_projection_contracts)
    add_executable(schgen_deferred_connector_contracts tests/deferred_connector_contracts.cpp)
    target_link_libraries(schgen_deferred_connector_contracts PRIVATE schgen_core)
    target_compile_options(schgen_deferred_connector_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_deferred_connector_contracts COMMAND schgen_deferred_connector_contracts)
    target_link_libraries(schgen_floorplan_contracts PRIVATE schgen_core)
    target_compile_options(schgen_floorplan_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_floorplan_contracts COMMAND schgen_floorplan_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/floorplan" "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME native_floorplan_geometry_contracts COMMAND schgen_floorplan_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/floorplan" "${CMAKE_CURRENT_SOURCE_DIR}/.." --geometry-only)
    add_executable(schgen_pcb_emit_contracts tests/pcb_emit_contracts.cpp)
    target_link_libraries(schgen_pcb_emit_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_emit_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_emit_contracts COMMAND schgen_pcb_emit_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/pcb_emit" "${CMAKE_CURRENT_BINARY_DIR}/pcb-emit-contract-output"
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_pcb_checks_contracts tests/pcb_checks_contracts.cpp)
    target_link_libraries(schgen_pcb_checks_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_checks_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_checks_contracts COMMAND schgen_pcb_checks_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_process_contracts tests/process_contracts.cpp)
    # Frozen pre-pipe implementation is a local, independent parity oracle;
    # never fetch repository history or compile the candidate twice as baseline.
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/audit_ast_pipe/native_cpp_audits_reference.cpp" audit_pipe_reference_sha256)
    if(NOT audit_pipe_reference_sha256 STREQUAL "b7aa4e0af628895093ffb1b2294088a227ef9833ce67aff3511cb61d214bd9d6")
        message(FATAL_ERROR "Frozen AST pipe reference changed")
    endif()
    add_library(schgen_audit_ast_pipe_reference OBJECT tests/data/audit_ast_pipe/native_cpp_audits_reference.cpp)
    target_include_directories(schgen_audit_ast_pipe_reference PRIVATE include ${SCHGEN_SRC_INCLUDE_DIRS})
    target_compile_definitions(schgen_audit_ast_pipe_reference PRIVATE
        scan_cpp_audit_sources=scan_cpp_audit_sources_reference
        check_native_audits=check_native_audits_reference
        NativeAuditResult=NativeAuditResultReference)
    target_compile_options(schgen_audit_ast_pipe_reference PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_executable(schgen_audit_ast_pipe_contracts tests/audit_ast_pipe_contracts.cpp)
    target_link_libraries(schgen_audit_ast_pipe_contracts PRIVATE schgen_core)
    target_compile_options(schgen_audit_ast_pipe_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_audit_ast_pipe_contracts COMMAND schgen_audit_ast_pipe_contracts)
    add_executable(schgen_audit_ast_pipe_census_contracts tests/audit_ast_pipe_census_contracts.cpp
        $<TARGET_OBJECTS:schgen_audit_ast_pipe_reference>)
    target_link_libraries(schgen_audit_ast_pipe_census_contracts PRIVATE schgen_core)
    target_compile_options(schgen_audit_ast_pipe_census_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_audit_ast_pipe_census_contracts COMMAND schgen_audit_ast_pipe_census_contracts
        "${CMAKE_CURRENT_BINARY_DIR}/audit-ast-pipe-contract-output")
    add_executable(schgen_audit_ast_pipe_census tests/audit_ast_pipe_census.cpp
        $<TARGET_OBJECTS:schgen_audit_ast_pipe_reference>)
    target_link_libraries(schgen_audit_ast_pipe_census PRIVATE schgen_core)
    target_compile_options(schgen_audit_ast_pipe_census PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_executable(schgen_render_project_base_contracts tests/render_project_base_contracts.cpp)
    target_include_directories(schgen_render_project_base_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_render_project_base_contracts PRIVATE schgen_core)
    target_compile_options(schgen_render_project_base_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_render_project_base_contracts COMMAND schgen_render_project_base_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    set_tests_properties(native_render_project_base_contracts PROPERTIES LABELS live-kicad)
    target_link_libraries(schgen_process_contracts PRIVATE schgen_core)
    target_compile_options(schgen_process_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_process_contracts COMMAND schgen_process_contracts)
    add_executable(schgen_part_import_contracts tests/part_import_contracts.cpp)
    target_link_libraries(schgen_part_import_contracts PRIVATE schgen_core)
    target_compile_options(schgen_part_import_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_part_import_contracts COMMAND schgen_part_import_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/part_gen" "$<TARGET_FILE:schgen>")
    add_executable(schgen_board_pipeline_contracts tests/board_pipeline_contracts.cpp)
    add_executable(schgen_net_contract_contracts tests/net_contract_contracts.cpp)
    add_executable(schgen_geometry_cli_contracts tests/geometry_cli_contracts.cpp)
    target_link_libraries(schgen_geometry_cli_contracts PRIVATE schgen_core)
    target_compile_options(schgen_geometry_cli_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_geometry_cli_contracts COMMAND schgen_geometry_cli_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." --system-temp)
    add_executable(schgen_audit_ast_projection_contracts tests/audit_ast_projection_contracts.cpp)
    target_link_libraries(schgen_audit_ast_projection_contracts PRIVATE schgen_core)
    target_compile_options(schgen_audit_ast_projection_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_audit_ast_projection_contracts COMMAND schgen_audit_ast_projection_contracts)
    # Includes the actual visitor once; the ordinary archive is not force-loaded.
    add_executable(schgen_parallel_audit_contracts tests/parallel_audit_contracts.cpp)
    target_link_libraries(schgen_parallel_audit_contracts PRIVATE schgen_core)
    target_compile_options(schgen_parallel_audit_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_parallel_audit_contracts COMMAND schgen_parallel_audit_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_audit_ast_projection_census tests/audit_ast_projection_census.cpp)
    target_include_directories(schgen_audit_ast_projection_census PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_audit_ast_projection_census PRIVATE schgen_core)
    target_compile_options(schgen_audit_ast_projection_census PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_audit_ast_projection_census COMMAND schgen_audit_ast_projection_census
        --selftest "${CMAKE_CURRENT_SOURCE_DIR}/..")
    foreach(family precision_ops native_cpp_enum)
        add_executable(schgen_${family}_contracts tests/${family}_contracts.cpp)
        target_link_libraries(schgen_${family}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${family}_contracts PRIVATE
            -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
        add_test(NAME native_${family}_contracts COMMAND schgen_${family}_contracts)
    endforeach()
    # Observe real external scalar entries only; no observer in the engine.
    # Instrument quantize.cpp too so the legacy legalize_pose_quantum census
    # remains an independently checked invariant of the same full-board solve.
    add_library(schgen_legalize_precision_observed OBJECT src/placement/legalize_precision.cpp src/core/quantize.cpp)
    target_include_directories(schgen_legalize_precision_observed PRIVATE include)
    target_compile_options(schgen_legalize_precision_observed PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(schgen_legalize_precision_observed PRIVATE -finstrument-functions-after-inlining)
    else()
        target_compile_options(schgen_legalize_precision_observed PRIVATE -finstrument-functions -fno-inline)
    endif()
    schgen_disable_target_lto(schgen_legalize_precision_observed)
    foreach(family legalize_accounting legalize_registry)
        add_executable(schgen_${family}_contracts tests/${family}_contracts.cpp
            $<TARGET_OBJECTS:schgen_legalize_precision_observed>)
        target_include_directories(schgen_${family}_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
        target_link_libraries(schgen_${family}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${family}_contracts PRIVATE
            -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
        schgen_disable_target_lto(schgen_${family}_contracts)
        add_test(NAME native_${family}_contracts COMMAND schgen_${family}_contracts
            "${CMAKE_CURRENT_SOURCE_DIR}/..")
    endforeach()



    include(tests/pack_search/integration.cmake)


    # Plain pack precision: actual scalar entries, never inferred engagements.
    add_library(schgen_pack_plain_observed OBJECT src/placement/pack_plain_precision.cpp)
    target_include_directories(schgen_pack_plain_observed PRIVATE include)
    target_compile_options(schgen_pack_plain_observed PRIVATE -Wall -Wextra -Wpedantic -Werror)
    schgen_disable_target_lto(schgen_pack_plain_observed)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(schgen_pack_plain_observed PRIVATE -finstrument-functions-after-inlining)
    else()
        target_compile_options(schgen_pack_plain_observed PRIVATE -finstrument-functions -fno-inline)
    endif()
    foreach(family pack_plain pack_plain_board)
        add_executable(schgen_${family}_contracts tests/${family}_contracts.cpp
            $<TARGET_OBJECTS:schgen_pack_plain_observed>)
        target_include_directories(schgen_${family}_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
        target_link_libraries(schgen_${family}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${family}_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
        schgen_disable_target_lto(schgen_${family}_contracts)
    endforeach()
    add_test(NAME native_pack_plain_contracts COMMAND schgen_pack_plain_contracts)
    add_test(NAME native_pack_plain_board_contracts COMMAND schgen_pack_plain_board_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_pack_plain_source_contracts tests/pack_plain_source_contracts.cpp)
    target_link_libraries(schgen_pack_plain_source_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pack_plain_source_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_pack_plain_source_contracts COMMAND schgen_pack_plain_source_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_library(schgen_pack_grid_precision_observed OBJECT src/placement/pack_grid_precision.cpp)
    target_include_directories(schgen_pack_grid_precision_observed PRIVATE include)
    target_compile_options(schgen_pack_grid_precision_observed PRIVATE -Wall -Wextra -Wpedantic -Werror)
    schgen_disable_target_lto(schgen_pack_grid_precision_observed)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(schgen_pack_grid_precision_observed PRIVATE -finstrument-functions-after-inlining)
    else()
        target_compile_options(schgen_pack_grid_precision_observed PRIVATE -finstrument-functions -fno-inline)
    endif()
    add_executable(schgen_pack_grid_precision_contracts tests/pack_grid_precision_contracts.cpp
        $<TARGET_OBJECTS:schgen_pack_grid_precision_observed>)
    target_include_directories(schgen_pack_grid_precision_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pack_grid_precision_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pack_grid_precision_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    schgen_disable_target_lto(schgen_pack_grid_precision_contracts)
    add_test(NAME native_pack_grid_precision_contracts COMMAND schgen_pack_grid_precision_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME native_pack_grid_precision_boards COMMAND schgen_pack_grid_precision_contracts "${CMAKE_CURRENT_SOURCE_DIR}/.." --boards)
    add_executable(schgen_pack_grid_precision_source_contracts tests/pack_grid_precision_audit_contracts.cpp)
    target_link_libraries(schgen_pack_grid_precision_source_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pack_grid_precision_source_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_pack_grid_precision_source_contracts COMMAND schgen_pack_grid_precision_source_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_pack_grid_precision_baseline tests/pack_grid_precision_baseline.cpp)
    target_include_directories(schgen_pack_grid_precision_baseline PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_pack_grid_precision_baseline PRIVATE schgen_core)
    target_compile_definitions(schgen_pack_grid_precision_baseline PRIVATE PACK_GRID_CANDIDATE=1)
    target_compile_options(schgen_pack_grid_precision_baseline PRIVATE -Wall -Wextra -Wpedantic -Werror)

    add_library(schgen_pack_geometry_observed OBJECT src/placement/pack_geometry_precision.cpp)
    target_include_directories(schgen_pack_geometry_observed PRIVATE include)
    target_compile_options(schgen_pack_geometry_observed PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_pack_geometry_observed)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(schgen_pack_geometry_observed PRIVATE -finstrument-functions-after-inlining)
    else()
        target_compile_options(schgen_pack_geometry_observed PRIVATE -finstrument-functions -fno-inline)
    endif()
    foreach(family pack_geometry pack_geometry_board pack_geometry_negative)
        add_executable(schgen_${family}_contracts tests/${family}_contracts.cpp
            $<TARGET_OBJECTS:schgen_pack_geometry_observed>)
        target_include_directories(schgen_${family}_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
        target_compile_definitions(schgen_${family}_contracts PRIVATE PACK_GEOMETRY_CANDIDATE)
        target_link_libraries(schgen_${family}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${family}_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
        schgen_disable_target_lto(schgen_${family}_contracts)
    endforeach()
    add_test(NAME native_pack_geometry_contracts COMMAND schgen_pack_geometry_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/pack_geometry_precision/legacy-helper-output.txt")
    add_test(NAME native_pack_geometry_board_contracts COMMAND schgen_pack_geometry_board_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME native_pack_geometry_negative_contracts COMMAND schgen_pack_geometry_negative_contracts)
    add_executable(schgen_pack_geometry_source_contracts tests/pack_geometry_audit_contracts.cpp)
    target_link_libraries(schgen_pack_geometry_source_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pack_geometry_source_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_pack_geometry_source_contracts COMMAND schgen_pack_geometry_source_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    # Match pack.cpp's contraction context for affine SVG projection. In
    # particular, do not add a per-source -ffp-contract=off to output_precision.
    add_library(schgen_output_precision_observed OBJECT src/core/output_precision.cpp src/placement/occupancy.cpp)
    target_include_directories(schgen_output_precision_observed PRIVATE include)
    target_compile_options(schgen_output_precision_observed PRIVATE -Wall -Wextra -Wpedantic -Werror)
    schgen_disable_target_lto(schgen_output_precision_observed)
    add_library(schgen_pack_precision_observed OBJECT src/placement/pack_precision.cpp)
    target_include_directories(schgen_pack_precision_observed PRIVATE include)
    target_compile_options(schgen_pack_precision_observed PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_pack_precision_observed)
    foreach(family output pack)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            target_compile_options(schgen_${family}_precision_observed PRIVATE -finstrument-functions-after-inlining)
        else()
            target_compile_options(schgen_${family}_precision_observed PRIVATE -finstrument-functions -fno-inline)
        endif()
        add_executable(schgen_${family}_precision_contracts tests/${family}_precision_contracts.cpp
            $<TARGET_OBJECTS:schgen_${family}_precision_observed>)
        target_include_directories(schgen_${family}_precision_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
        target_link_libraries(schgen_${family}_precision_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${family}_precision_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
        schgen_disable_target_lto(schgen_${family}_precision_contracts)
        add_executable(schgen_${family}_precision_source_contracts tests/${family}_precision_audit_contracts.cpp)
        target_link_libraries(schgen_${family}_precision_source_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${family}_precision_source_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
        add_test(NAME native_${family}_precision_source_contracts COMMAND schgen_${family}_precision_source_contracts
            "${CMAKE_CURRENT_SOURCE_DIR}/..")
    endforeach()
    target_compile_options(schgen_pack_precision_contracts PRIVATE -ffp-contract=off)
    add_executable(schgen_edge_translation_contracts tests/edge_translation_contracts.cpp
        $<TARGET_OBJECTS:schgen_pack_precision_observed>)
    target_include_directories(schgen_edge_translation_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_edge_translation_contracts PRIVATE schgen_core)
    target_compile_options(schgen_edge_translation_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_edge_translation_contracts)
    add_test(NAME native_edge_translation_contracts COMMAND schgen_edge_translation_contracts)
    add_test(NAME native_pack_precision_contracts COMMAND schgen_pack_precision_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME native_output_precision_contracts COMMAND schgen_output_precision_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/output_precision_legacy.txt" --full)
    add_executable(schgen_output_pack_registry_contracts tests/output_pack_registry_contracts.cpp
        $<TARGET_OBJECTS:schgen_output_precision_observed> $<TARGET_OBJECTS:schgen_pack_precision_observed>)
    target_include_directories(schgen_output_pack_registry_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_output_pack_registry_contracts PRIVATE schgen_core)
    target_compile_options(schgen_output_pack_registry_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    schgen_disable_target_lto(schgen_output_pack_registry_contracts)
    add_test(NAME native_output_pack_registry_contracts COMMAND schgen_output_pack_registry_contracts)
    add_library(schgen_placement_precision_observed OBJECT src/placement/placement_precision.cpp)
    target_include_directories(schgen_placement_precision_observed PRIVATE include)
    target_compile_options(schgen_placement_precision_observed PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_placement_precision_observed)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(schgen_placement_precision_observed PRIVATE -finstrument-functions-after-inlining)
    else()
        target_compile_options(schgen_placement_precision_observed PRIVATE -finstrument-functions -fno-inline)
    endif()
    foreach(family placement_precision placement_precision_registry pcb_orientation)
        add_executable(schgen_${family}_contracts tests/${family}_contracts.cpp
            $<TARGET_OBJECTS:schgen_placement_precision_observed>)
        target_include_directories(schgen_${family}_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
        target_link_libraries(schgen_${family}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${family}_contracts PRIVATE
            -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
        schgen_disable_target_lto(schgen_${family}_contracts)
        add_test(NAME native_${family}_contracts COMMAND schgen_${family}_contracts
            "${CMAKE_CURRENT_SOURCE_DIR}/..")
    endforeach()
    add_executable(schgen_placement_precision_source_contracts tests/placement_precision_audit_contracts.cpp)
    target_link_libraries(schgen_placement_precision_source_contracts PRIVATE schgen_core)
    target_compile_options(schgen_placement_precision_source_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_placement_precision_source_contracts COMMAND schgen_placement_precision_source_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_library(schgen_stage_precision_observed OBJECT src/core/stage_precision.cpp)
    target_include_directories(schgen_stage_precision_observed PRIVATE include)
    target_compile_options(schgen_stage_precision_observed PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    # Instrument only the scalar TU. Separate caller TUs, without LTO, retain
    # every real entry while avoiding instrumentation of inlined map helpers.
    schgen_disable_target_lto(schgen_stage_precision_observed)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(schgen_stage_precision_observed PRIVATE -finstrument-functions-after-inlining)
    else()
        target_compile_options(schgen_stage_precision_observed PRIVATE -finstrument-functions -fno-inline)
    endif()
    add_executable(schgen_stage_precision_contracts tests/stage_precision_contracts.cpp
        $<TARGET_OBJECTS:schgen_stage_precision_observed>)
    target_include_directories(schgen_stage_precision_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_stage_precision_contracts PRIVATE schgen_core)
    target_compile_options(schgen_stage_precision_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_stage_precision_contracts)
    add_test(NAME native_stage_precision_contracts COMMAND schgen_stage_precision_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_stage_precision_source_contracts tests/stage_precision_audit_contracts.cpp)
    target_link_libraries(schgen_stage_precision_source_contracts PRIVATE schgen_core)
    target_compile_options(schgen_stage_precision_source_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_stage_precision_source_contracts COMMAND schgen_stage_precision_source_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_library(schgen_occupancy_precision_observed OBJECT src/placement/occupancy_precision.cpp)
    target_include_directories(schgen_occupancy_precision_observed PRIVATE include)
    target_compile_options(schgen_occupancy_precision_observed PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    # Callers are separate translation units, without LTO: all six external
    # operation entries remain visible. Do not instrument every inlined map
    # helper; that can dominate the real-board independent-count proof.
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(schgen_occupancy_precision_observed PRIVATE -finstrument-functions-after-inlining)
    else()
        target_compile_options(schgen_occupancy_precision_observed PRIVATE -finstrument-functions -fno-inline)
    endif()
    schgen_disable_target_lto(schgen_occupancy_precision_observed)
    add_executable(schgen_occupancy_cell_counter_contracts tests/occupancy_cell_counter_contracts.cpp
        $<TARGET_OBJECTS:schgen_occupancy_precision_observed>)
    target_link_libraries(schgen_occupancy_cell_counter_contracts PRIVATE schgen_core)
    target_compile_options(schgen_occupancy_cell_counter_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_occupancy_cell_counter_contracts)
    add_test(NAME native_occupancy_cell_counter_contracts COMMAND schgen_occupancy_cell_counter_contracts)
    add_executable(schgen_occupancy_precision_contracts tests/occupancy_precision_contracts.cpp
        $<TARGET_OBJECTS:schgen_occupancy_precision_observed>)
    target_link_libraries(schgen_occupancy_precision_contracts PRIVATE schgen_core)
    target_compile_options(schgen_occupancy_precision_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_occupancy_precision_contracts)
    add_test(NAME native_occupancy_precision_contracts COMMAND schgen_occupancy_precision_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    # Only the private operation object is instrumented. Its actual function
    # entries independently verify producer counters; production stays untouched.
    add_library(schgen_precision_observed OBJECT src/core/precision_ops.cpp)
    target_include_directories(schgen_precision_observed PRIVATE include)
    target_compile_options(schgen_precision_observed PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off -finstrument-functions -fno-inline)
    schgen_disable_target_lto(schgen_precision_observed)
    add_executable(schgen_precision_accounting_contracts tests/precision_accounting_contracts.cpp
        $<TARGET_OBJECTS:schgen_precision_observed>)
    target_include_directories(schgen_precision_accounting_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_precision_accounting_contracts PRIVATE schgen_core)
    target_compile_options(schgen_precision_accounting_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_precision_accounting_contracts)
    add_test(NAME native_precision_accounting_contracts COMMAND schgen_precision_accounting_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_connector_precision_contracts tests/connector_precision_contracts.cpp
        $<TARGET_OBJECTS:schgen_precision_observed>)
    target_include_directories(schgen_connector_precision_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_connector_precision_contracts PRIVATE schgen_core)
    target_compile_options(schgen_connector_precision_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_connector_precision_contracts)
    add_test(NAME native_connector_precision_contracts COMMAND schgen_connector_precision_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_floorplan_precision_contracts tests/floorplan_precision_contracts.cpp
        $<TARGET_OBJECTS:schgen_precision_observed>)
    target_include_directories(schgen_floorplan_precision_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_floorplan_precision_contracts PRIVATE schgen_core)
    target_compile_options(schgen_floorplan_precision_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_floorplan_precision_contracts)
    add_test(NAME native_floorplan_precision_contracts COMMAND schgen_floorplan_precision_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    foreach(family regression_cli regression_rc_smoke)
        add_executable(schgen_${family}_contracts tests/${family}_contracts.cpp)
        target_link_libraries(schgen_${family}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${family}_contracts PRIVATE
            -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    endforeach()
    add_test(NAME native_regression_cli_contracts
        COMMAND schgen_regression_cli_contracts "${CMAKE_COMMAND}" "${CMAKE_CTEST_COMMAND}")
    set_tests_properties(native_regression_cli_contracts PROPERTIES TIMEOUT 120)
    add_test(NAME native_regression_rc_smoke
        COMMAND schgen_regression_rc_smoke_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    set_tests_properties(native_regression_rc_smoke PROPERTIES TIMEOUT 120 LABELS "live-kicad")
    target_link_libraries(schgen_net_contract_contracts PRIVATE schgen_core)
    target_compile_options(schgen_net_contract_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_net_contract_contracts COMMAND schgen_net_contract_contracts "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/net-contract-contract-output")
    add_library(schgen_example_devkit STATIC tests/example_devkit.cpp tests/example_devkit_build.cpp)
    target_link_libraries(schgen_example_devkit PUBLIC schgen_core)
    target_compile_options(schgen_example_devkit PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_executable(schgen_example_devkit_contracts tests/example_devkit_contracts.cpp)
    target_link_libraries(schgen_example_devkit_contracts PRIVATE schgen_example_devkit)
    target_compile_options(schgen_example_devkit_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_example_devkit_contracts COMMAND schgen_example_devkit_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME native_example_devkit_live_contracts COMMAND schgen_example_devkit_contracts "${CMAKE_CURRENT_SOURCE_DIR}/.." --live)
    set_tests_properties(native_example_devkit_live_contracts PROPERTIES LABELS live-kicad)
    add_executable(schgen_board_policy_contracts tests/board_policy_contracts.cpp)
    add_executable(schgen_buried_policy_contracts tests/buried_policy_contracts.cpp)
    target_include_directories(schgen_buried_policy_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_buried_policy_contracts PRIVATE schgen_core)
    target_compile_options(schgen_buried_policy_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_buried_policy_contracts COMMAND schgen_buried_policy_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." --compiler)
    target_include_directories(schgen_board_policy_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    add_executable(schgen_board_policy_migration_contracts tests/board_policy_migration_contracts.cpp)
    target_include_directories(schgen_board_policy_migration_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_board_policy_migration_contracts PRIVATE schgen_core)
    target_compile_options(schgen_board_policy_migration_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_board_policy_migration_contracts COMMAND schgen_board_policy_migration_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_native_cpp_auditor_contracts tests/native_cpp_auditor_contracts.cpp)
    target_link_libraries(schgen_native_cpp_auditor_contracts PRIVATE schgen_core)
    target_compile_options(schgen_native_cpp_auditor_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_cpp_auditor_contracts COMMAND schgen_native_cpp_auditor_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    target_link_libraries(schgen_board_policy_contracts PRIVATE schgen_core)
    target_compile_options(schgen_board_policy_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_board_policy_contracts COMMAND schgen_board_policy_contracts "${CMAKE_CURRENT_SOURCE_DIR}/.." --compiler)
    add_executable(schgen_experiment_observer_contracts tests/experiment_observer_contracts.cpp)
    add_executable(schgen_experiment_tools_contracts tests/experiment_tools_contracts.cpp)
    target_link_libraries(schgen_experiment_tools_contracts PRIVATE schgen_core)
    target_compile_options(schgen_experiment_tools_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_experiment_tools_contracts COMMAND schgen_experiment_tools_contracts "${CMAKE_CURRENT_SOURCE_DIR}/.." --live)
    target_include_directories(schgen_experiment_observer_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_experiment_observer_contracts PRIVATE schgen_core)
    target_compile_options(schgen_experiment_observer_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_experiment_observer_contracts COMMAND schgen_experiment_observer_contracts "${CMAKE_CURRENT_SOURCE_DIR}/.." --live)
    target_include_directories(schgen_board_pipeline_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_board_pipeline_contracts PRIVATE schgen_core PNG::PNG)
    target_compile_options(schgen_board_pipeline_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_board_pipeline_contracts COMMAND schgen_board_pipeline_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME native_board_pipeline_live_contracts COMMAND schgen_board_pipeline_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." --live-kicad)
    add_test(NAME native_single_sheet_live COMMAND schgen build pd_input
        --repo "${CMAKE_CURRENT_SOURCE_DIR}/.." --project devkit_mini --no-render
        -o "${CMAKE_CURRENT_BINARY_DIR}/single-sheet-live")
    set_tests_properties(native_board_pipeline_live_contracts native_single_sheet_live
        PROPERTIES LABELS "live-kicad")
    add_executable(schgen_power_sequence_contracts tests/power_sequence_contracts.cpp)
    target_link_libraries(schgen_power_sequence_contracts PRIVATE schgen_core)
    target_compile_options(schgen_power_sequence_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_power_sequence_contracts COMMAND schgen_power_sequence_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_i2c_collision_contracts tests/i2c_collision_contracts.cpp)
    target_include_directories(schgen_i2c_collision_contracts PRIVATE ${SCHGEN_SRC_INCLUDE_DIRS})
    target_link_libraries(schgen_i2c_collision_contracts PRIVATE schgen_core)
    target_compile_options(schgen_i2c_collision_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_i2c_collision_contracts COMMAND schgen_i2c_collision_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_i2c_bus_map_contracts tests/i2c_bus_map_contracts.cpp)
    target_link_libraries(schgen_i2c_bus_map_contracts PRIVATE schgen_core)
    target_compile_options(schgen_i2c_bus_map_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_i2c_bus_map_contracts COMMAND schgen_i2c_bus_map_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_board_entry_contracts tests/board_entry_contracts.cpp)
    target_link_libraries(schgen_board_entry_contracts PRIVATE schgen_core)
    target_compile_options(schgen_board_entry_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_board_entry_contracts COMMAND schgen_board_entry_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_module_pin_map_contracts tests/module_pin_map_contracts.cpp)
    target_link_libraries(schgen_module_pin_map_contracts PRIVATE schgen_core)
    target_compile_options(schgen_module_pin_map_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_module_pin_map_contracts COMMAND schgen_module_pin_map_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_connector_pinout_contracts tests/connector_pinout_contracts.cpp)
    target_link_libraries(schgen_connector_pinout_contracts PRIVATE schgen_core)
    target_compile_options(schgen_connector_pinout_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_connector_pinout_contracts COMMAND schgen_connector_pinout_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_rated_bom_contracts tests/rated_bom_contracts.cpp)
    target_link_libraries(schgen_rated_bom_contracts PRIVATE schgen_core)
    target_compile_options(schgen_rated_bom_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_rated_bom_contracts COMMAND schgen_rated_bom_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    foreach(family verification spice)
        add_executable(schgen_${family}_contracts tests/${family}_contracts.cpp)
        target_link_libraries(schgen_${family}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${family}_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
        add_test(NAME native_${family}_contracts COMMAND schgen_${family}_contracts
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/${family}")
    endforeach()
    add_executable(schgen_model_checks_contracts tests/model_checks_contracts.cpp)
    target_link_libraries(schgen_model_checks_contracts PRIVATE schgen_core)
    target_compile_options(schgen_model_checks_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_model_checks_contracts COMMAND schgen_model_checks_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_constraints_contracts tests/constraints_contracts.cpp)
    target_link_libraries(schgen_constraints_contracts PRIVATE schgen_core)
    target_compile_options(schgen_constraints_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_constraints_contracts COMMAND schgen_constraints_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/constraints")
    add_executable(schgen_study_contracts tests/study_contracts.cpp)
    target_link_libraries(schgen_study_contracts PRIVATE schgen_core)
    target_compile_options(schgen_study_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_study_contracts COMMAND schgen_study_contracts)
    add_executable(schgen_subsystem_data_contracts tests/subsystem_data_contracts.cpp)
    target_link_libraries(schgen_subsystem_data_contracts PRIVATE schgen_core)
    target_compile_options(schgen_subsystem_data_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_subsystem_data_contracts COMMAND schgen_subsystem_data_contracts)
    add_executable(schgen_board_definition_contracts tests/board_definition_contracts.cpp)
    target_link_libraries(schgen_board_definition_contracts PRIVATE schgen_core)
    target_compile_options(schgen_board_definition_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_board_definition_contracts COMMAND schgen_board_definition_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_sheet_roles_contracts tests/sheet_roles_contracts.cpp)
    target_link_libraries(schgen_sheet_roles_contracts PRIVATE schgen_core)
    target_compile_options(schgen_sheet_roles_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_sheet_roles_contracts COMMAND schgen_sheet_roles_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin")
    add_executable(schgen_board_check_contracts tests/board_check_contracts.cpp)
    target_link_libraries(schgen_board_check_contracts PRIVATE schgen_core)
    target_compile_options(schgen_board_check_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_board_check_contracts COMMAND schgen_board_check_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/catalog.bin")
    add_executable(schgen_fabricator_contracts tests/fabricator_contracts.cpp)
    target_link_libraries(schgen_fabricator_contracts PRIVATE schgen_core)
    target_compile_options(schgen_fabricator_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_fabricator_contracts COMMAND schgen_fabricator_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_order_files_contracts tests/order_files_contracts.cpp)
    target_link_libraries(schgen_order_files_contracts PRIVATE schgen_core)
    target_compile_options(schgen_order_files_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_order_files_contracts COMMAND schgen_order_files_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_assembly_contracts tests/assembly_contracts.cpp)
    target_link_libraries(schgen_assembly_contracts PRIVATE schgen_core)
    target_compile_options(schgen_assembly_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_assembly_contracts COMMAND schgen_assembly_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_part_ratings_contracts tests/part_ratings_contracts.cpp)
    target_link_libraries(schgen_part_ratings_contracts PRIVATE schgen_core)
    target_compile_options(schgen_part_ratings_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_part_ratings_contracts COMMAND schgen_part_ratings_contracts)
    add_executable(schgen_fuse_rule_contracts tests/fuse_rule_contracts.cpp)
    target_link_libraries(schgen_fuse_rule_contracts PRIVATE schgen_core)
    target_compile_options(schgen_fuse_rule_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_fuse_rule_contracts COMMAND schgen_fuse_rule_contracts)
    add_executable(schgen_land_spacing_contracts tests/land_spacing_contracts.cpp)
    target_link_libraries(schgen_land_spacing_contracts PRIVATE schgen_core)
    target_compile_options(schgen_land_spacing_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_land_spacing_contracts COMMAND schgen_land_spacing_contracts)
    add_executable(schgen_ladder_stub_rule_contracts tests/ladder_stub_rule_contracts.cpp)
    target_link_libraries(schgen_ladder_stub_rule_contracts PRIVATE schgen_core)
    target_compile_options(schgen_ladder_stub_rule_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_ladder_stub_rule_contracts COMMAND schgen_ladder_stub_rule_contracts)
    add_executable(schgen_module_mating_contracts tests/module_mating_contracts.cpp)
    target_link_libraries(schgen_module_mating_contracts PRIVATE schgen_core)
    target_compile_options(schgen_module_mating_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_module_mating_contracts COMMAND schgen_module_mating_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_board_power_contracts tests/board_power_contracts.cpp)
    target_link_libraries(schgen_board_power_contracts PRIVATE schgen_core)
    target_compile_options(schgen_board_power_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_board_power_contracts COMMAND schgen_board_power_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_part_connector_facts_contracts tests/part_connector_facts_contracts.cpp)
    target_link_libraries(schgen_part_connector_facts_contracts PRIVATE schgen_core)
    target_compile_options(schgen_part_connector_facts_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_part_connector_facts_contracts COMMAND schgen_part_connector_facts_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/part-connector-facts-contract-output")
    add_executable(schgen_plug_path_contracts tests/plug_path_contracts.cpp)
    target_link_libraries(schgen_plug_path_contracts PRIVATE schgen_core)
    target_compile_options(schgen_plug_path_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_plug_path_contracts COMMAND schgen_plug_path_contracts)
    add_executable(schgen_pcb_dfm_contracts tests/pcb_dfm_contracts.cpp)
    target_link_libraries(schgen_pcb_dfm_contracts PRIVATE schgen_core)
    target_compile_options(schgen_pcb_dfm_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_pcb_dfm_contracts COMMAND schgen_pcb_dfm_contracts)
    add_executable(schgen_part_engineering_facts_contracts tests/part_engineering_facts_contracts.cpp)
    target_link_libraries(schgen_part_engineering_facts_contracts PRIVATE schgen_core)
    target_compile_options(schgen_part_engineering_facts_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_part_engineering_facts_contracts COMMAND schgen_part_engineering_facts_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/part-engineering-facts-contract-output")
    add_executable(schgen_escape_triage_contracts tests/escape_triage_contracts.cpp)
    target_link_libraries(schgen_escape_triage_contracts PRIVATE schgen_core)
    target_compile_options(schgen_escape_triage_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_escape_triage_contracts COMMAND schgen_escape_triage_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME native_study_cli_needs_stackups COMMAND schgen study layers
        --config "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/study/no_study.json")
    set_tests_properties(native_study_cli_needs_stackups PROPERTIES
        PASS_REGULAR_EXPRESSION "study layers: no stack-ups to compare")
    add_test(NAME native_study_cli_unknown_stackup COMMAND schgen study layers
        --config "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/study/no_study.json" --stackups JLC06161H-3313,absent)
    set_tests_properties(native_study_cli_unknown_stackup PROPERTIES
        PASS_REGULAR_EXPRESSION "stack-up absent: is not in the catalogue")
    add_executable(schgen_mirror_contracts tests/mirror_contracts.cpp)
    target_link_libraries(schgen_mirror_contracts PRIVATE schgen_core)
    target_compile_options(schgen_mirror_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_mirror_contracts COMMAND schgen_mirror_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/mirror")
    add_executable(schgen_board_schematic_contracts tests/board_schematic_contracts.cpp)
    target_link_libraries(schgen_board_schematic_contracts PRIVATE schgen_core)
    target_compile_options(schgen_board_schematic_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_board_schematic_contracts COMMAND schgen_board_schematic_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/board_schematic")
    add_test(NAME native_board_schematic_requires_output COMMAND schgen board-schematic --project devkit_mini)
    set_tests_properties(native_board_schematic_requires_output PROPERTIES WILL_FAIL TRUE)
    add_executable(schgen_selftest_contracts tests/selftest_contracts.cpp)
    target_link_libraries(schgen_selftest_contracts PRIVATE schgen_core)
    target_compile_options(schgen_selftest_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_selftest_contracts COMMAND schgen_selftest_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/selftest")
    foreach(stage fanout templates chain)
        add_executable(schgen_schematic_place_${stage}_contracts tests/schematic_place_${stage}_contracts.cpp)
        target_link_libraries(schgen_schematic_place_${stage}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_schematic_place_${stage}_contracts PRIVATE
            -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
        add_test(NAME native_schematic_place_${stage}_contracts COMMAND schgen_schematic_place_${stage}_contracts
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/schematic_place_${stage}")
    endforeach()
    add_library(schgen_schematic_grid_observed OBJECT src/core/quantize.cpp)
    target_include_directories(schgen_schematic_grid_observed PRIVATE include)
    target_compile_options(schgen_schematic_grid_observed PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off -finstrument-functions -fno-inline)
    schgen_disable_target_lto(schgen_schematic_grid_observed)
    add_executable(schgen_schematic_grid_receipts tests/schematic_grid_receipts.cpp
        tests/schematic_grid_entry_observer.cpp $<TARGET_OBJECTS:schgen_schematic_grid_observed>)
    target_link_libraries(schgen_schematic_grid_receipts PRIVATE schgen_core)
    target_compile_options(schgen_schematic_grid_receipts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    schgen_disable_target_lto(schgen_schematic_grid_receipts)
    add_test(NAME native_schematic_grid_receipts COMMAND schgen_schematic_grid_receipts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_schematic_place_pages_contracts tests/schematic_place_pages_contracts.cpp)
    target_link_libraries(schgen_schematic_place_pages_contracts PRIVATE schgen_core)
    target_compile_options(schgen_schematic_place_pages_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_schematic_place_pages_contracts COMMAND schgen_schematic_place_pages_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_board_pages_contracts tests/board_pages_contracts.cpp)
    target_link_libraries(schgen_board_pages_contracts PRIVATE schgen_core)
    target_compile_options(schgen_board_pages_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_board_pages_contracts COMMAND schgen_board_pages_contracts "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME native_board_pages_live_contracts COMMAND schgen_board_pages_contracts "${CMAKE_CURRENT_SOURCE_DIR}/.." --live)
    set_tests_properties(native_board_pages_live_contracts PROPERTIES LABELS "live-kicad")
    add_executable(schgen_schematic_place_core_contracts tests/schematic_place_core_contracts.cpp)
    target_link_libraries(schgen_schematic_place_core_contracts PRIVATE schgen_core)
    target_compile_options(schgen_schematic_place_core_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_schematic_place_core_contracts COMMAND schgen_schematic_place_core_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_schematic_place_patterns_contracts tests/schematic_place_patterns_contracts.cpp)
    target_link_libraries(schgen_schematic_place_patterns_contracts PRIVATE schgen_core)
    target_compile_options(schgen_schematic_place_patterns_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_schematic_place_patterns_contracts COMMAND schgen_schematic_place_patterns_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_schematic_place_labels_contracts tests/schematic_place_labels_contracts.cpp)
    target_link_libraries(schgen_schematic_place_labels_contracts PRIVATE schgen_core)
    target_compile_options(schgen_schematic_place_labels_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_schematic_place_labels_contracts COMMAND schgen_schematic_place_labels_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME native_schematic_place_labels_live_contracts COMMAND schgen_schematic_place_labels_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/.." --live)
    set_tests_properties(native_schematic_place_labels_live_contracts PROPERTIES LABELS "live-kicad")
    add_executable(schgen_design_rules_contracts tests/design_rules_contracts.cpp)
    target_link_libraries(schgen_design_rules_contracts PRIVATE schgen_core)
    target_compile_options(schgen_design_rules_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_design_rules_contracts COMMAND schgen_design_rules_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/design_rules")
    add_test(NAME native_design_rules_reject_missing_pullups COMMAND schgen design-rules
        --repo "${CMAKE_CURRENT_SOURCE_DIR}/.." --project devkit_mini power_mon)
    set_tests_properties(native_design_rules_reject_missing_pullups PROPERTIES WILL_FAIL TRUE)
    add_test(NAME native_design_rules_reject_som_option COMMAND schgen design-rules --som ignored)
    set_tests_properties(native_design_rules_reject_som_option PROPERTIES WILL_FAIL TRUE)
    add_executable(schgen_netlist_gate_contracts tests/netlist_gate_contracts.cpp)
    target_link_libraries(schgen_netlist_gate_contracts PRIVATE schgen_core)
    target_compile_options(schgen_netlist_gate_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_netlist_gate_contracts COMMAND schgen_netlist_gate_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/netlist_gate")
    add_executable(schgen_schematic_route_contracts tests/schematic_route_contracts.cpp)
    target_link_libraries(schgen_schematic_route_contracts PRIVATE schgen_core)
    target_compile_options(schgen_schematic_route_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_schematic_route_contracts COMMAND schgen_schematic_route_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/schematic_route" "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_schematic_visual_corrections tests/schematic_visual_corrections.cpp)
    target_link_libraries(schgen_schematic_visual_corrections PRIVATE schgen_core)
    target_compile_options(schgen_schematic_visual_corrections PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_schematic_visual_corrections COMMAND schgen_schematic_visual_corrections
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/schematic_place_templates")
    add_test(NAME native_schematic_visual_render_corrections COMMAND schgen_schematic_visual_corrections
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/schematic_place_templates"
        "${CMAKE_CURRENT_BINARY_DIR}/schematic-visual-correction-renders")
    add_executable(schgen_schematic_contracts tests/schematic_contracts.cpp)
    target_link_libraries(schgen_schematic_contracts PRIVATE schgen_core)
    target_compile_options(schgen_schematic_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_schematic_contracts COMMAND schgen_schematic_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/schematic")
    foreach(stage symbols validation devkit_design)
        add_executable(schgen_${stage}_contracts tests/${stage}_contracts.cpp)
        target_link_libraries(schgen_${stage}_contracts PRIVATE schgen_core)
        target_compile_options(schgen_${stage}_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
        add_test(NAME native_${stage}_contracts COMMAND schgen_${stage}_contracts
            "${CMAKE_CURRENT_SOURCE_DIR}/..")
    endforeach()
    add_executable(schgen_project_outputs_contracts tests/project_outputs_contracts.cpp)
    target_link_libraries(schgen_project_outputs_contracts PRIVATE schgen_core)
    target_compile_options(schgen_project_outputs_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_project_outputs_contracts COMMAND schgen_project_outputs_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_link_contracts tests/link_contracts.cpp)
    target_link_libraries(schgen_link_contracts PRIVATE schgen_core)
    target_compile_options(schgen_link_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_link_contracts COMMAND schgen_link_contracts)
    add_executable(schgen_project_contracts tests/project_contracts.cpp)
    target_link_libraries(schgen_project_contracts PRIVATE schgen_core)
    target_compile_options(schgen_project_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_project_contracts COMMAND schgen_project_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_som_interface_contracts tests/som_interface_contracts.cpp)
    target_link_libraries(schgen_som_interface_contracts PRIVATE schgen_core)
    target_compile_options(schgen_som_interface_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_som_interface_contracts COMMAND schgen_som_interface_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    add_executable(schgen_project_catalog_contracts tests/project_catalog_contracts.cpp)
    target_link_libraries(schgen_project_catalog_contracts PRIVATE schgen_core)
    target_compile_options(schgen_project_catalog_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_project_catalog_contracts COMMAND schgen_project_catalog_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_bom_contracts tests/bom_contracts.cpp)
    target_link_libraries(schgen_bom_contracts PRIVATE schgen_core)
    target_compile_options(schgen_bom_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_bom_contracts COMMAND schgen_bom_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    foreach(project carrier devkit_mini)
        add_test(NAME native_project_${project} COMMAND schgen project-check
            --repo "${CMAKE_CURRENT_SOURCE_DIR}/.." --project ${project})
        add_test(NAME native_electrical_${project} COMMAND schgen circuit-check
            --repo "${CMAKE_CURRENT_SOURCE_DIR}/.." --project ${project})
        add_test(NAME native_design_rules_${project} COMMAND schgen design-rules
            --repo "${CMAKE_CURRENT_SOURCE_DIR}/.." --project ${project})
        add_test(NAME native_testpoints_${project} COMMAND schgen testpoints
            --repo "${CMAKE_CURRENT_SOURCE_DIR}/.." --project ${project})
    endforeach()
    add_executable(schgen_circuit_semantic_contracts tests/circuit_semantic_contracts.cpp)
    target_link_libraries(schgen_circuit_semantic_contracts PRIVATE schgen_core)
    target_compile_options(schgen_circuit_semantic_contracts PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_circuit_semantic_contracts COMMAND schgen_circuit_semantic_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/../boards/carrier/outputs/subsystems")
    add_executable(schgen_xdc_contracts tests/xdc_contracts.cpp)
    target_link_libraries(schgen_xdc_contracts PRIVATE schgen_core)
    target_compile_options(schgen_xdc_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_xdc_contracts COMMAND schgen_xdc_contracts
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/xdc_golden.xdc")
    foreach(contract numeric_contracts placement_search)
        add_executable(schgen_${contract} tests/${contract}.cpp)
        target_link_libraries(schgen_${contract} PRIVATE schgen_core)
        target_compile_options(schgen_${contract} PRIVATE -Wall -Wextra -Wpedantic -Werror)
        add_test(NAME native_${contract} COMMAND schgen_${contract})
    endforeach()
    add_executable(schgen_catalog_lifecycle tests/catalog_lifecycle.cpp)
    target_link_libraries(schgen_catalog_lifecycle PRIVATE schgen_core)
    target_compile_options(schgen_catalog_lifecycle PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_catalog_lifecycle COMMAND schgen_catalog_lifecycle
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_executable(schgen_kernel_contracts tests/kernel_contracts.cpp)
    target_link_libraries(schgen_kernel_contracts PRIVATE schgen_core)
    target_compile_options(schgen_kernel_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    foreach(contract rounding sexpr routing seating placement_limits ratsnest)
        add_test(NAME native_${contract} COMMAND schgen_kernel_contracts ${contract})
    endforeach()
    add_executable(schgen_conflict_suite_contracts tests/conflict_suite_contracts.cpp)
    target_link_libraries(schgen_conflict_suite_contracts PRIVATE schgen_core)
    target_compile_options(schgen_conflict_suite_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror -ffp-contract=off)
    add_test(NAME native_conflict_suite_contracts COMMAND schgen_conflict_suite_contracts)
    add_test(NAME native_self_check COMMAND schgen self-check)
    add_test(NAME native_help COMMAND schgen --help)
    add_executable(schgen_initial_outline_cli_contracts tests/initial_outline_cli_contracts.cpp)
    target_link_libraries(schgen_initial_outline_cli_contracts PRIVATE schgen_core)
    target_compile_options(schgen_initial_outline_cli_contracts PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME native_initial_outline_cli_contracts COMMAND schgen_initial_outline_cli_contracts $<TARGET_FILE:schgen>)
    add_test(NAME native_subsystem_check_cli COMMAND schgen subsystem-check --project carrier --repo "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME native_carrier_check_cli COMMAND schgen carrier-check --project carrier --repo "${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME native_devkit_check_cli COMMAND schgen carrier-check --project devkit_mini --repo "${CMAKE_CURRENT_SOURCE_DIR}/..")
    foreach(command board build nets chir-rung w11-sweep w12-bound w12-stageprobe dump-circuits
            selftest project-check circuit-check som-interface xdc bom link
            design-rules testpoints board-schematic pcb-stage pcb-drc subsystem-new render3d board-step
            model3d-check gallery diagram si-constraints fab-profile manifest preflight
            constraints powertree thermal part-rules bom-values footprint-pads pin-completeness symbol-law
            spice power-sequence subsystem-check carrier-check check floorplan compose
            conflict-crop conflict-promote conflict-test)
        add_test(NAME native_${command}_help COMMAND schgen ${command} --help --repo /nonexistent/schgen-help-must-not-read)
    endforeach()
    add_test(NAME native_part_import_help COMMAND schgen part-import --help
        --parts-root /nonexistent/schgen-help-must-not-write --from-json /nonexistent/schgen-help-must-not-read)
    add_test(NAME native_reject_board COMMAND schgen board --skip-audits)
    add_test(NAME native_reject_self_check_args COMMAND schgen self-check extra)
    add_test(NAME native_reject_missing_catalog_args COMMAND schgen catalog-compile)
    set_tests_properties(native_reject_board native_reject_self_check_args
        native_reject_missing_catalog_args PROPERTIES WILL_FAIL TRUE)
endif()
