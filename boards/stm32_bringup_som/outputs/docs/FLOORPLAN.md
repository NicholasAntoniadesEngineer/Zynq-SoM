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

Derived board: **50 x 42 mm**; SoM origin at **(0, 0)** (centered). All coordinates below are board-frame mm, origin top-left, +y down (KiCad convention).

Outline derivation: FIXED outline 50x42 mm declared in carrier/floorplan.json; estimated cross-subsystem airwire 1476 mm (advisory airwire reference 1100 mm; not an acceptance constraint).

## Edge connectors (pinned to edges by their mating direction)

| edge | sheet | block (x, y, w x h) | connector(s) | notes |
|---|---|---|---|---|
| W | stm32_usb_port | (1.5, 11.775, 21.56 x 11.41) | TYPE-C-31-M-12 (USB-C receptacle) |  |

## Interior blocks (zone = dominant SoM connector side, or the power cluster)

| sheet | anchor | block (x, y, w x h) | parts | est mm2 | notes |
|---|---|---|---|---|---|
| stm32_buttons | N | (27, 34, 13.55 x 6.85) | 5 | 92.8 |  |
| stm32_debug_io | N | (15.5, 25, 7.55 x 14.15) | 26 | 106.8 |  |
| stm32_h7_clock | E | (43, 1.5, 4.51 x 5.15) | 3 | 23.2 |  |
| stm32_h7_mcu | @stm32_usb_port | (25, 8.5, 24.67 x 24.67) | 8 | 608.6 |  |
| stm32_power_load | E | (2, 25, 7.73 x 10.25) | 14 | 79.2 |  |
| stm32_power_or | E | (7, 2.5, 34.64 x 4.35) | 14 | 150.7 |  |
| stm32_rail_sense | E | (9.5, 25, 6.23 x 10.95) | 33 | 68.2 |  |

## Routing constraint classes (JLC06161H-3313 — from tool/src/core/constraints.cpp)

| class | nets | geometry (track/gap mm) | match budget |
|---|---|---|---|
| DP100_DIFF | 8 | 0.1148 / 0.2032 | intra-pair <= 1.27 mm; inter-pair <= 1.27 mm |
| DP90_USB | 4 | 0.1455 / 0.2032 | intra-pair <= 3.81 mm; inter-pair <= 3.81 mm |
| I2C | 2 | - | - |
| SD_1V8 | 6 | - | bus to CLK <= 2.5 mm (policy) |

Full per-net table: `boards/carrier/manufacturing/layout_constraints.csv` (+ the `.kicad_dru` rules).

## Power and thermal (worst-case declared draws — powertree analysis)

| regulator | sheet | rail | I out (A) | est dissipation |
|---|---|---|---|---|
| AP2112K-3.3TRG1 (U1) | stm32_power_load | +VIN -> +3V3_SC | 0.151 | ~0.20 W |

Numbers are the power-tree gate's worst-case declared draws (`boards/carrier/reports/power_tree.txt`); regulators above ~0.3 W want copper pours + stitching vias.
