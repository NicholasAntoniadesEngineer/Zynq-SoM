# Assembly order — stm32_bringup_som

Board 50 x 42 mm. 119 placed parts (66 top / 53 bottom); 3 fiducials are bare-copper marks, excluded from every phase and step.
Section A is the staged hand-assembly + bring-up order; section B is the PCBA process order. Every part appears in exactly one phase and exactly one step.

## A. Incremental bring-up order

| phase | section | parts | checkpoint |
|---|---|---|---|
| 1 | som_j1 | 1 | — |
| 2 | som_j2 | 1 | — |
| 3 | som_j3 | 1 | — |
| 4 | stm32_h7_clock | 3 | — |
| 5 | stm32_power_load | 14 | verify +3V3_SC at TP1001 |
| 6 | stm32_usb_port | 6 | verify +5V_SOM at TP1003; verify +USBC_VBUS at TP5001; verify +USB_VBUS at TP6001; verify +VIN at TP6002 |
| 7 | stm32_buttons | 5 | — |
| 8 | stm32_debug_io | 27 | — |
| 9 | stm32_h7_mcu | 12 | — |
| 10 | stm32_power_or | 14 | — |
| 11 | stm32_rail_sense | 35 | — |

### Phase 1 — som_j1

![phase 1](../renders/assembly/phase_01_som_j1.png)

