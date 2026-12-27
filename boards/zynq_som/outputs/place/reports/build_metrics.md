# Build Metrics: zynq_som

| Metric | Value |
| --- | --- |
| Verdict | PASS |
| Total Wall Time (s) | 82.939 |
| Gates (pass / fail / skip) | 35 / 0 / 1 |
| Renders (3D views / layers) | 0 / 0 |

## Stage Timings

| Stage | Seconds |
| --- | ---: |
| pipeline_setup_and_other | 0.006 |
| inputs | 0.010 |
| authoring_audit | 1.687 |
| authoring_guard_reporting_and_recheck | 0.001 |
| input_factory_generation_and_ir_conversion | 0.034 |
| input_circuit_validation | 0.004 |
| input_publication | 0.023 |
| board_definition | 0.109 |
| subsystem_structure | 0.084 |
| carrier_structure | 0.028 |
| sheet_prepare_other | 0.003 |
| sheet_place_route_with_internal_checks | 11.547 |
| sheet_parallel_checks_and_render_wall | 0.001 |
| symbol_law | 0.000 |
| link | 0.003 |
| constraints | 0.001 |
| diagram | 0.002 |
| board_schematic | 5.732 |
| bom_footprints | 0.001 |
| power_tree | 0.002 |
| rail_ampacity | 0.000 |
| testpoints | 0.001 |
| design_rules | 0.003 |
| part_rules | 0.001 |
| bom_values | 0.001 |
| footprint_pads | 0.009 |
| pin_completeness | 0.001 |
| spice | 0.296 |
| xdc | 1.493 |
| power_sequence | 0.001 |
| model3d | 0.042 |
| i2c_bus_map | 0.002 |
| module_pin_map | 0.009 |
| connector_pinout | 0.001 |
| assembly_codes | 0.003 |
| bom_ratings | 0.001 |
| pcb | 0.579 |
| pcb_input_loading_and_netlist_validation | 2.179 |
| pcb_build_model_with_internal_checks | 36.256 |
| pcb_layout_squeeze | 22.781 |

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
| sheet_render | no | SKIP |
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
| pcb | yes | PASS |
| after_placement | yes | PASS |
