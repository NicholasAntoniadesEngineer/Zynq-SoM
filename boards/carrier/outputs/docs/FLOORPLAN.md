# Floorplan

![floorplan](FLOORPLAN.svg)

## Sources (everything derived, nothing invented)

- SoM outline + connector positions: `boards/zynq_som/Zynq_SoM.kicad_pcb` (Edge.Cuts bbox + connector footprints, parsed live)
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

Derived board: **175 x 143 mm**; SoM origin at **(52.5, 56.5)** (centered). All coordinates below are board-frame mm, origin top-left, +y down (KiCad convention).

Outline derivation: SoM 50x42 + 7mm halo + 11mm connector band/edge -> core 86x78; component area 6413mm2 / 0.6 fill -> area floor 125x114; + 3mm perimeter keepout -> 135x120 mm (rounded up to 5mm grid); then bounded search over aspects 1, 1.1, 1.125, 1.2, 1.3, 1.4 -> 175x143 mm (the smallest feasible board FOUND by this bounded aspect/grid search and greedy packing order, not a global minimum; holding the REAL 2-sided packed blocks with the estimated cross-subsystem airwire 15495 mm; advisory airwire reference 15187 mm, not an acceptance constraint), SoM 50x42 centered.

## Edge connectors (pinned to edges by their mating direction)

| edge | sheet | block (x, y, w x h) | connector(s) | notes |
|---|---|---|---|---|
| N | usb_jtag_connector | (35.2116, 1.5, 10.9551 x 19.1891) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| N | usb_uart_connector | (51.1667, 1.5, 10.9551 x 13.8891) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| N | usbc_otg | (67.1219, 1.5, 29.3301 x 23.2682) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| W | microsd | (1.5, 27.8277, 20.9867 x 25.17) | TF-01A (microSD push-pull) |  |
| W | hdmi_tx | (1.5, 57.9977, 21.1827 x 24.4499) | HDMI-019S (HDMI receptacle) |  |
| W | pmod_expansion | (1.5, 87.4476, 13.19 x 44.8524) | DS1024-2x6R2 (PMOD 2x6 socket) |  |
| E | lcd | (150.295, 61.9761, 23.205 x 45.155) | AFC07-S40FCA-00 (FFC 40-pin 0.5mm (LCD)) |  |
| E | pd_input | (156.952, 20.7695, 16.5482 x 36.2066) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| S | pmod | (39.1736, 126.916, 46.545 x 14.584) | DS1024-2x6R2 (PMOD 2x6 socket), DS1024-2x6R2 (PMOD 2x6 socket) |  |
| S | camera | (90.7187, 127.16, 28.8102 x 14.3401) | SFW15R-1STE1LF (FFC 15-pin 1mm (camera)) |  |
| S | hdmi_rx | (124.529, 124.918, 24.2225 x 16.5816) | HDMI-019S (HDMI receptacle) |  |

## Interior blocks (zone = dominant SoM connector side, or the power cluster)

| sheet | anchor | block (x, y, w x h) | parts | est mm2 | notes |
|---|---|---|---|---|---|
| board_aux | E | (15, 83, 11.29 x 17.06) | 18 | 192.6 |  |
| board_qwiic | E | (18, 101, 7.5101 x 11.6491) | 3 | 87.5 |  |
| board_services | E | (27, 22, 36.79 x 16.05) | 13 | 590.5 |  |
| bringup_en | E | (56, 39, 8.2 x 14.4) | 15 | 118.1 |  |
| bringup_en_modules | E | (27, 42, 7.68 x 72) | 54 | 553 |  |
| bringup_modules | E | (29, 115, 39.45 x 10.63) | 71 | 419.4 |  |
| bringup_rails | E | (36, 45, 13.34 x 64.96) | 21 | 866.6 |  |
| debug_boot | N | (125, 62, 18.76 x 29.98) | 10 | 562.4 |  |
| ethernet | N | (125, 94, 21.745 x 29.2276) | 11 | 635.6 |  |
| fan | E | (90, 37, 8.78 x 16.76) | 12 | 147.2 |  |
| fmc | E | (105, 49, 18.115 x 57.74) | 8 | 1046 |  |
| hdmi_rx_term | @hdmi_rx | (73, 102.335, 9.305 x 11.805) | 10 | 109.8 |  |
| mechanical | E | (100, 34, 13 x 13) | 4 | 169 |  |
| power | E | (96.752, 3.61, 52.5604 x 23.94) | 50 | 1258.3 |  |
| power_mon | E | (82.605, 107.04, 35.6466 x 16.4185) | 12 | 585.3 |  |
| power_som | E | (65.2798, 26, 24.4202 x 23.94) | 20 | 584.6 |  |
| rj45_connector | E | (150, 108, 20.41 x 20.25) | 3 | 413.3 |  |
| uart_bridge | @usb_uart_connector | (18, 11, 15.63 x 9.3051) | 16 | 145.4 |  |
| usb_jtag | E | (125, 29, 28.582 x 31.4146) | 19 | 897.9 |  |
| usb_pd | @pd_input | (72.025, 115, 10.28 x 8.18) | 6 | 84.1 |  |
| user_io | S | (53, 101, 19.36 x 13.7) | 17 | 265.2 |  |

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
| SY6280AAC (U3) | bringup_modules | +3V3 -> +3V3_LCD | 0.104 | negligible |
| SY6280AAC (U4) | bringup_modules | +3V3 -> +3V3_CAM | 0.304 | negligible |
| SY6280AAC (U5) | bringup_modules | +3V3 -> +3V3_SD | 0.254 | negligible |
| SY6280AAC (U6) | bringup_modules | +5V -> +5V_USB | 0.503 | negligible |
| SY6280AAC (U7) | bringup_modules | +3V3 -> +3V3_PMOD | 0.204 | negligible |
| SY6280AAC (U8) | bringup_modules | +3V3 -> +3V3_USER_LED | 0.016 | negligible |
| SY6280AAC (U9) | bringup_modules | +5V -> +5V_HDMI_TX | 0.058 | negligible |
| SY6280AAC (U1) | fan | +5V -> +5V_FAN | 0.200 | negligible |
| TLV75725PDYDR (U1) | fmc | +3V3 -> +2V5_VADJ | 0.400 | ~0.32 W |
| TPS26631PWPR (U1) | pd_input | +VBUS_IN -> +VIN | 1.275 | negligible |
| SY6280AAC (U1) | pmod_expansion | +3V3 -> +3V3_PMODX | 0.104 | negligible |
| LM61460AANRJRR (U1) | power | +VIN_SYS -> +5V_REG | 2.864 | ~1.59 W |
| LM61460AANRJRR (U2) | power | +5V -> +3V3_REG | 2.245 | ~0.82 W |
| AP2112K-1.8 (U3) | power | +3V3 -> +1V8_REG | 0.006 | negligible |
| LM61460AANRJRR (U4) | power_som | +VIN_SYS -> +5V_SOM | 1.854 | ~0.96 W |
| AP2112K-3.3TRG1 (U4) | usb_jtag | +5V_DBG -> +3V3_DBG | 0.045 | ~0.08 W |

Numbers are the power-tree gate's worst-case declared draws (`boards/carrier/reports/power_tree.txt`); regulators above ~0.3 W want copper pours + stitching vias.
