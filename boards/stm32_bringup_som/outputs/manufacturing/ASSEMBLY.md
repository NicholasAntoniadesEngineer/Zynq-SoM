# Assembly order — stm32_bringup_som

Board 58.25 x 72.0302 mm. 94 placed parts (37 top / 57 bottom); 5 fiducials are bare-copper marks, excluded from every phase and step.
Section A is the staged hand-assembly + bring-up order; section B is the PCBA process order. Every part appears in exactly one phase and exactly one step.

## A. Incremental bring-up order

| phase | section | parts | checkpoint |
|---|---|---|---|
| 1 | SoM interface (som_j1, som_j2, som_j3) | 3 | — |
| 2 | SoM module mate | 0 | — |
| 3 | stm32_power_load | 14 | verify +3V3_SC at TP2001 |
| 4 | stm32_rail_sense | 33 | — |
| 5 | stm32_debug_io | 29 | — |
| 6 | stm32_h7_mcu | 11 | — |
| 7 | mechanical hardware (mechanical) | 4 | — |

### Phase 1 — SoM interface (som_j1, som_j2, som_j3)

![phase 1](../renders/assembly/phase_01_som_interface.png)

3 parts (3 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| J6001 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j1 |
| J7002 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j2 |
| J8003 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j3 |

### Phase 2 — SoM module mate

![phase 2](../renders/assembly/phase_02_som_mate.png)

No solder parts. Mate the SoM module onto J6001, J7002, J8003 after the rail checkpoints above.

### Phase 3 — stm32_power_load

![phase 3](../renders/assembly/phase_03_stm32_power_load.png)

14 parts (4 top / 10 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C2001 | 10u | C_0805_2012Metric | stm32_power_load |
| C2002 | 10u | C_0805_2012Metric | stm32_power_load |
| C2003 | 100n | C_0603_1608Metric | stm32_power_load |
| D2001 | green | LED_0603_1608Metric | stm32_power_load |
| Q2001 | AO3400A | SOT-23 | stm32_power_load |
| R2001 | 100k | R_0603_1608Metric | stm32_power_load |
| R2002 | 1k | R_0603_1608Metric | stm32_power_load |
| R2003 | 100k | R_0603_1608Metric | stm32_power_load |
| R2004 | 10R | R_0603_1608Metric | stm32_power_load |
| TP2001 | +3V3_SC | TestPoint_Pad_D1.5mm | stm32_power_load |
| TP2002 | LOAD_EN | TestPoint_Pad_D1.5mm | stm32_power_load |
| TP2003 | +5V_SOM | TestPoint_Pad_D1.5mm | stm32_power_load |
| TP2004 | GND | TestPoint_Pad_D1.5mm | stm32_power_load |
| U2001 | AP2112K-3.3TRG1 | AP2112K-3.3TRG1 | stm32_power_load |

CHECKPOINT: verify +3V3_SC at TP2001

### Phase 4 — stm32_rail_sense

![phase 4](../renders/assembly/phase_04_stm32_rail_sense.png)

33 parts (5 top / 28 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C3001 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C3002 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C3003 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C3004 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C3005 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C3006 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C3007 | 100n | C_0603_1608Metric | stm32_rail_sense |
| D3001 | green | LED_0603_1608Metric | stm32_rail_sense |
| D3002 | green | LED_0603_1608Metric | stm32_rail_sense |
| D3003 | green | LED_0603_1608Metric | stm32_rail_sense |
| R3001 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3002 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3003 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3004 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3005 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3006 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3007 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3008 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3009 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3010 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3011 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3012 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3013 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3014 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3015 | 1k | R_0603_1608Metric | stm32_rail_sense |
| R3016 | 330R | R_0603_1608Metric | stm32_rail_sense |
| R3017 | 330R | R_0603_1608Metric | stm32_rail_sense |
| TP3001 | +3V3 | TestPoint_Pad_D1.5mm | stm32_rail_sense |
| TP3002 | +1V8 | TestPoint_Pad_D1.5mm | stm32_rail_sense |
| TP3003 | +3V3_VCCO13 | TestPoint_Pad_D1.5mm | stm32_rail_sense |
| TP3004 | +3V3_VCCO33 | TestPoint_Pad_D1.5mm | stm32_rail_sense |
| TP3005 | +3V3_VCCO34 | TestPoint_Pad_D1.5mm | stm32_rail_sense |
| TP3006 | +3V3_VCCO35 | TestPoint_Pad_D1.5mm | stm32_rail_sense |

### Phase 5 — stm32_debug_io

![phase 5](../renders/assembly/phase_05_stm32_debug_io.png)

29 parts (11 top / 18 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C5022 | 100n | C_0603_1608Metric | stm32_debug_io |
| C5023 | 100n | C_0603_1608Metric | stm32_debug_io |
| D5001 | green | LED_0603_1608Metric | stm32_debug_io |
| D5002 | red | LED_0603_1608Metric | stm32_debug_io |
| D5003 | green | LED_0603_1608Metric | stm32_debug_io |
| J5001 | HX_JN1.27-2x5 | HX_JN1.27-2x5_TP_H4.9 | stm32_debug_io |
| R5001 | 10k | R_0603_1608Metric | stm32_debug_io |
| R5002 | 10k | R_0603_1608Metric | stm32_debug_io |
| R5003 | 330R | R_0603_1608Metric | stm32_debug_io |
| R5004 | 330R | R_0603_1608Metric | stm32_debug_io |
| R5005 | 330R | R_0603_1608Metric | stm32_debug_io |
| R5006 | 10k | R_0603_1608Metric | stm32_debug_io |
| R5007 | 4k7 | R_0603_1608Metric | stm32_debug_io |
| R5008 | 4k7 | R_0603_1608Metric | stm32_debug_io |
| SW5001 | NRST | TS-1187A-B-A-B | stm32_debug_io |
| SW5002 | BOOT0 | TS-1187A-B-A-B | stm32_debug_io |
| SW5003 | USER | TS-1187A-B-A-B | stm32_debug_io |
| TP5001 | STM32_I2C2_SCL | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5002 | STM32_I2C2_SDA | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5003 | ZYNQ_PS_UART0_TX | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5004 | ZYNQ_PS_UART0_RX | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5005 | ESC_PWR_EN | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5006 | STM32_RAIL_EN_5V0 | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5007 | STM32_RAIL_EN_3V3 | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5008 | STM32_RAIL_EN_1V8 | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5009 | +3V3_SC_EXT | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5010 | SDIO_CLK | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5011 | SDIO_CMD | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5012 | VBUS_OUT_EN | TestPoint_Pad_D1.5mm | stm32_debug_io |

### Phase 6 — stm32_h7_mcu

![phase 6](../renders/assembly/phase_06_stm32_h7_mcu.png)

11 parts (10 top / 1 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C4001 | 100n | C_0603_1608Metric | stm32_h7_mcu |
| C4002 | 100n | C_0603_1608Metric | stm32_h7_mcu |
| C4003 | 100n | C_0603_1608Metric | stm32_h7_mcu |
| C4004 | 100n | C_0603_1608Metric | stm32_h7_mcu |
| C4005 | 10u | C_0805_2012Metric | stm32_h7_mcu |
| C4018 | 2.2u | C_0805_2012Metric | stm32_h7_mcu |
| C4019 | 2.2u | C_0805_2012Metric | stm32_h7_mcu |
| C4020 | 16p | C_0603_1608Metric | stm32_h7_mcu |
| C4021 | 16p | C_0603_1608Metric | stm32_h7_mcu |
| U4001 | STM32H743ZIT6 | STM32H743ZIT6 | stm32_h7_mcu |
| Y4001 | 8MHz | 1C208000BC0R | stm32_h7_mcu |

### Phase 7 — mechanical hardware (mechanical)

![phase 7](../renders/assembly/phase_07_mechanical.png)

4 parts (4 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| H1001 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical |
| H1002 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical |
| H1003 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical |
| H1004 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical |

## B. Production process order

### Step 1 — Bottom-side SMD (paste + reflow)

![step 1](../renders/assembly/step_1_bottom_smd.png)

57 parts (0 top / 57 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C2001 | 10u | C_0805_2012Metric | stm32_power_load |
| C2002 | 10u | C_0805_2012Metric | stm32_power_load |
| C2003 | 100n | C_0603_1608Metric | stm32_power_load |
| C3002 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C3003 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C3004 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C3005 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C3006 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C3007 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C4005 | 10u | C_0805_2012Metric | stm32_h7_mcu |
| R2001 | 100k | R_0603_1608Metric | stm32_power_load |
| R2004 | 10R | R_0603_1608Metric | stm32_power_load |
| R3001 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3002 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3003 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3004 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3005 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3006 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3007 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3008 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3009 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3010 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3011 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3012 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3013 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3014 | 10k | R_0603_1608Metric | stm32_rail_sense |
| R3015 | 1k | R_0603_1608Metric | stm32_rail_sense |
| R3017 | 330R | R_0603_1608Metric | stm32_rail_sense |
| R5001 | 10k | R_0603_1608Metric | stm32_debug_io |
| R5003 | 330R | R_0603_1608Metric | stm32_debug_io |
| R5004 | 330R | R_0603_1608Metric | stm32_debug_io |
| R5005 | 330R | R_0603_1608Metric | stm32_debug_io |
| R5007 | 4k7 | R_0603_1608Metric | stm32_debug_io |
| R5008 | 4k7 | R_0603_1608Metric | stm32_debug_io |
| TP2001 | +3V3_SC | TestPoint_Pad_D1.5mm | stm32_power_load |
| TP2002 | LOAD_EN | TestPoint_Pad_D1.5mm | stm32_power_load |
| TP2003 | +5V_SOM | TestPoint_Pad_D1.5mm | stm32_power_load |
| TP2004 | GND | TestPoint_Pad_D1.5mm | stm32_power_load |
| TP3001 | +3V3 | TestPoint_Pad_D1.5mm | stm32_rail_sense |
| TP3002 | +1V8 | TestPoint_Pad_D1.5mm | stm32_rail_sense |
| TP3003 | +3V3_VCCO13 | TestPoint_Pad_D1.5mm | stm32_rail_sense |
| TP3004 | +3V3_VCCO33 | TestPoint_Pad_D1.5mm | stm32_rail_sense |
| TP3005 | +3V3_VCCO34 | TestPoint_Pad_D1.5mm | stm32_rail_sense |
| TP3006 | +3V3_VCCO35 | TestPoint_Pad_D1.5mm | stm32_rail_sense |
| TP5001 | STM32_I2C2_SCL | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5002 | STM32_I2C2_SDA | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5003 | ZYNQ_PS_UART0_TX | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5004 | ZYNQ_PS_UART0_RX | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5005 | ESC_PWR_EN | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5006 | STM32_RAIL_EN_5V0 | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5007 | STM32_RAIL_EN_3V3 | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5008 | STM32_RAIL_EN_1V8 | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5009 | +3V3_SC_EXT | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5010 | SDIO_CLK | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5011 | SDIO_CMD | TestPoint_Pad_D1.5mm | stm32_debug_io |
| TP5012 | VBUS_OUT_EN | TestPoint_Pad_D1.5mm | stm32_debug_io |
| U2001 | AP2112K-3.3TRG1 | AP2112K-3.3TRG1 | stm32_power_load |

NOTES: pin-1 orientation (U2001): dot per silkscreen

### Step 2 — Top-side SMD (paste + reflow)

![step 2](../renders/assembly/step_2_top_smd.png)

29 parts (29 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C3001 | 100n | C_0603_1608Metric | stm32_rail_sense |
| C4001 | 100n | C_0603_1608Metric | stm32_h7_mcu |
| C4002 | 100n | C_0603_1608Metric | stm32_h7_mcu |
| C4003 | 100n | C_0603_1608Metric | stm32_h7_mcu |
| C4004 | 100n | C_0603_1608Metric | stm32_h7_mcu |
| C4018 | 2.2u | C_0805_2012Metric | stm32_h7_mcu |
| C4019 | 2.2u | C_0805_2012Metric | stm32_h7_mcu |
| C4020 | 16p | C_0603_1608Metric | stm32_h7_mcu |
| C4021 | 16p | C_0603_1608Metric | stm32_h7_mcu |
| C5022 | 100n | C_0603_1608Metric | stm32_debug_io |
| C5023 | 100n | C_0603_1608Metric | stm32_debug_io |
| D2001 | green | LED_0603_1608Metric | stm32_power_load |
| D3001 | green | LED_0603_1608Metric | stm32_rail_sense |
| D3002 | green | LED_0603_1608Metric | stm32_rail_sense |
| D3003 | green | LED_0603_1608Metric | stm32_rail_sense |
| D5001 | green | LED_0603_1608Metric | stm32_debug_io |
| D5002 | red | LED_0603_1608Metric | stm32_debug_io |
| D5003 | green | LED_0603_1608Metric | stm32_debug_io |
| Q2001 | AO3400A | SOT-23 | stm32_power_load |
| R2002 | 1k | R_0603_1608Metric | stm32_power_load |
| R2003 | 100k | R_0603_1608Metric | stm32_power_load |
| R3016 | 330R | R_0603_1608Metric | stm32_rail_sense |
| R5002 | 10k | R_0603_1608Metric | stm32_debug_io |
| R5006 | 10k | R_0603_1608Metric | stm32_debug_io |
| SW5001 | NRST | TS-1187A-B-A-B | stm32_debug_io |
| SW5002 | BOOT0 | TS-1187A-B-A-B | stm32_debug_io |
| SW5003 | USER | TS-1187A-B-A-B | stm32_debug_io |
| U4001 | STM32H743ZIT6 | STM32H743ZIT6 | stm32_h7_mcu |
| Y4001 | 8MHz | 1C208000BC0R | stm32_h7_mcu |

NOTES: diode polarity (D2001, D3001, D3002, D3003, D5001, D5002, D5003): cathode per silkscreen
NOTES: pin-1 orientation (Q2001, U4001): dot per silkscreen

### Step 3 — Through-hole (short-to-tall)

![step 3](../renders/assembly/step_3_tht.png)

No parts in this step on this board.

### Step 4 — Connectors + mechanical hardware

![step 4](../renders/assembly/step_4_connectors_mech.png)

8 parts (8 top / 0 bottom)

| ref | value | package | sheet | joint |
|---|---|---|---|---|
| H1001 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical | THT |
| H1002 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical | THT |
| H1003 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical | THT |
| H1004 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical | THT |
| J5001 | HX_JN1.27-2x5 | HX_JN1.27-2x5_TP_H4.9 | stm32_debug_io | SMD |
| J6001 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j1 | SMD |
| J7002 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j2 | SMD |
| J8003 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j3 | SMD |

NOTES: J6001, J7002, J8003: DF40C SoM receptacles — the SoM module mates onto them (bring-up section, mate phase)

