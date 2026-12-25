# Floorplan

![floorplan](FLOORPLAN.svg)

## Sources (everything derived, nothing invented)

- SoM outline + connector positions: `boards/zynq_som/Zynq_SoM.kicad_pcb` (Edge.Cuts bbox + connector footprints, parsed live)
- block sizes: per-part courtyards (`library/parts/<MPN>/<MPN>.kicad_mod` F.CrtYd; KiCad-standard footprints from the dims in their names), big parts raw + small parts x3.5 routing factor
- edge pinning + zones: connector parts in each sheet netlist + linker module-connector bindings (incl. `expect=` deferrals)
- electrical notes: `tool/src/core/constraints.cpp` (JLC06161H-3313), `tool/src/power/power_checks.cpp` analysis, typed ports (1.8V SDIO)

## Extracted SoM geometry

SoM outline: **50 x 42 mm**.

| conn | SoM PCB `(at)` | carrier-top view (SoM-rel) | pad extent |
|---|---|---|---|
| J1 | (136.5, 94.5) rot 180 | (29, 3.5) | 19.8 x 3.78 mm |
| J2 | (136.5, 129.5) rot 180 | (29, 38.5) | 19.8 x 3.78 mm |
| J3 | (154.5, 112) rot 90 | (47, 21) | 3.78 x 19.8 mm |

Derived board: **112 x 96 mm**; SoM origin at **(31, 27)** (centered). All coordinates below are board-frame mm, origin top-left, +y down (KiCad convention).

Outline derivation: SoM 50x42 + 7mm halo + 11mm connector band/edge -> core 86x78; component area 2061mm2 / 0.6 fill -> area floor 88x80; + 3mm perimeter keepout -> 95x90 mm (rounded up to 5mm grid); then bounded search over aspects 1, 1.0556, 1.1, 1.2, 1.3, 1.4 -> 112x96 mm (the smallest feasible board FOUND by this bounded aspect/grid search and greedy packing order, not a global minimum; holding the REAL 2-sided packed blocks with the estimated cross-subsystem airwire 3140 mm; advisory airwire reference 2800 mm, not an acceptance constraint), SoM 50x42 centered.

## Edge connectors (pinned to edges by their mating direction)

| edge | sheet | block (x, y, w x h) | connector(s) | notes |
|---|---|---|---|---|
| N | usb_uart_connector | (50.5224, 1.5, 10.9551 x 13.8891) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| W | pd_input | (1.5, 12.3969, 16.6982 x 36.2062) | TYPE-C-31-M-12 (USB-C receptacle) |  |

## Interior blocks (zone = dominant SoM connector side, or the power cluster)

| sheet | anchor | block (x, y, w x h) | parts | est mm2 | notes |
|---|---|---|---|---|---|
| debug_boot | N | (84, 14, 27.5 x 67.6) | 18 | 1859 |  |
| fan | E | (19, 38, 8.78 x 16.76) | 12 | 147.2 |  |
| mechanical | E | (64, 2, 13 x 13) | 4 | 169 |  |
| power | E | (10.3, 70.8, 52.8604 x 23.94) | 56 | 1265.5 |  |
| power_mon | E | (50, 17, 23.68 x 6.64) | 15 | 157.2 |  |
| power_som | E | (1, 56, 28.1 x 9.6) | 20 | 269.8 |  |
| uart_bridge | @usb_uart_connector | (39, 9, 9.3051 x 15.63) | 16 | 145.4 |  |

## Routing constraint classes (JLC06161H-3313 — from tool/src/core/constraints.cpp)

| class | nets | geometry (track/gap mm) | match budget |
|---|---|---|---|
| DP100_DIFF | 8 | 0.1148 / 0.2032 | intra-pair <= 1.27 mm; inter-pair <= 1.27 mm |
| DP90_USB | 6 | 0.1455 / 0.2032 | intra-pair <= 3.81 mm; inter-pair <= 3.81 mm |
| I2C | 2 | - | - |
| SD_1V8 | 6 | - | bus to CLK <= 2.5 mm (policy) |

Full per-net table: `boards/carrier/manufacturing/layout_constraints.csv` (+ the `.kicad_dru` rules).

## Power and thermal (worst-case declared draws — powertree analysis)

| regulator | sheet | rail | I out (A) | est dissipation |
|---|---|---|---|---|
| SY6280AAC (U1) | fan | +5V -> +5V_FAN | 0.200 | negligible |
| TPS26631PWPR (U1) | pd_input | +VBUS_IN -> +VIN | 0.549 | negligible |
| LM61460AANRJRR (U1) | power | +VIN_SYS -> +5V_REG | 0.253 | ~0.14 W |
| LM61460AANRJRR (U2) | power | +5V -> +3V3_REG | 0.067 | negligible |
| AP2112K-1.8 (U3) | power | +3V3 -> +1V8_REG | 0.001 | negligible |
| LM61460AANRJRR (U4) | power_som | +VIN_SYS -> +5V_SOM | 1.854 | ~0.96 W |

Numbers are the power-tree gate's worst-case declared draws (`boards/carrier/reports/power_tree.txt`); regulators above ~0.3 W want copper pours + stitching vias.
