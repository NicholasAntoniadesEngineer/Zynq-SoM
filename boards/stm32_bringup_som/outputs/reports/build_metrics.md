# Build Metrics: stm32_bringup_som

| Metric | Value |
| --- | --- |
| Verdict | FAIL |
| Total Wall Time (s) | 56.012 |
| Gates (pass / fail / skip) | 40 / 22 / 0 |
| Envelope (W x D x T mm) | 58.250 x 72.030 x 1.600 |
| Area (mm^2) | 4195.759 |
| Renders (3D views / layers) | 8 / 9 |

## Stage Timings

| Stage | Seconds |
| --- | ---: |
| pipeline_setup_and_other | 0.004 |
| inputs | 0.005 |
| authoring_audit | 10.818 |
| authoring_guard_reporting_and_recheck | 0.001 |
| input_factory_generation_and_ir_conversion | 0.006 |
| input_circuit_validation | 0.001 |
| input_publication | 0.005 |
| board_definition | 0.031 |
| subsystem_structure | 0.025 |
| carrier_structure | 0.005 |
| sheet_prepare_other | 0.001 |
| sheet_place_route_with_internal_checks | 0.241 |
| sheet_parallel_checks_and_render_wall | 8.559 |
| symbol_law | 0.000 |
| link | 0.001 |
| constraints | 0.001 |
| diagram | 0.001 |
| board_schematic | 3.254 |
| bom_footprints | 0.000 |
| power_tree | 0.002 |
| rail_ampacity | 0.000 |
| testpoints | 0.000 |
| design_rules | 0.001 |
| part_rules | 0.001 |
| bom_values | 0.001 |
| footprint_pads | 0.006 |
| pin_completeness | 0.001 |
| spice | 0.156 |
| xdc | 1.525 |
| power_sequence | 0.001 |
| model3d | 5.118 |
| i2c_bus_map | 0.001 |
| module_pin_map | 1.522 |
| connector_pinout | 0.000 |
| assembly_codes | 0.003 |
| bom_ratings | 0.000 |
| pcb | 0.035 |
| pcb_input_loading_and_netlist_validation | 1.010 |
| pcb_build_model_with_internal_checks | 22.968 |
| pcb_layout_squeeze | 0.000 |
| placement_requirements | 0.002 |
| pcb_drc | 0.000 |
| routing | 0.000 |
| pcb_geometry | 0.000 |
| testpoint_map | 0.000 |
| decoupling_report | 0.000 |
| assembly | 0.000 |
| ratsnest_images | 0.000 |
| thermal | 0.000 |
| copper_debt | 0.024 |
| order_files | 0.000 |
| fab_profile | 0.000 |
| stage_movement | 0.000 |
| floorplan | 0.000 |
| render3d | 0.000 |
| render_layers | 0.000 |
| gallery | 0.001 |
| si | 0.000 |
| manifest | 0.026 |
| golden | 0.621 |
| contract_coverage_lint | 0.000 |
| fallbacks | 0.000 |
| ledger_import | 0.000 |
| quantize_census | 0.000 |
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
| pcb | yes | FAIL |
| placement_requirements | yes | PASS |
| pcb_drc | yes | FAIL |
| routing | yes | FAIL |
| pcb_geometry | yes | FAIL |
| testpoint_map | yes | FAIL |
| decoupling_report | yes | FAIL |
| assembly | yes | FAIL |
| ratsnest_images | no | FAIL |
| thermal | yes | PASS |
| copper_debt | yes | PASS |
| order_files | yes | FAIL |
| fab_profile | yes | FAIL |
| stage_movement | yes | FAIL |
| floorplan | yes | FAIL |
| render3d | no | FAIL |
| render_layers | no | FAIL |
| gallery | yes | PASS |
| si | yes | FAIL |
| manifest | yes | PASS |
| golden | no | FAIL |
| contract_coverage_lint | no | FAIL |
| fallbacks | yes | FAIL |
| ledger_import | yes | FAIL |
| quantize_census | yes | FAIL |
| pipeline_doc | yes | PASS |
| assembly_parts | yes | FAIL |
| ledger | yes | FAIL |
