# Floorplan

![floorplan](FLOORPLAN.svg)

## Sources (everything derived, nothing invented)

- SoM outline + connector positions: `boards/zynq_som/Zynq_SoM.kicad_pcb` (Edge.Cuts bbox + connector footprints, parsed live)
- block sizes: per-part courtyards (`library/parts/<MPN>/<MPN>.kicad_mod` F.CrtYd; KiCad-standard footprints from the dims in their names), big parts raw + small parts x3.5 routing factor
- edge pinning + zones: connector parts in each sheet netlist + linker module-connector bindings (incl. `expect=` deferrals)
- electrical notes: `tool/src/core/constraints.cpp` (JLC08161H-3313), `tool/src/power/power_checks.cpp` analysis, typed ports (1.8V SDIO)

## Extracted SoM geometry

SoM outline: **50 x 42 mm**.

| conn | SoM PCB `(at)` | carrier-top view (SoM-rel) | pad extent |
|---|---|---|---|
| J1 | (136.5, 94.5) rot 180 | (29, 3.5) | 19.8 x 3.78 mm |
| J2 | (136.5, 129.5) rot 180 | (29, 38.5) | 19.8 x 3.78 mm |
| J3 | (154.5, 112) rot 90 | (47, 21) | 3.78 x 19.8 mm |

Derived board: **159 x 159 mm**; SoM origin at **(54.5, 58.5)** (centered). All coordinates below are board-frame mm, origin top-left, +y down (KiCad convention).

Outline derivation: SoM 50x42 + 7mm halo + 11mm connector band/edge -> core 86x78; component area 5732mm2 / 0.6 fill -> area floor 120x109; + 3mm perimeter keepout -> 130x120 mm (rounded up to 5mm grid); then bounded search over aspects 1, 1.0833, 1.1, 1.2, 1.3, 1.4 -> 159x159 mm (the smallest feasible board FOUND by this bounded aspect/grid search and greedy packing order, not a global minimum; holding the REAL 2-sided packed blocks with the estimated cross-subsystem airwire 5468 mm; advisory airwire reference 8109 mm, not an acceptance constraint), SoM 50x42 centered.

## Edge connectors (pinned to edges by their mating direction)

| edge | sheet | block (x, y, w x h) | connector(s) | notes |
|---|---|---|---|---|
| N | pd_input | (71.0198, 1.5, 24.9604 x 22.0264) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| W | microsd | (1.5, 52.1073, 20.9867 x 25.17) | TF-01A (microSD push-pull) |  |
| S | usb_uart_connector | (30.4156, 143.866, 10.9551 x 13.6342) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| S | esc_power_and_control | (46.3707, 105.04, 80.44 x 52.46) | XT60PW-M (XT60 ESC power inlet (horizontal)), XT60PW-F (XT60 ESC power outlet (horizontal, female)) |  |

## Interior blocks (zone = dominant SoM connector side, or the power cluster)

| sheet | anchor | block (x, y, w x h) | parts | est mm2 | notes |
|---|---|---|---|---|---|
| board_control | @esc_power_and_control | (67, 32, 29.54 x 12.3) | 23 | 363.3 |  |
| bringup_en | E | (67, 24, 17.08 x 7.5) | 15 | 128.1 |  |
| can_bus | S | (130, 60, 8.52 x 44.56) | 13 | 379.7 |  |
| debug_boot | N | (32, 64, 18.76 x 29.98) | 11 | 562.4 |  |
| ethernet | N | (107, 64, 21.745 x 29.2276) | 11 | 635.6 |  |
| fan | E | (97, 39, 8.78 x 16.76) | 12 | 147.2 |  |
| mechanical | E | (140, 71, 13 x 13) | 4 | 169 |  |
| power | E | (28.76, 10.9896, 23.94 x 52.5604) | 50 | 1258.3 |  |
| power_mon | E | (55, 41, 10.09 x 14.23) | 12 | 143.6 |  |
| power_som | E | (66.04, 44.6, 28.1 x 9.6) | 20 | 269.8 |  |
| rj45_connector | E | (108, 43, 20.41 x 20.25) | 3 | 413.3 |  |
| uart_bridge | @usb_uart_connector | (28, 133, 15.63 x 9.3051) | 16 | 145.4 |  |
| vbat_supply | E | (98, 18, 49.13 x 20.25) | 59 | 994.9 |  |

## Routing constraint classes (JLC08161H-3313 — from tool/src/core/constraints.cpp)

| class | nets | geometry (track/gap mm) | match budget |
|---|---|---|---|
| DP100_DIFF | 16 | 0.1148 / 0.2032 | intra-pair <= 1.27 mm; inter-pair <= 1.27 mm |
| DP90_USB | 6 | 0.1455 / 0.2032 | intra-pair <= 3.81 mm; inter-pair <= 3.81 mm |
| I2C | 2 | - | - |
| SD_1V8 | 6 | - | bus to CLK <= 2.5 mm (policy) |

Full per-net table: `boards/carrier/manufacturing/layout_constraints.csv` (+ the `.kicad_dru` rules).

## Power and thermal (worst-case declared draws — powertree analysis)

| regulator | sheet | rail | I out (A) | est dissipation |
|---|---|---|---|---|
| SY6280AAC (U4) | esc_power_and_control | +5V -> +5V_MOTOR_IO | 0.000 | negligible |
| SY6280AAC (U1) | fan | +5V -> +5V_FAN | 0.200 | negligible |
| TPS26631PWPR (U1) | pd_input | +VBUS_IN -> +VIN_PD | 1.697 | negligible |
| LM61460AANRJRR (U1) | power | +VIN_SYS -> +5V_REG | 0.628 | ~0.35 W |
| LM61460AANRJRR (U2) | power | +5V -> +3V3_REG | 0.360 | ~0.13 W |
| AP2112K-1.8 (U3) | power | +3V3 -> +1V8_REG | 0.006 | negligible |
| LM61460AANRJRR (U4) | power_som | +VIN_SYS -> +5V_SOM | 1.854 | ~0.96 W |
| TPS26631PWPR (U1) | vbat_supply | +VBAT_D -> +VBAT_SW | 1.825 | negligible |
| LM61460AANRJRR (U2) | vbat_supply | +VBAT_SW -> +VPRE | 1.704 | ~1.51 W |

Numbers are the power-tree gate's worst-case declared draws (`boards/carrier/reports/power_tree.txt`); regulators above ~0.3 W want copper pours + stitching vias.
