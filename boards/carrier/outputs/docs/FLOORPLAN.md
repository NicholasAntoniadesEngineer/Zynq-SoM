# Floorplan

![floorplan](FLOORPLAN.svg)

## Sources (everything derived, nothing invented)

- SoM outline + connector positions: `boards/zynq_som_archive/Zynq_SoM.kicad_pcb` (Edge.Cuts bbox + connector footprints, parsed live)
- block sizes: per-part courtyards (`library/parts/<MPN>/<MPN>.kicad_mod` F.CrtYd; KiCad-standard footprints from the dims in their names), big parts raw + small parts x3.5 routing factor
- edge pinning + zones: connector parts in each sheet netlist + linker module-connector bindings (incl. `expect=` deferrals)
- electrical notes: `tool/src/core/constraints.cpp` (JLC10161H-2116), `tool/src/power/power_checks.cpp` analysis, typed ports (1.8V SDIO)

## Extracted SoM geometry

SoM outline: **50 x 42 mm**.

| conn | SoM PCB `(at)` | carrier-top view (SoM-rel) | pad extent |
|---|---|---|---|
| J1 | (136.5, 94.5) rot 180 | (29, 3.5) | 19.8 x 3.78 mm |
| J2 | (136.5, 129.5) rot 180 | (29, 38.5) | 19.8 x 3.78 mm |
| J3 | (154.5, 112) rot 90 | (47, 21) | 3.78 x 19.8 mm |

Derived board: **171 x 158 mm**; SoM origin at **(50.5, 64)** (centered). All coordinates below are board-frame mm, origin top-left, +y down (KiCad convention).

Outline derivation: SoM 50x42 + 7mm halo + 11mm connector band/edge -> core 86x78; component area 6647mm2 / 0.6 fill -> area floor 127x115; + 3mm perimeter keepout -> 135x125 mm (rounded up to 5mm grid); then bounded search over aspects 1, 1.08, 1.1, 1.2, 1.3, 1.4 -> 171x158 mm (the smallest feasible board FOUND by this bounded aspect/grid search and greedy packing order, not a global minimum; holding the REAL 2-sided packed blocks with the estimated cross-subsystem airwire 16743 mm; advisory airwire reference 16273 mm, not an acceptance constraint), SoM 50x42 centered.

## Edge connectors (pinned to edges by their mating direction)

| edge | sheet | block (x, y, w x h) | connector(s) | notes |
|---|---|---|---|---|
| N | usb_uart_connector | (47.1967, 1.5, 10.9551 x 13.8891) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| N | pmod_expansion | (63.1518, 1.5, 32.98 x 23.019) | DS1024-2x6R2 (PMOD 2x6 socket) |  |
| W | camera | (1.5, 24.1021, 11.5 x 38.96) | 1.0-15P (FFC 15-pin 1mm bottom-contact (camera, BOOMELE 1.0-15P)) |  |
| W | usb_jtag_connector | (1.5, 68.0621, 13.8891 x 18.3051) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| W | pmod | (1.5, 91.3672, 14.839 x 48.265) | DS1024-2x6R2 (PMOD 2x6 socket), DS1024-2x6R2 (PMOD 2x6 socket) |  |
| E | lcd | (146.295, 99.034, 23.205 x 45.155) | AFC07-S40FCA-00 (FFC 40-pin 0.5mm (LCD)) |  |
| E | usbc_otg | (151.682, 63.9841, 17.8182 x 30.0499) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| E | pd_input | (153.052, 28.0489, 16.4482 x 30.9352) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| S | hdmi_rx | (29.9849, 139.918, 24.2225 x 16.5816) | HDMI-019S (HDMI receptacle) |  |
| S | hdmi_tx | (74.2074, 131.217, 17.1547 x 25.2827) | HDMI-019S (HDMI receptacle) |  |
| S | microsd | (96.3621, 130.513, 17.82 x 25.9867) | TF-01A (microSD push-pull) |  |

## Interior blocks (zone = dominant SoM connector side, or the power cluster)

