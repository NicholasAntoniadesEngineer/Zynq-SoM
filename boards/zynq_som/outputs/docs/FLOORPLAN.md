# Floorplan

![floorplan](FLOORPLAN.svg)

## Sources (everything derived, nothing invented)

- SoM outline + connector positions: `boards/zynq_som_archive/Zynq_SoM.kicad_pcb` (Edge.Cuts bbox + connector footprints, parsed live)
- block sizes: per-part courtyards (`library/parts/<MPN>/<MPN>.kicad_mod` F.CrtYd; KiCad-standard footprints from the dims in their names), big parts raw + small parts x3.5 routing factor
- edge pinning + zones: connector parts in each sheet netlist + linker module-connector bindings (incl. `expect=` deferrals)
- electrical notes: `tool/src/core/constraints.cpp` (JLC12161H-3313), `tool/src/power/power_checks.cpp` analysis, typed ports (1.8V SDIO)

## Extracted SoM geometry

SoM outline: **50 x 42 mm**.

| conn | SoM PCB `(at)` | carrier-top view (SoM-rel) | pad extent |
|---|---|---|---|
| J1 | (136.5, 94.5) rot 180 | (29, 3.5) | 19.8 x 3.78 mm |
| J2 | (136.5, 129.5) rot 180 | (29, 38.5) | 19.8 x 3.78 mm |
| J3 | (154.5, 112) rot 90 | (47, 21) | 3.78 x 19.8 mm |

Derived board: **50 x 42 mm**; SoM origin at **(0, 0)** (centered). All coordinates below are board-frame mm, origin top-left, +y down (KiCad convention).

Outline derivation: FIXED outline 50x42 mm declared in carrier/floorplan.json; estimated cross-subsystem airwire 12124 mm (advisory airwire reference 3299 mm; not an acceptance constraint).

## Edge connectors (pinned to edges by their mating direction)

| edge | sheet | block (x, y, w x h) | connector(s) | notes |
|---|---|---|---|---|

## Interior blocks (zone = dominant SoM connector side, or the power cluster)

| sheet | anchor | block (x, y, w x h) | parts | est mm2 | notes |
|---|---|---|---|---|---|
| us_ddr4_ctrl | E | (28.5, 20.5, 9.74 x 5.4) | 13 | 52.6 |  |
| us_ddr4_hi | E | (0.5, 0.5, 10.76 x 17.96) | 25 | 193.2 |  |
| us_ddr4_lo | E | (7.5, 1, 10.76 x 14.65) | 8 | 157.6 |  |
| us_ddr4_term | E | (13, 7, 6.63 x 10.75) | 19 | 71.3 |  |
| us_emmc | E | (14, 19.5, 12.65 x 16.49) | 11 | 208.6 |  |
| us_eth_phy | N | (19.5, 7.5, 14.02 x 8.39) | 21 | 117.6 |  |
| us_gtr_bank505 | E | (3, 19.5, 3.95 x 20.61) | 20 | 81.4 |  |
| us_gtr_clkgen | E | (33.5, 7.5, 7.3 x 10.3) | 6 | 75.2 |  |
| us_imu | E | (34.5, 1.5, 4.66 x 4.21) | 3 | 19.6 |  |
| us_jtag_uart_shifters | N | (21.5, 8, 4.24 x 9.98) | 7 | 42.3 |  |
| us_pl_banks_hd | E | (41, 34, 8.24 x 6.63) | 15 | 54.6 |  |
| us_pl_banks_hp | E | (42.5, 15.5, 6.31 x 10.85) | 13 | 68.5 |  |
| us_pl_core_pwr | E | (43, 27.5, 5.81 x 8.16) | 13 | 47.4 |  |
| us_power_buck_1v2 | E | (8, 19.5, 4.26 x 18.48) | 12 | 78.7 |  |
| us_power_buck_1v8 | E | (1, 29.5, 3.6 x 8.96) | 10 | 32.3 |  |
| us_power_core_0v85 | E | (2, 7.5, 3.65 x 21.82) | 14 | 79.6 |  |
| us_power_por | E | (33.5, 32.5, 9.35 x 6.09) | 11 | 56.9 |  |
| us_qspi_boot | E | (28.5, 27.5, 10.05 x 8.24) | 5 | 82.8 |  |
| us_shifters_ctrl | E | (42.5, 5, 6.94 x 8.8) | 17 | 61.1 |  |
| us_shifters_i2c_spi | E | (23.5, 0.5, 9.61 x 5.43) | 11 | 52.2 |  |
| us_stm32_sc | N | (26.5, 6, 18.1944 x 12.7447) | 17 | 231.9 |  |
| us_usb_phy | N | (33.5, 19.5, 8.8 x 11.62) | 16 | 102.3 |  |
| us_zynq_ps_mio | N | (7.5, 17.5, 24.15 x 24.15) | 2 | 583.2 |  |
| us_zynq_ps_pwr | E | (41, 0.5, 6.76 x 9.56) | 18 | 64.6 |  |

