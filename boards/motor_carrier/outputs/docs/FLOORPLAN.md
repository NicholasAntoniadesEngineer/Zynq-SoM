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

Outline derivation: SoM 50x42 + 7mm halo + 11mm connector band/edge -> core 86x78; component area 5727mm2 / 0.6 fill -> area floor 120x109; + 3mm perimeter keepout -> 130x120 mm (rounded up to 5mm grid); then bounded search over aspects 1, 1.0833, 1.1, 1.2, 1.3, 1.4 -> 159x159 mm (the smallest feasible board FOUND by this bounded aspect/grid search and greedy packing order, not a global minimum; holding the REAL 2-sided packed blocks with the estimated cross-subsystem airwire 5711 mm; advisory airwire reference 8109 mm, not an acceptance constraint), SoM 50x42 centered.

## Edge connectors (pinned to edges by their mating direction)

| edge | sheet | block (x, y, w x h) | connector(s) | notes |
|---|---|---|---|---|
| N | usb_uart_connector | (45.8358, 1.5, 10.9551 x 13.8891) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| N | microsd | (61.7909, 1.5, 21.87 x 25.8011) | TF-01A (microSD push-pull) |  |
| N | pd_input | (88.6609, 1.5, 24.9604 x 22.0264) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| S | esc_power_and_control | (46.28, 105.04, 80.44 x 52.46) | XT60PW-M (XT60 ESC power inlet (horizontal)), XT60PW-F (XT60 ESC power outlet (horizontal, female)) |  |

## Interior blocks (zone = dominant SoM connector side, or the power cluster)

| sheet | anchor | block (x, y, w x h) | parts | est mm2 | notes |
|---|---|---|---|---|---|
| board_control | @esc_power_and_control | (128, 63, 9.4 x 49.56) | 23 | 465.9 |  |
| bringup_en | E | (107, 95, 17.08 x 7.5) | 15 | 128.1 |  |
| can_bus | S | (20, 60, 8.52 x 44.56) | 11 | 379.7 |  |
| debug_boot | N | (108, 64, 18.76 x 29.98) | 11 | 562.4 |  |
| ethernet | N | (30, 64, 21.745 x 29.2276) | 11 | 635.6 |  |
| fan | E | (72, 29, 18.88 x 7.5) | 10 | 141.6 |  |
| mechanical | E | (58, 43, 13 x 13) | 4 | 169 |  |
| power | E | (101.62, 32, 52.5604 x 23.94) | 50 | 1258.3 |  |
| power_mon | E | (80, 37, 21.32 x 6.64) | 10 | 141.6 |  |
| power_som | E | (73.22, 45, 28.1 x 9.6) | 20 | 269.8 |  |
| rj45_connector | E | (31, 43, 20.41 x 20.25) | 3 | 413.3 |  |
| uart_bridge | @usb_uart_connector | (44, 17, 15.03 x 9.3051) | 10 | 139.9 |  |
| vbat_supply | E | (139, 57, 18.72 x 73.06) | 59 | 1367.7 |  |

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
