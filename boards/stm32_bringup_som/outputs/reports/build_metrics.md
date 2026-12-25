# Build Metrics: stm32_bringup_som

| Metric | Value |
| --- | --- |
| Verdict | PASS |
| Total Wall Time (s) | 479.729 |
| Gates (pass / fail / skip) | 77 / 3 / 0 |
| Envelope (W x D x T mm) | 50.000 x 42.000 x 1.600 |
| Area (mm^2) | 2100.000 |
| Renders (3D views / layers) | 8 / 14 |

## Stage Timings

| Stage | Seconds |
| --- | ---: |
| pipeline_setup_and_other | 0.005 |
| inputs | 0.005 |
| authoring_audit | 10.655 |
| authoring_guard_reporting_and_recheck | 0.000 |
| input_factory_generation_and_ir_conversion | 0.007 |
| input_circuit_validation | 0.001 |
| input_publication | 0.008 |
| board_definition | 0.034 |
| subsystem_structure | 0.025 |
| carrier_structure | 0.006 |
| sheet_prepare_other | 0.001 |
| sheet_place_route_with_internal_checks | 0.018 |
| sheet_parallel_checks_and_render_wall | 13.499 |
| symbol_law | 0.000 |
| link | 0.002 |
| constraints | 0.001 |
| diagram | 0.001 |
| board_schematic | 4.208 |
| bom_footprints | 0.000 |
| power_tree | 0.002 |
| rail_ampacity | 0.000 |
| testpoints | 0.000 |
| design_rules | 0.001 |
| part_rules | 0.001 |
| bom_values | 0.001 |
| footprint_pads | 0.005 |
| pin_completeness | 0.001 |
| spice | 0.151 |
| xdc | 1.500 |
| power_sequence | 0.001 |
| model3d | 5.128 |
| i2c_bus_map | 0.001 |
| module_pin_map | 1.503 |
| connector_pinout | 0.001 |
| assembly_codes | 0.002 |
| bom_ratings | 0.000 |
| pcb | 0.035 |
| pcb_input_loading_and_netlist_validation | 1.169 |
| pcb_build_model_with_internal_checks | 9.692 |
| pcb_layout_squeeze | 0.745 |
| pcb_seed_routing | 363.081 |
| pcb_render | 0.014 |
| placement_requirements | 0.002 |
| pcb_drc | 1.581 |
| routing | 0.003 |
| pcb_routing | 0.004 |
| pcb_geometry | 0.073 |
| testpoint_map | 0.001 |
| decoupling_report | 0.001 |
| assembly | 0.073 |
| ratsnest_images | 0.119 |
| thermal | 0.011 |
| copper_debt | 0.038 |
| order_files | 0.003 |
| fab_profile | 0.053 |
| stage_movement | 0.000 |
| floorplan | 0.001 |
| render3d | 34.696 |
| render_layers | 18.867 |
| gallery | 0.001 |
| si | 0.001 |
| manifest | 0.024 |
| golden | 0.789 |
| contract_coverage_lint | 0.001 |
| fallbacks | 0.000 |
| ledger_import | 0.001 |
| quantize_census | 0.000 |
| source_audit | 11.850 |
| pipeline_doc | 0.000 |

## Gate Statuses

| Gate | Mandatory | Status |
| --- | --- | --- |
| authoring_purity | yes | PASS |
| inputs | yes | PASS |
| layout_intent | yes | PASS |
| board_definition | yes | PASS |
| subsystem_structure | yes | PASS |
| carrier_structure | yes | PASS |
| sheet_gates | yes | PASS |
| sheet_render | no | PASS |
| cc | yes | PASS |
| symbol_law | yes | PASS |
| link | yes | PASS |
| constraints | yes | PASS |
| diagram | yes | PASS |
| board_schematic | yes | PASS |
| root_erc | no | PASS |
| bom_footprints | yes | PASS |
| power_tree | yes | PASS |
| rail_ampacity | yes | PASS |
| testpoints | yes | PASS |
| design_rules | yes | PASS |
| part_rules | yes | PASS |
| bom_values | yes | PASS |
| footprint_pads | yes | PASS |
| pin_completeness | no | PASS |
| spice | yes | PASS |
| xdc | yes | PASS |
| power_sequence | yes | PASS |
| model3d | yes | PASS |
| i2c_bus_map | yes | PASS |
| module_pin_map | yes | PASS |
| connector_pinout | yes | PASS |
| assembly_codes | yes | PASS |
| bom_ratings | yes | PASS |
| native_policy | yes | PASS |
| power_layer | yes | PASS |
| pcb | yes | PASS |
| placement_requirements | yes | PASS |
| pcb_drc | yes | PASS |
| route_ready | yes | PASS |
| routing | yes | PASS |
| ratsnest | yes | PASS |
| placement_mech | yes | PASS |
| connector_model | yes | PASS |
| connector_spacing | yes | PASS |
| plug_path | yes | PASS |
| test_point_stubs | yes | PASS |
| refdes_silk | yes | PASS |
| placement_contract | yes | PASS |
| placement_flow | yes | PASS |
| contract_coverage | no | PASS |
| floorplan_composition | no | PASS |
| return_stitch | yes | PASS |
| escape_lanes | yes | PASS |
| placement_integrity | yes | PASS |
| return_path | no | FAIL |
| fanout | yes | PASS |
| pcb_geometry | yes | PASS |
| testpoint_map | yes | PASS |
| decoupling_report | yes | PASS |
| assembly | yes | PASS |
| ratsnest_images | no | PASS |
| thermal | yes | PASS |
| copper_debt | yes | PASS |
| order_files | yes | PASS |
| assembly_parts | yes | PASS |
| fab_profile | yes | PASS |
| stage_movement | yes | PASS |
| floorplan | yes | PASS |
| render3d | no | PASS |
| render_layers | no | PASS |
| gallery | yes | PASS |
| si | yes | PASS |
| manifest | yes | PASS |
| golden | no | FAIL |
| contract_coverage_lint | no | FAIL |
| fallbacks | yes | PASS |
| ledger_import | yes | PASS |
| quantize_census | yes | PASS |
| ledger | yes | PASS |
| pipeline_doc | yes | PASS |