1 parts (0 top / 1 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| J9001 | DF40C-100DS-0.4V(51) | HRS_DF40C-100DS-0.4V_51_ | som_j1 |

### Phase 2 — som_j2

![phase 2](../renders/assembly/phase_02_som_j2.png)

1 parts (0 top / 1 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| J10002 | DF40C-100DS-0.4V(51) | HRS_DF40C-100DS-0.4V_51_ | som_j2 |

### Phase 3 — som_j3

![phase 3](../renders/assembly/phase_03_som_j3.png)

1 parts (0 top / 1 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| J11003 | DF40C-100DS-0.4V(51) | HRS_DF40C-100DS-0.4V_51_ | som_j3 |

### Phase 4 — stm32_h7_clock

![phase 4](../renders/assembly/phase_04_stm32_h7_clock.png)

3 parts (3 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C4020 | 16p | C_0402_1005Metric | stm32_h7_clock |
| C4021 | 16p | C_0402_1005Metric | stm32_h7_clock |
| Y4001 | 16MHz | X201616MOB4SI | stm32_h7_clock |

### Phase 5 — stm32_power_load

![phase 5](../renders/assembly/phase_05_stm32_power_load.png)

14 parts (9 top / 5 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C1001 | 10u | C_0603_1608Metric | stm32_power_load |
| C1002 | 10u | C_0603_1608Metric | stm32_power_load |
| C1003 | 100n | C_0402_1005Metric | stm32_power_load |
| D1001 | green | LED_0201_0603Metric | stm32_power_load |
| Q1001 | AO3400A | SOT-23 | stm32_power_load |
| R1001 | 100k | R_0402_1005Metric | stm32_power_load |
| R1002 | 330R | R_0402_1005Metric | stm32_power_load |
| R1003 | 100k | R_0402_1005Metric | stm32_power_load |
| R1004 | 180R | R_1206_3216Metric | stm32_power_load |
| TP1001 | +3V3_SC | TestPoint_Pad_D1.0mm | stm32_power_load |
| TP1002 | LOAD_EN | TestPoint_Pad_D1.0mm | stm32_power_load |
| TP1003 | +5V_SOM | TestPoint_Pad_D1.0mm | stm32_power_load |
| TP1004 | GND | TestPoint_Pad_D1.0mm | stm32_power_load |
| U1001 | AP2112K-3.3TRG1 | AP2112K-3.3TRG1 | stm32_power_load |

CHECKPOINT: verify +3V3_SC at TP1001

### Phase 6 — stm32_usb_port

![phase 6](../renders/assembly/phase_06_stm32_usb_port.png)

6 parts (4 top / 2 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C5001 | 10u | C_0603_1608Metric | stm32_usb_port |
| J5001 | TYPE-C-31-M-12 | TYPE-C-31-M-12 | stm32_usb_port |
| R5001 | 5.1k | R_0402_1005Metric | stm32_usb_port |
| R5002 | 5.1k | R_0402_1005Metric | stm32_usb_port |
| TP5001 | +USBC_VBUS | TestPoint_Pad_D1.0mm | stm32_usb_port |
| U5001 | USBLC6-2SC6 | USBLC6-2SC6 | stm32_usb_port |

CHECKPOINT: verify +5V_SOM at TP1003
CHECKPOINT: verify +USBC_VBUS at TP5001
CHECKPOINT: verify +USB_VBUS at TP6001
CHECKPOINT: verify +VIN at TP6002

### Phase 7 — stm32_buttons

![phase 7](../renders/assembly/phase_07_stm32_buttons.png)

5 parts (2 top / 3 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C8023 | 100n | C_0402_1005Metric | stm32_buttons |
| R8002 | 10k | R_0402_1005Metric | stm32_buttons |
| R8006 | 10k | R_0402_1005Metric | stm32_buttons |
| SW8002 | BOOT0 | TS-2030-2-C | stm32_buttons |
| SW8003 | USER | TS-2030-2-C | stm32_buttons |

### Phase 8 — stm32_debug_io

![phase 8](../renders/assembly/phase_08_stm32_debug_io.png)

27 parts (17 top / 10 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C7022 | 100n | C_0402_1005Metric | stm32_debug_io |
| C7024 | 100n | C_0402_1005Metric | stm32_debug_io |
| D7001 | green | LED_0201_0603Metric | stm32_debug_io |
| D7002 | red | LED_0201_0603Metric | stm32_debug_io |
| D7003 | green | LED_0201_0603Metric | stm32_debug_io |
| D7004 | green | LED_0201_0603Metric | stm32_debug_io |
| D7005 | green | LED_0201_0603Metric | stm32_debug_io |
| D7006 | red | LED_0201_0603Metric | stm32_debug_io |
| J7001 | TC2030-IDC-NL | Tag-Connect_TC2030-IDC-NL_2x03_P1.27mm_Vertical | stm32_debug_io |
| J7002 | HDR_2X4_254_SMD | HDR_2X4_254_SMD | stm32_debug_io |
| R7001 | 10k | R_0402_1005Metric | stm32_debug_io |
| R7003 | 330R | R_0402_1005Metric | stm32_debug_io |
| R7004 | 330R | R_0402_1005Metric | stm32_debug_io |
| R7005 | 330R | R_0402_1005Metric | stm32_debug_io |
| R7007 | 4k7 | R_0402_1005Metric | stm32_debug_io |
| R7008 | 4k7 | R_0402_1005Metric | stm32_debug_io |
| R7009 | 330R | R_0402_1005Metric | stm32_debug_io |
| R7010 | 330R | R_0402_1005Metric | stm32_debug_io |
| R7011 | 330R | R_0402_1005Metric | stm32_debug_io |
| SW7001 | NRST | TS-2030-2-C | stm32_debug_io |
| TP7001 | STM32_I2C2_SCL | TestPoint_Pad_D1.0mm | stm32_debug_io |
| TP7002 | STM32_I2C2_SDA | TestPoint_Pad_D1.0mm | stm32_debug_io |
| TP7005 | ESC_PWR_EN | TestPoint_Pad_D1.0mm | stm32_debug_io |
| TP7009 | +3V3_SC_EXT | TestPoint_Pad_D1.0mm | stm32_debug_io |
| TP7010 | SDIO_CLK | TestPoint_Pad_D1.0mm | stm32_debug_io |
| TP7011 | SDIO_CMD | TestPoint_Pad_D1.0mm | stm32_debug_io |
| TP7012 | VBUS_OUT_EN | TestPoint_Pad_D1.0mm | stm32_debug_io |

### Phase 9 — stm32_h7_mcu

![phase 9](../renders/assembly/phase_09_stm32_h7_mcu.png)

12 parts (10 top / 2 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C3001 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3002 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3003 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3004 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3005 | 10u | C_0603_1608Metric | stm32_h7_mcu |
| C3006 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3007 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3008 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3009 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3018 | 2.2u | C_0402_1005Metric | stm32_h7_mcu |
| C3019 | 2.2u | C_0402_1005Metric | stm32_h7_mcu |
| U3001 | STM32H743ZIT6 | STM32H743ZIT6 | stm32_h7_mcu |

### Phase 10 — stm32_power_or

![phase 10](../renders/assembly/phase_10_stm32_power_or.png)

14 parts (11 top / 3 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C6001 | 100n | C_0402_1005Metric | stm32_power_or |
| C6002 | 100n | C_0402_1005Metric | stm32_power_or |
| C6003 | 100n | C_0402_1005Metric | stm32_power_or |
| C6004 | 100n | C_0402_1005Metric | stm32_power_or |
| C6005 | 100n | C_0402_1005Metric | stm32_power_or |
| C6006 | 100n | C_0402_1005Metric | stm32_power_or |
| Q6001 | Si2318CDS-T1-GE3 | Si2318CDS-T1-GE3 | stm32_power_or |
| Q6002 | Si2318CDS-T1-GE3 | Si2318CDS-T1-GE3 | stm32_power_or |
| Q6003 | Si2318CDS-T1-GE3 | Si2318CDS-T1-GE3 | stm32_power_or |
| TP6001 | +USB_VBUS | TestPoint_Pad_D1.0mm | stm32_power_or |
| TP6002 | +VIN | TestPoint_Pad_D1.0mm | stm32_power_or |
| U6001 | LM74700QDBVRQ1 | LM74700QDBVRQ1 | stm32_power_or |
| U6002 | LM74700QDBVRQ1 | LM74700QDBVRQ1 | stm32_power_or |
| U6003 | LM74700QDBVRQ1 | LM74700QDBVRQ1 | stm32_power_or |

### Phase 11 — stm32_rail_sense

![phase 11](../renders/assembly/phase_11_stm32_rail_sense.png)

35 parts (10 top / 25 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C2001 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C2002 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C2003 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C2004 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C2005 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C2006 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C2007 | 100n | C_0402_1005Metric | stm32_rail_sense |
| D2001 | green | LED_0201_0603Metric | stm32_rail_sense |
| D2002 | green | LED_0201_0603Metric | stm32_rail_sense |
| D2003 | green | LED_0201_0603Metric | stm32_rail_sense |
| Q2001 | AO3400A | SOT-23 | stm32_rail_sense |
| R2001 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2002 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2003 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2004 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2005 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2006 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2007 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2008 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2009 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2010 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2011 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2012 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2013 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2014 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2015 | 1k | R_0402_1005Metric | stm32_rail_sense |
| R2016 | 330R | R_0402_1005Metric | stm32_rail_sense |
| R2017 | 330R | R_0402_1005Metric | stm32_rail_sense |
| R2018 | 100k | R_0402_1005Metric | stm32_rail_sense |
| TP2001 | +3V3 | TestPoint_Pad_D1.0mm | stm32_rail_sense |
| TP2002 | +1V8 | TestPoint_Pad_D1.0mm | stm32_rail_sense |
| TP2003 | +3V3_VCCO13 | TestPoint_Pad_D1.0mm | stm32_rail_sense |
| TP2004 | +3V3_VCCO33 | TestPoint_Pad_D1.0mm | stm32_rail_sense |
| TP2005 | +3V3_VCCO34 | TestPoint_Pad_D1.0mm | stm32_rail_sense |
| TP2006 | +3V3_VCCO35 | TestPoint_Pad_D1.0mm | stm32_rail_sense |

## B. Production process order

### Step 1 — Bottom-side SMD (paste + reflow)

![step 1](../renders/assembly/step_1_bottom_smd.png)

50 parts (0 top / 50 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C1001 | 10u | C_0603_1608Metric | stm32_power_load |
| C1002 | 10u | C_0603_1608Metric | stm32_power_load |
| C2001 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C2002 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C2003 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C2004 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C2005 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C2006 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C2007 | 100n | C_0402_1005Metric | stm32_rail_sense |
| C3005 | 10u | C_0603_1608Metric | stm32_h7_mcu |
| C3006 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C6002 | 100n | C_0402_1005Metric | stm32_power_or |
| C6004 | 100n | C_0402_1005Metric | stm32_power_or |
| C6005 | 100n | C_0402_1005Metric | stm32_power_or |
| C7022 | 100n | C_0402_1005Metric | stm32_debug_io |
| C8023 | 100n | C_0402_1005Metric | stm32_buttons |
| R1001 | 100k | R_0402_1005Metric | stm32_power_load |
| R1002 | 330R | R_0402_1005Metric | stm32_power_load |
| R1004 | 180R | R_1206_3216Metric | stm32_power_load |
| R2001 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2002 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2003 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2004 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2005 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2006 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2007 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2008 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2009 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2010 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2011 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2012 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2013 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2014 | 10k | R_0402_1005Metric | stm32_rail_sense |
| R2015 | 1k | R_0402_1005Metric | stm32_rail_sense |
| R2016 | 330R | R_0402_1005Metric | stm32_rail_sense |
| R2017 | 330R | R_0402_1005Metric | stm32_rail_sense |
| R2018 | 100k | R_0402_1005Metric | stm32_rail_sense |
| R5001 | 5.1k | R_0402_1005Metric | stm32_usb_port |
| R5002 | 5.1k | R_0402_1005Metric | stm32_usb_port |
| R7001 | 10k | R_0402_1005Metric | stm32_debug_io |
| R7003 | 330R | R_0402_1005Metric | stm32_debug_io |
| R7004 | 330R | R_0402_1005Metric | stm32_debug_io |
| R7005 | 330R | R_0402_1005Metric | stm32_debug_io |
| R7007 | 4k7 | R_0402_1005Metric | stm32_debug_io |
| R7008 | 4k7 | R_0402_1005Metric | stm32_debug_io |
| R7009 | 330R | R_0402_1005Metric | stm32_debug_io |
| R7010 | 330R | R_0402_1005Metric | stm32_debug_io |
| R7011 | 330R | R_0402_1005Metric | stm32_debug_io |
| R8002 | 10k | R_0402_1005Metric | stm32_buttons |
| R8006 | 10k | R_0402_1005Metric | stm32_buttons |

### Step 2 — Top-side SMD (paste + reflow)

![step 2](../renders/assembly/step_2_top_smd.png)

63 parts (63 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C1003 | 100n | C_0402_1005Metric | stm32_power_load |
| C3001 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3002 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3003 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3004 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3007 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3008 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3009 | 100n | C_0201_0603Metric | stm32_h7_mcu |
| C3018 | 2.2u | C_0402_1005Metric | stm32_h7_mcu |
| C3019 | 2.2u | C_0402_1005Metric | stm32_h7_mcu |
| C4020 | 16p | C_0402_1005Metric | stm32_h7_clock |
| C4021 | 16p | C_0402_1005Metric | stm32_h7_clock |
| C5001 | 10u | C_0603_1608Metric | stm32_usb_port |
| C6001 | 100n | C_0402_1005Metric | stm32_power_or |
| C6003 | 100n | C_0402_1005Metric | stm32_power_or |
| C6006 | 100n | C_0402_1005Metric | stm32_power_or |
| C7024 | 100n | C_0402_1005Metric | stm32_debug_io |
| D1001 | green | LED_0201_0603Metric | stm32_power_load |
| D2001 | green | LED_0201_0603Metric | stm32_rail_sense |
| D2002 | green | LED_0201_0603Metric | stm32_rail_sense |
| D2003 | green | LED_0201_0603Metric | stm32_rail_sense |
| D7001 | green | LED_0201_0603Metric | stm32_debug_io |
| D7002 | red | LED_0201_0603Metric | stm32_debug_io |
| D7003 | green | LED_0201_0603Metric | stm32_debug_io |
| D7004 | green | LED_0201_0603Metric | stm32_debug_io |
| D7005 | green | LED_0201_0603Metric | stm32_debug_io |
| D7006 | red | LED_0201_0603Metric | stm32_debug_io |
| Q1001 | AO3400A | SOT-23 | stm32_power_load |
| Q2001 | AO3400A | SOT-23 | stm32_rail_sense |
| Q6001 | Si2318CDS-T1-GE3 | Si2318CDS-T1-GE3 | stm32_power_or |
| Q6002 | Si2318CDS-T1-GE3 | Si2318CDS-T1-GE3 | stm32_power_or |
| Q6003 | Si2318CDS-T1-GE3 | Si2318CDS-T1-GE3 | stm32_power_or |
| R1003 | 100k | R_0402_1005Metric | stm32_power_load |
| SW7001 | NRST | TS-2030-2-C | stm32_debug_io |
| SW8002 | BOOT0 | TS-2030-2-C | stm32_buttons |
| SW8003 | USER | TS-2030-2-C | stm32_buttons |
| TP1001 | +3V3_SC | TestPoint_Pad_D1.0mm | stm32_power_load |
| TP1002 | LOAD_EN | TestPoint_Pad_D1.0mm | stm32_power_load |
| TP1003 | +5V_SOM | TestPoint_Pad_D1.0mm | stm32_power_load |
| TP1004 | GND | TestPoint_Pad_D1.0mm | stm32_power_load |
| TP2001 | +3V3 | TestPoint_Pad_D1.0mm | stm32_rail_sense |
| TP2002 | +1V8 | TestPoint_Pad_D1.0mm | stm32_rail_sense |
| TP2003 | +3V3_VCCO13 | TestPoint_Pad_D1.0mm | stm32_rail_sense |
| TP2004 | +3V3_VCCO33 | TestPoint_Pad_D1.0mm | stm32_rail_sense |
| TP2005 | +3V3_VCCO34 | TestPoint_Pad_D1.0mm | stm32_rail_sense |
| TP2006 | +3V3_VCCO35 | TestPoint_Pad_D1.0mm | stm32_rail_sense |
| TP5001 | +USBC_VBUS | TestPoint_Pad_D1.0mm | stm32_usb_port |
| TP6001 | +USB_VBUS | TestPoint_Pad_D1.0mm | stm32_power_or |
| TP6002 | +VIN | TestPoint_Pad_D1.0mm | stm32_power_or |
| TP7001 | STM32_I2C2_SCL | TestPoint_Pad_D1.0mm | stm32_debug_io |
| TP7002 | STM32_I2C2_SDA | TestPoint_Pad_D1.0mm | stm32_debug_io |
| TP7005 | ESC_PWR_EN | TestPoint_Pad_D1.0mm | stm32_debug_io |
| TP7009 | +3V3_SC_EXT | TestPoint_Pad_D1.0mm | stm32_debug_io |
| TP7010 | SDIO_CLK | TestPoint_Pad_D1.0mm | stm32_debug_io |
| TP7011 | SDIO_CMD | TestPoint_Pad_D1.0mm | stm32_debug_io |
| TP7012 | VBUS_OUT_EN | TestPoint_Pad_D1.0mm | stm32_debug_io |
| U1001 | AP2112K-3.3TRG1 | AP2112K-3.3TRG1 | stm32_power_load |
| U3001 | STM32H743ZIT6 | STM32H743ZIT6 | stm32_h7_mcu |
| U5001 | USBLC6-2SC6 | USBLC6-2SC6 | stm32_usb_port |
| U6001 | LM74700QDBVRQ1 | LM74700QDBVRQ1 | stm32_power_or |
| U6002 | LM74700QDBVRQ1 | LM74700QDBVRQ1 | stm32_power_or |
| U6003 | LM74700QDBVRQ1 | LM74700QDBVRQ1 | stm32_power_or |
| Y4001 | 16MHz | X201616MOB4SI | stm32_h7_clock |

NOTES: diode polarity (10 parts, D refs): cathode per silkscreen
NOTES: pin-1 orientation (11 parts, U/Q refs): dot per silkscreen

### Step 3 — Through-hole (short-to-tall)

![step 3](../renders/assembly/step_3_tht.png)

No parts in this step on this board.

### Step 4 — Connectors + mechanical hardware

![step 4](../renders/assembly/step_4_connectors_mech.png)

6 parts (3 top / 3 bottom)

| ref | value | package | sheet | joint |
|---|---|---|---|---|
| J5001 | TYPE-C-31-M-12 | TYPE-C-31-M-12 | stm32_usb_port | SMD |
| J7001 | TC2030-IDC-NL | Tag-Connect_TC2030-IDC-NL_2x03_P1.27mm_Vertical | stm32_debug_io | SMD |
| J7002 | HDR_2X4_254_SMD | HDR_2X4_254_SMD | stm32_debug_io | SMD |
| J9001 | DF40C-100DS-0.4V(51) | HRS_DF40C-100DS-0.4V_51_ | som_j1 | SMD |
| J10002 | DF40C-100DS-0.4V(51) | HRS_DF40C-100DS-0.4V_51_ | som_j2 | SMD |
| J11003 | DF40C-100DS-0.4V(51) | HRS_DF40C-100DS-0.4V_51_ | som_j3 | SMD |

NOTES: J5001 TYPE-C-31-M-12 (USB): mating face toward the W board edge
NOTES: J9001, J10002, J11003: DF40C SoM receptacles — the SoM module mates onto them (bring-up section, mate phase)

