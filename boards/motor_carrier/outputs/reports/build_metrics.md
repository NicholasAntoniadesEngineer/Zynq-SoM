# Build Metrics: motor_carrier

| Metric | Value |
| --- | --- |
| Verdict | PASS |
| Total Wall Time (s) | 4810.447 |
| Gates (pass / fail / skip) | 76 / 4 / 0 |
| Envelope (W x D x T mm) | 105.000 x 122.250 x 1.600 |
| Area (mm^2) | 12836.250 |
| Renders (3D views / layers) | 8 / 11 |

## Stage Timings

| Stage | Seconds |
| --- | ---: |
| pipeline_setup_and_other | 0.008 |
| inputs | 0.011 |
| authoring_audit | 10.645 |
| authoring_guard_reporting_and_recheck | 0.001 |
| input_factory_generation_and_ir_conversion | 0.017 |
| input_circuit_validation | 0.004 |
| input_publication | 0.018 |
| board_definition | 0.055 |
| subsystem_structure | 0.025 |
| carrier_structure | 0.012 |
| sheet_prepare_other | 0.004 |
| sheet_place_route_with_internal_checks | 6.251 |
| sheet_parallel_checks_and_render_wall | 27.626 |
| symbol_law | 0.000 |
| link | 0.002 |
| constraints | 0.001 |
| diagram | 0.001 |
| board_schematic | 6.611 |
| bom_footprints | 0.001 |
| power_tree | 0.004 |
| rail_ampacity | 0.000 |
| testpoints | 0.000 |
| design_rules | 0.002 |
| part_rules | 0.002 |
| bom_values | 0.001 |
| footprint_pads | 0.013 |
| pin_completeness | 0.001 |
| spice | 0.250 |
| xdc | 1.485 |
| power_sequence | 0.001 |
| model3d | 5.160 |
| i2c_bus_map | 0.001 |
| module_pin_map | 1.472 |
| connector_pinout | 0.001 |
| assembly_codes | 0.003 |
| bom_ratings | 0.001 |
| pcb | 0.034 |
| pcb_input_loading_and_netlist_validation | 1.891 |
| pcb_build_model_with_internal_checks | 27.448 |
| pcb_layout_squeeze | 310.255 |
| pcb_seed_routing | 4321.808 |
| pcb_render | 0.036 |
| placement_requirements | 0.003 |
| pcb_drc | 5.041 |
| routing | 0.007 |
| pcb_routing | 0.010 |
| pcb_geometry | 0.169 |
| testpoint_map | 0.001 |
| decoupling_report | 0.002 |
| assembly | 0.415 |
| ratsnest_images | 0.790 |
| thermal | 0.035 |
| copper_debt | 0.086 |
| order_files | 0.008 |
| fab_profile | 0.064 |
| stage_movement | 0.000 |
| floorplan | 0.001 |
| render3d | 55.929 |
| render_layers | 10.713 |
| gallery | 0.002 |
| si | 0.002 |
| manifest | 0.071 |
| golden | 1.711 |
| contract_coverage_lint | 0.002 |
| fallbacks | 0.001 |
| ledger_import | 0.001 |
| quantize_census | 0.001 |
| source_audit | 14.167 |
| pipeline_doc | 0.002 |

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