## Routing constraint classes (JLC12161H-3313 — from tool/src/core/constraints.cpp)

| class | nets | geometry (track/gap mm) | match budget |
|---|---|---|---|
| DP100_DIFF | 8 | 0.1148 / 0.2032 | intra-pair <= 1.27 mm; inter-pair <= 1.27 mm |
| DP90_USB | 4 | 0.1455 / 0.2032 | intra-pair <= 3.81 mm; inter-pair <= 3.81 mm |
| I2C | 8 | - | - |
| SD_1V8 | 6 | - | bus to CLK <= 2.5 mm (policy) |

Full per-net table: `boards/carrier/manufacturing/layout_constraints.csv` (+ the `.kicad_dru` rules).

## Power and thermal (worst-case declared draws — powertree analysis)

| regulator | sheet | rail | I out (A) | est dissipation |
|---|---|---|---|---|
| TPS51200DRCR (U2) | us_ddr4_ctrl | +1V2_DDR -> +0V6_VTT | 0.150 | ~0.09 W |
| TLV75725PDYDR (U1) | us_ddr4_term | +5V_IN -> +2V5_VPP | 0.050 | ~0.11 W |
| TLV75718PDYDR (U3) | us_gtr_bank505 | +3V3_SOM -> +1V8_GTR | 0.080 | ~0.12 W |
| TPS74501PDRVR (U4) | us_gtr_bank505 | +1V8 -> +0V85_GTR | 0.080 | ~0.08 W |
| TPS62826DMQR (U2) | us_pl_banks_hd | +5V_IN -> +3V3_SOM | 0.295 | ~0.11 W |
| TPS22918DBVR (U2) | us_pl_banks_hp | +1V8 -> +1V8_HP64 | 0.050 | negligible |
| TPS22918DBVR (U3) | us_pl_banks_hp | +1V8 -> +1V8_HP65 | 0.050 | negligible |
| TPS7A2033PDBVR (U3) | us_pl_core_pwr | +5V_IN -> +3V3_SC | 0.057 | ~0.08 W |
| TPS62826DMQR (U1) | us_power_buck_1v2 | +5V_IN -> +1V2_DDR | 0.650 | ~0.09 W |
| TPS7A2012PDBVR (U2) | us_power_buck_1v2 | +1V8 -> +1V2_PLL | 0.040 | negligible |
| TPS62826DMQR (U1) | us_power_buck_1v8 | +5V_IN -> +1V8 | 0.649 | ~0.13 W |
| MP2147GD-Z (U1) | us_power_core_0v85 | +5V_IN -> +0V85_CORE | 1.000 | ~0.09 W |

Numbers are the power-tree gate's worst-case declared draws (`boards/carrier/reports/power_tree.txt`); regulators above ~0.3 W want copper pours + stitching vias.
