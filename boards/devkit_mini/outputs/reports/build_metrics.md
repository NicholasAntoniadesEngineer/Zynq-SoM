# Build Metrics: devkit_mini

| Metric | Value |
| --- | --- |
| Verdict | PASS |
| Total Wall Time (s) | 1016.554 |
| Gates (pass / fail / skip) | 76 / 4 / 0 |
| Envelope (W x D x T mm) | 80.000 x 70.000 x 1.600 |
| Area (mm^2) | 5600.000 |
| Renders (3D views / layers) | 8 / 9 |

## Stage Timings

| Stage | Seconds |
| --- | ---: |
| pipeline_setup_and_other | 0.006 |
| inputs | 0.007 |
| authoring_audit | 10.096 |
| authoring_guard_reporting_and_recheck | 0.001 |
| input_factory_generation_and_ir_conversion | 0.012 |
| input_circuit_validation | 0.002 |
| input_publication | 0.010 |
| board_definition | 0.045 |
| subsystem_structure | 0.026 |
| carrier_structure | 0.007 |
| sheet_prepare_other | 0.002 |
| sheet_place_route_with_internal_checks | 1.146 |
| sheet_parallel_checks_and_render_wall | 12.835 |
| symbol_law | 0.000 |
| link | 0.002 |
| constraints | 0.001 |
| diagram | 0.001 |
| board_schematic | 4.156 |
| bom_footprints | 0.001 |
| power_tree | 0.002 |
| rail_ampacity | 0.000 |
| testpoints | 0.001 |
| design_rules | 0.001 |
| part_rules | 0.001 |
| bom_values | 0.001 |
| footprint_pads | 0.007 |
| pin_completeness | 0.001 |
| spice | 0.118 |
| xdc | 1.493 |
| power_sequence | 0.001 |
| model3d | 5.343 |
| i2c_bus_map | 0.001 |
| module_pin_map | 1.444 |
| connector_pinout | 0.001 |
| assembly_codes | 0.002 |
| bom_ratings | 0.001 |
| pcb | 0.024 |
| pcb_input_loading_and_netlist_validation | 1.260 |
| pcb_build_model_with_internal_checks | 6.589 |
| pcb_layout_squeeze | 646.026 |
| pcb_seed_routing | 252.438 |
| pcb_render | 0.027 |
| placement_requirements | 0.002 |
| pcb_drc | 2.194 |
| routing | 0.004 |
| pcb_routing | 0.005 |
| pcb_geometry | 0.104 |
| testpoint_map | 0.000 |
| decoupling_report | 0.001 |
| assembly | 0.118 |
| ratsnest_images | 0.271 |
| thermal | 0.014 |
| copper_debt | 0.052 |
| order_files | 0.004 |
| fab_profile | 0.063 |
| stage_movement | 0.000 |
| floorplan | 0.001 |
| render3d | 37.159 |
| render_layers | 22.220 |
| gallery | 0.001 |
| si | 0.001 |
| manifest | 0.040 |
| golden | 1.021 |
| contract_coverage_lint | 0.001 |
| fallbacks | 0.001 |
| ledger_import | 0.001 |
| quantize_census | 0.000 |
| source_audit | 10.108 |
| pipeline_doc | 0.001 |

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
| floorplan_composition | no | FAIL |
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