| sheet | anchor | block (x, y, w x h) | parts | est mm2 | notes |
|---|---|---|---|---|---|
| board_aux | E | (21, 74, 8.29 x 30.55) | 18 | 253.3 |  |
| board_qwiic | E | (21, 61, 7.5101 x 11.6491) | 3 | 87.5 |  |
| board_services | E | (25, 39, 36.79 x 16.05) | 13 | 590.5 |  |
| bringup_en | E | (103, 62, 8.2 x 14.4) | 15 | 118.1 |  |
| bringup_en_modules | E | (132, 45, 7.68 x 72) | 54 | 553 |  |
| bringup_modules | E | (141, 43, 7.68 x 54.95) | 71 | 422 |  |
| bringup_rails | E | (117, 52, 13.34 x 64.96) | 21 | 866.6 |  |
| debug_boot | N | (88, 31, 18.76 x 29.98) | 10 | 562.4 |  |
| ethernet | N | (40, 116, 29.2276 x 21.745) | 11 | 635.6 |  |
| fan | E | (68, 25, 18.88 x 7.5) | 12 | 141.6 |  |
| fmc | E | (30, 56, 18.115 x 57.74) | 8 | 1046 |  |
| hdmi_rx_term | @hdmi_rx | (70, 110.09, 11.805 x 9.305) | 10 | 109.8 |  |
| lcd_shifters | @lcd | (106, 81, 9.4 x 40.05) | 13 | 376.5 |  |
| mechanical | E | (109, 38, 13 x 13) | 4 | 169 |  |
| power | E | (96.4318, 3.1838, 56.0404 x 23.94) | 50 | 1341.6 |  |
| power_mon | E | (116.05, 117.3, 16.4185 x 35.6466) | 12 | 585.3 |  |
| power_som | E | (63.2798, 33, 24.4202 x 23.94) | 20 | 584.6 |  |
| rj45_connector | E | (18, 116, 20.41 x 20.25) | 3 | 413.3 |  |
| uart_bridge | @usb_uart_connector | (45, 17, 15.63 x 9.3051) | 16 | 145.4 |  |
| usb_jtag | E | (15, 6, 28.582 x 31.4146) | 19 | 897.9 |  |
| usb_pd | @pd_input | (84.1321, 122, 10.28 x 8.18) | 6 | 84.1 |  |
| user_io | S | (83, 108, 19.36 x 13.7) | 17 | 265.2 |  |

## Routing constraint classes (JLC10161H-2116 — from tool/src/core/constraints.cpp)

| class | nets | geometry (track/gap mm) | match budget |
|---|---|---|---|
| DP100_DIFF | 50 | 0.1458 / 0.2032 | intra-pair <= 0.127..1.27 mm; inter-pair <= 0.127..1.27 mm |
| DP100_TMDS | 16 | 0.1458 / 0.2032 | intra-pair <= 2.9972 mm; inter-pair <= 2.9972 mm |
| DP90_USB | 8 | 0.1838 / 0.2032 | intra-pair <= 3.81 mm; inter-pair <= 3.81 mm |
| I2C | 10 | - | - |
| SD_1V8 | 6 | - | bus to CLK <= 2.5 mm (policy) |

Full per-net table: `boards/carrier/manufacturing/layout_constraints.csv` (+ the `.kicad_dru` rules).

## Power and thermal (worst-case declared draws — powertree analysis)

| regulator | sheet | rail | I out (A) | est dissipation |
|---|---|---|---|---|
| SY6280AAC (U1) | board_aux | +3V3 -> +3V3_AUX | 0.211 | negligible |
| SY6280AAC (U1) | bringup_modules | +3V3 -> +3V3_HDMI_TX | 0.006 | negligible |
| SY6280AAC (U10) | bringup_modules | +5V -> +5V_LCD | 0.453 | negligible |
| SY6280AAC (U2) | bringup_modules | +3V3 -> +3V3_HDMI_RX | 0.005 | negligible |
| SY6280AAC (U3) | bringup_modules | +3V3 -> +3V3_LCD | 0.109 | negligible |
| SY6280AAC (U4) | bringup_modules | +3V3 -> +3V3_CAM | 0.304 | negligible |
| SY6280AAC (U5) | bringup_modules | +3V3 -> +3V3_SD | 0.254 | negligible |
| SY6280AAC (U6) | bringup_modules | +5V -> +5V_USB | 0.503 | negligible |
| SY6280AAC (U7) | bringup_modules | +3V3 -> +3V3_PMOD | 0.204 | negligible |
| SY6280AAC (U8) | bringup_modules | +3V3 -> +3V3_USER_LED | 0.016 | negligible |
| SY6280AAC (U9) | bringup_modules | +5V -> +5V_HDMI_TX | 0.058 | negligible |
| SY6280AAC (U1) | fan | +5V -> +5V_FAN | 0.200 | negligible |
| TLV75718PDYDR (U1) | fmc | +3V3 -> +1V8_VADJ | 0.350 | ~0.52 W |
| TPS259474LRPWR (U1) | pd_input | +VBUS_IN -> +VIN | 1.231 | negligible |
| SY6280AAC (U1) | pmod_expansion | +3V3 -> +3V3_PMODX | 0.104 | negligible |
| LM61460AANRJRR (U1) | power | +VIN_SYS -> +5V_REG | 1.218 | ~0.68 W |
| LM61460AANRJRR (U2) | power | +VIN_SYS -> +3V3_REG | 2.255 | ~0.83 W |
| AP2112K-1.8 (U3) | power | +3V3 -> +1V8_REG | 0.071 | ~0.11 W |
| LM61460AANRJRR (U4) | power_som | +VIN_SYS -> +5V_SOM | 1.854 | ~0.96 W |
| AP2112K-3.3TRG1 (U4) | usb_jtag | +5V_DBG -> +3V3_DBG | 0.045 | ~0.08 W |

Numbers are the power-tree gate's worst-case declared draws (`boards/carrier/reports/power_tree.txt`); regulators above ~0.3 W want copper pours + stitching vias.
