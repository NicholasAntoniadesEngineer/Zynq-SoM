# Floorplan

![floorplan](FLOORPLAN.svg)

## Sources (everything derived, nothing invented)

- SoM outline + connector positions: `som/Zynq_SoM.kicad_pcb` (Edge.Cuts bbox + connector footprints, parsed live)
- block sizes: per-part courtyards (`parts/<MPN>/<MPN>.kicad_mod` F.CrtYd; KiCad-standard footprints from the dims in their names), big parts raw + small parts x3.5 routing factor
- edge pinning + zones: connector parts in each sheet netlist + linker module-connector bindings (incl. `expect=` deferrals)
- electrical notes: `native/src/constraints.cpp` (JLC08161H-3313), `native/src/power_checks.cpp` analysis, typed ports (1.8V SDIO)

## Extracted SoM geometry

SoM outline: **50 x 42 mm**.

| conn | SoM PCB `(at)` | carrier-top view (SoM-rel) | pad extent |
|---|---|---|---|
| J1 | (136.5, 94.5) rot 180 | (29, 3.5) | 19.8 x 3.78 mm |
| J2 | (136.5, 129.5) rot 180 | (29, 38.5) | 19.8 x 3.78 mm |
| J3 | (154.5, 112) rot 90 | (47, 21) | 3.78 x 19.8 mm |

Derived board: **174 x 152 mm**; SoM origin at **(52, 61)** (centered). All coordinates below are board-frame mm, origin top-left, +y down (KiCad convention).

Outline derivation: SoM 50x42 + 7mm halo + 11mm connector band/edge -> core 86x78; component area 6812mm2 / 0.6 fill -> area floor 128x116; + 3mm perimeter keepout -> 135x125 mm (rounded up to 5mm grid); then bounded search over aspects 1, 1.08, 1.1, 1.2, 1.3, 1.4 -> 174x152 mm (the smallest feasible board FOUND by this bounded aspect/grid search and greedy packing order, not a global minimum; holding the REAL 2-sided packed blocks with the estimated cross-subsystem airwire 16073 mm; advisory airwire reference 15612 mm, not an acceptance constraint), SoM 50x42 centered.

## Edge connectors (pinned to edges by their mating direction)

| edge | sheet | block (x, y, w x h) | connector(s) | notes |
|---|---|---|---|---|
| N | usb_jtag_connector | (20.8177, 1.5, 11.2451 x 18.6891) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| N | hdmi_tx | (37.0628, 1.5, 17.3998 x 28.5027) | HDMI-019S (HDMI receptacle) |  |
| N | microsd | (59.4626, 1.5, 19.4743 x 30.2967) | TF-01A (microSD push-pull) |  |
| N | pd_input | (83.937, 1.5, 24.9604 x 22.0264) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| N | usbc_otg | (113.897, 1.5, 25.1549 x 23.2682) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| E | lcd | (149.045, 75.1178, 23.455 x 46.285) | AFC07-S40FCA-00 (FFC 40-pin 0.5mm (LCD)) |  |
| E | camera | (156.725, 19.568, 15.7751 x 28.8347) | SFW15R-1STE1LF (FFC 15-pin 1mm (camera)) |  |
| E | usb_uart_connector | (161.477, 53.4027, 11.0232 x 16.7151) | TYPE-C-31-M-12 (USB-C receptacle) |  |
| S | hdmi_rx | (29.1437, 133.797, 24.2225 x 16.7026) | HDMI-019S (HDMI receptacle) |  |
| S | pmod | (58.3662, 135.916, 46.765 x 14.584) | DS1024-2x6R2 (PMOD 2x6 socket), DS1024-2x6R2 (PMOD 2x6 socket) |  |
| S | pmod_expansion | (110.131, 127.731, 35.015 x 22.769) | DS1024-2x6R2 (PMOD 2x6 socket) |  |

## Interior blocks (zone = dominant SoM connector side, or the power cluster)

| sheet | anchor | block (x, y, w x h) | parts | est mm2 | notes |
|---|---|---|---|---|---|
| board_aux | E | (84, 106, 11.86 x 17.82) | 18 | 211.3 |  |
| board_qwiic | E | (91, 125, 12.3141 x 7.5101) | 3 | 92.5 |  |
| board_services | E | (34, 114, 35.81 x 16.05) | 11 | 574.8 |  |
| bringup_en | E | (51, 106, 19.5 x 7.5) | 15 | 146.2 |  |
| bringup_en_modules | E | (26, 43, 8.2 x 54) | 54 | 442.8 |  |
| bringup_modules | E | (13, 31, 44.1 x 10.63) | 71 | 468.8 |  |
| bringup_rails | E | (35, 43, 13.34 x 70.56) | 21 | 941.3 |  |
| debug_boot | N | (8, 98, 18.76 x 37.63) | 10 | 705.9 |  |
| ethernet | N | (3, 67, 21.745 x 29.7676) | 11 | 647.3 |  |
| fan | E | (71, 125, 18.88 x 7.5) | 10 | 141.6 |  |
| fmc | E | (104, 60, 18.935 x 61.63) | 8 | 1167 |  |
| hdmi_rx_term | @hdmi_rx | (71, 107.09, 11.805 x 7.805) | 10 | 92.1 |  |
| mechanical | E | (140, 38, 13 x 13) | 4 | 169 |  |
| power | E | (123.885, 60.8348, 24.44 x 53.6404) | 50 | 1311 |  |
| power_mon | E | (124.643, 25.0682, 12.6785 x 35.4666) | 10 | 449.7 |  |
| power_som | E | (65.26, 34.7798, 24.44 x 24.4202) | 20 | 596.8 |  |
| rj45_connector | E | (4, 45, 20.41 x 20.77) | 3 | 423.9 |  |
| uart_bridge | @usb_uart_connector | (150, 54, 10.805 x 16.78) | 10 | 181.3 |  |
| usb_jtag | E | (90, 27, 32.512 x 30.8202) | 19 | 1002 |  |
| usb_pd | @pd_input | (54.68, 51, 10.28 x 8.18) | 6 | 84.1 |  |
| user_io | S | (146, 122, 26.82 x 19.3) | 17 | 517.6 |  |

## Routing constraint classes (JLC08161H-3313 — from native/src/constraints.cpp)

| class | nets | geometry (track/gap mm) | match budget |
|---|---|---|---|
| DP100_DIFF | 50 | 0.1148 / 0.2032 | intra-pair <= 0.127..1.27 mm; inter-pair <= 0.127..1.27 mm |
| DP100_TMDS | 16 | 0.1148 / 0.2032 | intra-pair <= 2.9972 mm; inter-pair <= 2.9972 mm |
| DP90_USB | 8 | 0.1455 / 0.2032 | intra-pair <= 3.81 mm; inter-pair <= 3.81 mm |
| I2C | 10 | - | - |
| SD_1V8 | 6 | - | bus to CLK <= 2.5 mm (policy) |

Full per-net table: `carrier/manufacturing/layout_constraints.csv` (+ the `.kicad_dru` rules).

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

Numbers are the power-tree gate's worst-case declared draws (`carrier/reports/power_tree.txt`); regulators above ~0.3 W want copper pours + stitching vias.
