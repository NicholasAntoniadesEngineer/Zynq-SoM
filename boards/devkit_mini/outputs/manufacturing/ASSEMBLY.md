# Assembly order — devkit_mini

Board 80 x 70 mm. 183 placed parts (53 top / 130 bottom); 5 fiducials are bare-copper marks, excluded from every phase and step.
Section A is the staged hand-assembly + bring-up order; section B is the PCBA process order. Every part appears in exactly one phase and exactly one step.

## A. Incremental bring-up order

| phase | section | parts | checkpoint |
|---|---|---|---|
| 1 | power entry (pd_input) | 16 | verify +VBUS_IN at TP3001; verify +VIN at TP3002 |
| 2 | power_mon | 15 | — |
| 3 | power | 56 | verify +5V at TP4001; verify +3V3 at TP4002; verify +1V8 at TP4003 |
| 4 | power_som | 20 | verify +5V_SOM at TP6001 |
| 5 | SoM interface (som_j1, som_j2, som_j3) | 3 | — |
| 6 | SoM module mate | 0 | boot/debug via debug_boot: J1001 (JTAG), J1002 (SWD), J1003 (PS_IO), J1004 (GPIO_A), J1005 (GPIO_B), SW1001 (BOOT: DFU BSEL0 BSEL1), SW1002 (RST) |
| 7 | debug_boot | 18 | — |
| 8 | fan | 12 | verify +5V_FAN at TP13001 |
| 9 | som_decoupling | 18 | — |
| 10 | usb_uart_connector | 5 | — |
| 11 | uart_bridge | 16 | — |
| 12 | mechanical hardware (mechanical) | 4 | — |

### Phase 1 — power entry (pd_input)

![phase 1](../renders/assembly/phase_01_power_entry.png)

16 parts (14 top / 2 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C3001 | 100n | C_0603_1608Metric | pd_input |
| C3002 | 10u | C_1210_3225Metric | pd_input |
| C3003 | 47n | C_0603_1608Metric | pd_input |
| C3004 | 100n | C_0402_1005Metric | pd_input |
| D3001 | SMBJ22A | D_SMB | pd_input |
| D3002 | green | LED_0201_0603Metric | pd_input |
| J3001 | TYPE-C-31-M-12 | TYPE-C-31-M-12 | pd_input |
| R3003 | 100k | R_0402_1005Metric | pd_input |
| R3004 | 5.49k | R_0603_1608Metric | pd_input |
| R3005 | 5.1k | R_0603_1608Metric | pd_input |
| R3006 | 100k | R_0402_1005Metric | pd_input |
| R3007 | 10k | R_0402_1005Metric | pd_input |
| TP3001 | +VBUS_IN | TestPoint_Pad_D1.5mm | pd_input |
| TP3002 | +VIN | TestPoint_Pad_D1.5mm | pd_input |
| U3001 | TPS26631PWPR | TPS26631PWPR | pd_input |
| U3002 | USBLC6-2SC6 | USBLC6-2SC6 | pd_input |

CHECKPOINT: verify +VBUS_IN at TP3001
CHECKPOINT: verify +VIN at TP3002

### Phase 2 — power_mon

![phase 2](../renders/assembly/phase_02_power_mon.png)

15 parts (6 top / 9 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C5001 | 100n | C_0402_1005Metric | power_mon |
| C5002 | 100n | C_0402_1005Metric | power_mon |
| C5003 | 10u | C_0603_1608Metric | power_mon |
| D5001 | green | LED_0201_0603Metric | power_mon |
| R5001 | 10k | R_0402_1005Metric | power_mon |
| R5002 | 330R | R_0402_1005Metric | power_mon |
| RS5001 | 10mR | RLM12FTCMR010 | power_mon |
| RS5002 | 10mR | RLM12FTCMR010 | power_mon |
| RS5003 | 10mR | RLM12FTCMR010 | power_mon |
| RS5004 | 20mR | RLM12FTCMR020 | power_mon |
| TP5001 | +3V3_SC | TestPoint_Pad_D1.5mm | power_mon |
| TP5002 | STM32_I2C2_SCL | TestPoint_Pad_D1.5mm | power_mon |
| TP5003 | STM32_I2C2_SDA | TestPoint_Pad_D1.5mm | power_mon |
| U5001 | INA3221AIRGVR | INA3221AIRGVR | power_mon |
| U5002 | INA3221AIRGVR | INA3221AIRGVR | power_mon |

### Phase 3 — power

![phase 3](../renders/assembly/phase_03_power.png)

56 parts (4 top / 52 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C4001 | 100n | C_0603_1608Metric | power |
| C4002 | 10u | C_1206_3216Metric | power |
| C4003 | 10u | C_1206_3216Metric | power |
| C4004 | 100n | C_0603_1608Metric | power |
| C4005 | 22u | C_0805_2012Metric | power |
| C4006 | 22u | C_0805_2012Metric | power |
| C4007 | 100n | C_0402_1005Metric | power |
| C4008 | 22u | C_0805_2012Metric | power |
| C4009 | 100n | C_0603_1608Metric | power |
| C4010 | 22u | C_0805_2012Metric | power |
| C4011 | 22u | C_0805_2012Metric | power |
| C4012 | 1u | C_0603_1608Metric | power |
| C4013 | 1u | C_0603_1608Metric | power |
| C4023 | 22p | C_0603_1608Metric | power |
| C4024 | 1u | C_0603_1608Metric | power |
| C4025 | 100n | C_0603_1608Metric | power |
| C4026 | 22u | C_0805_2012Metric | power |
| C4027 | 22p | C_0603_1608Metric | power |
| C4028 | 1u | C_0603_1608Metric | power |
| C4029 | 100n | C_0402_1005Metric | power |
| C4030 | 22u | C_0805_2012Metric | power |
| C4031 | 1u | C_0603_1608Metric | power |
| C4032 | 1u | C_0603_1608Metric | power |
| D4001 | red | LED_0201_0603Metric | power |
| D4002 | red | LED_0201_0603Metric | power |
| D4003 | red | LED_0201_0603Metric | power |
| L4001 | 10uH | SWPA8040S100MT | power |
| L4002 | 10uH | SWPA8040S100MT | power |
| Q4001 | AO3400A | SOT-23 | power |
| R4001 | 40.2k | R_0603_1608Metric | power |
| R4002 | 10k | R_0402_1005Metric | power |
| R4003 | 1k | R_0402_1005Metric | power |
| R4004 | 23.2k | R_0603_1608Metric | power |
| R4005 | 10k | R_0402_1005Metric | power |
| R4006 | 330R | R_0402_1005Metric | power |
| R4007 | 1k | R_0402_1005Metric | power |
| R4008 | 100k | R_0402_1005Metric | power |
| R4009 | 330R | R_0402_1005Metric | power |
| R4010 | 22k | R_0603_1608Metric | power |
| R4011 | 10R | R_0603_1608Metric | power |
| R4012 | 1k | R_0402_1005Metric | power |
| R4013 | 10R | R_0603_1608Metric | power |
| R4014 | 22k | R_0603_1608Metric | power |
| R4015 | 1k | R_0402_1005Metric | power |
| R4101 | 100k | R_0402_1005Metric | power |
| R4102 | 100k | R_0402_1005Metric | power |
| R4103 | 100k | R_0402_1005Metric | power |
| TP4001 | +5V | TestPoint_Pad_D1.5mm | power |
| TP4002 | +3V3 | TestPoint_Pad_D1.5mm | power |
| TP4003 | +1V8 | TestPoint_Pad_D1.5mm | power |
| TP4005 | EN_5V0 | TestPoint_Pad_D1.5mm | power |
| TP4006 | EN_3V3 | TestPoint_Pad_D1.5mm | power |
| TP4007 | EN_1V8 | TestPoint_Pad_D1.5mm | power |
| U4001 | LM61460AANRJRR | LM61460AANRJRR | power |
| U4002 | LM61460AANRJRR | LM61460AANRJRR | power |
| U4003 | AP2112K-1.8 | SOT-23-5 | power |

CHECKPOINT: verify +5V at TP4001
CHECKPOINT: verify +3V3 at TP4002
CHECKPOINT: verify +1V8 at TP4003

### Phase 4 — power_som

![phase 4](../renders/assembly/phase_04_power_som.png)

20 parts (1 top / 19 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C6014 | 100n | C_0603_1608Metric | power_som |
| C6015 | 10u | C_1206_3216Metric | power_som |
| C6016 | 10u | C_1206_3216Metric | power_som |
| C6017 | 100n | C_0603_1608Metric | power_som |
| C6018 | 22u | C_0805_2012Metric | power_som |
| C6019 | 22u | C_0805_2012Metric | power_som |
| C6021 | 22p | C_0603_1608Metric | power_som |
| C6022 | 1u | C_0603_1608Metric | power_som |
| C6023 | 1u | C_0603_1608Metric | power_som |
| C6025 | 100n | C_0603_1608Metric | power_som |
| D6004 | red | LED_0201_0603Metric | power_som |
| L6003 | 10uH | SWPA8040S100MT | power_som |
| R6014 | 47k5 | R_0603_1608Metric | power_som |
| R6015 | 13k | R_0603_1608Metric | power_som |
| R6016 | 1k | R_0402_1005Metric | power_som |
| R6017 | 10R | R_0603_1608Metric | power_som |
| R6018 | 22k | R_0603_1608Metric | power_som |
| R6019 | 1k | R_0402_1005Metric | power_som |
| TP6001 | +5V_SOM | TestPoint_Pad_D1.5mm | power_som |
| U6004 | LM61460AANRJRR | LM61460AANRJRR | power_som |

CHECKPOINT: verify +5V_SOM at TP6001

### Phase 5 — SoM interface (som_j1, som_j2, som_j3)

![phase 5](../renders/assembly/phase_05_som_interface.png)

3 parts (3 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| J8001 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j1 |
| J9002 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j2 |
| J10003 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j3 |

### Phase 6 — SoM module mate

![phase 6](../renders/assembly/phase_06_som_mate.png)

No solder parts. Mate the SoM module onto J8001, J9002, J10003 after the rail checkpoints above.

CHECKPOINT: boot/debug via debug_boot: J1001 (JTAG), J1002 (SWD), J1003 (PS_IO), J1004 (GPIO_A), J1005 (GPIO_B), SW1001 (BOOT: DFU BSEL0 BSEL1), SW1002 (RST)

### Phase 7 — debug_boot

![phase 7](../renders/assembly/phase_07_debug_boot.png)

18 parts (10 top / 8 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| J1001 | 878311420 | 878311420 | debug_boot |
| J1002 | HX_JN1.27-2x5 | HX_JN1.27-2x5_TP_H4.9 | debug_boot |
| J1003 | HDR_2X4_254_SMD | HDR_2X4_254_SMD | debug_boot |
| J1004 | HDR_2X10_254_SMD | HDR_2X10_254_SMD | debug_boot |
| J1005 | HDR_2X10_254_SMD | HDR_2X10_254_SMD | debug_boot |
| R1001 | 4k7 | R_0402_1005Metric | debug_boot |
| R1002 | 4k7 | R_0402_1005Metric | debug_boot |
| R1003 | 100R | R_0603_1608Metric | debug_boot |
| R1004 | 10k | R_0402_1005Metric | debug_boot |
| R1005 | 10k | R_0402_1005Metric | debug_boot |
| R1006 | 10k | R_0402_1005Metric | debug_boot |
| R1007 | 4k7 | R_0402_1005Metric | debug_boot |
| R1008 | 4k7 | R_0402_1005Metric | debug_boot |
| SW1001 | DIP-4 | DSHP04TSGER | debug_boot |
| SW1002 | RESET | TS-2030-2-C | debug_boot |
| TP1001 | SDIO_CLK | TestPoint_Pad_D1.5mm | debug_boot |
| TP1002 | SDIO_CMD | TestPoint_Pad_D1.5mm | debug_boot |
| TP1003 | VBUS_OUT_EN | TestPoint_Pad_D1.5mm | debug_boot |

### Phase 8 — fan

![phase 8](../renders/assembly/phase_08_fan.png)

12 parts (2 top / 10 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C13001 | 10u | C_0603_1608Metric | fan |
| C13002 | 10u | C_0603_1608Metric | fan |
| D13001 | green | LED_0201_0603Metric | fan |
| J13001 | ZX-SH1.0-4PLT | ZX-SH1.0-4PLT | fan |
| Q13001 | AO3400A | SOT-23 | fan |
| R13001 | 13k | R_0603_1608Metric | fan |
| R13002 | 100k | R_0402_1005Metric | fan |
| R13003 | 10k | R_0402_1005Metric | fan |
| R13004 | 1k | R_0402_1005Metric | fan |
| R13005 | 1k | R_0402_1005Metric | fan |
| TP13001 | +5V_FAN | TestPoint_Pad_D1.5mm | fan |
| U13001 | SY6280AAC | SY6280AAC | fan |

CHECKPOINT: verify +5V_FAN at TP13001

### Phase 9 — som_decoupling

![phase 9](../renders/assembly/phase_09_som_decoupling.png)

18 parts (0 top / 18 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C7001 | 22u | C_0805_2012Metric | som_decoupling |
| C7002 | 22u | C_0805_2012Metric | som_decoupling |
| C7003 | 100n | C_0402_1005Metric | som_decoupling |
| C7004 | 100n | C_0402_1005Metric | som_decoupling |
| C7005 | 100n | C_0402_1005Metric | som_decoupling |
| C7006 | 100n | C_0402_1005Metric | som_decoupling |
| C7007 | 22u | C_0805_2012Metric | som_decoupling |
| C7008 | 22u | C_0805_2012Metric | som_decoupling |
| C7009 | 100n | C_0402_1005Metric | som_decoupling |
| C7010 | 100n | C_0402_1005Metric | som_decoupling |
| C7011 | 100n | C_0402_1005Metric | som_decoupling |
| C7012 | 100n | C_0402_1005Metric | som_decoupling |
| C7013 | 22u | C_0805_2012Metric | som_decoupling |
| C7014 | 22u | C_0805_2012Metric | som_decoupling |
| C7015 | 100n | C_0402_1005Metric | som_decoupling |
| C7016 | 100n | C_0402_1005Metric | som_decoupling |
| C7017 | 100n | C_0402_1005Metric | som_decoupling |
| C7018 | 100n | C_0402_1005Metric | som_decoupling |

### Phase 10 — usb_uart_connector

![phase 10](../renders/assembly/phase_10_usb_uart_connector.png)

5 parts (5 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C12001 | 10u | C_0603_1608Metric | usb_uart_connector |
| J12001 | TYPE-C-31-M-12 | TYPE-C-31-M-12 | usb_uart_connector |
| R12001 | 5.1k | R_0603_1608Metric | usb_uart_connector |
| R12002 | 5.1k | R_0603_1608Metric | usb_uart_connector |
| U12001 | USBLC6-2SC6 | USBLC6-2SC6 | usb_uart_connector |

### Phase 11 — uart_bridge

![phase 11](../renders/assembly/phase_11_uart_bridge.png)

16 parts (4 top / 12 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C11001 | 100n | C_0402_1005Metric | uart_bridge |
| C11002 | 10u | C_0603_1608Metric | uart_bridge |
| C11003 | 100n | C_0402_1005Metric | uart_bridge |
| C11004 | 100n | C_0402_1005Metric | uart_bridge |
| D11001 | green | LED_0201_0603Metric | uart_bridge |
| D11002 | green | LED_0201_0603Metric | uart_bridge |
| D11003 | red | LED_0201_0603Metric | uart_bridge |
| R11001 | 1k | R_0402_1005Metric | uart_bridge |
| R11002 | 22k1 | R_0603_1608Metric | uart_bridge |
| R11003 | 47k5 | R_0603_1608Metric | uart_bridge |
| R11004 | 1k | R_0402_1005Metric | uart_bridge |
| R11005 | 330R | R_0402_1005Metric | uart_bridge |
| R11006 | 1k | R_0402_1005Metric | uart_bridge |
| TP11001 | ZYNQ_PS_UART0_TXD | TestPoint_Pad_D1.5mm | uart_bridge |
| TP11002 | ZYNQ_PS_UART0_RXD | TestPoint_Pad_D1.5mm | uart_bridge |
| U11001 | CP2102N-A02 | CP2102N-A02-GQFN24R | uart_bridge |

### Phase 12 — mechanical hardware (mechanical)

![phase 12](../renders/assembly/phase_12_mechanical.png)

4 parts (4 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| H2001 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical |
| H2002 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical |
| H2003 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical |
| H2004 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical |

## B. Production process order

### Step 1 — Bottom-side SMD (paste + reflow)

![step 1](../renders/assembly/step_1_bottom_smd.png)

130 parts (0 top / 130 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C4001 | 100n | C_0603_1608Metric | power |
| C4002 | 10u | C_1206_3216Metric | power |
| C4003 | 10u | C_1206_3216Metric | power |
| C4004 | 100n | C_0603_1608Metric | power |
| C4005 | 22u | C_0805_2012Metric | power |
| C4006 | 22u | C_0805_2012Metric | power |
| C4007 | 100n | C_0402_1005Metric | power |
| C4008 | 22u | C_0805_2012Metric | power |
| C4009 | 100n | C_0603_1608Metric | power |
| C4010 | 22u | C_0805_2012Metric | power |
| C4011 | 22u | C_0805_2012Metric | power |
| C4012 | 1u | C_0603_1608Metric | power |
| C4013 | 1u | C_0603_1608Metric | power |
| C4023 | 22p | C_0603_1608Metric | power |
| C4024 | 1u | C_0603_1608Metric | power |
| C4025 | 100n | C_0603_1608Metric | power |
| C4026 | 22u | C_0805_2012Metric | power |
| C4027 | 22p | C_0603_1608Metric | power |
| C4028 | 1u | C_0603_1608Metric | power |
| C4029 | 100n | C_0402_1005Metric | power |
| C4030 | 22u | C_0805_2012Metric | power |
| C4031 | 1u | C_0603_1608Metric | power |
| C4032 | 1u | C_0603_1608Metric | power |
| C5002 | 100n | C_0402_1005Metric | power_mon |
| C6014 | 100n | C_0603_1608Metric | power_som |
| C6015 | 10u | C_1206_3216Metric | power_som |
| C6016 | 10u | C_1206_3216Metric | power_som |
| C6017 | 100n | C_0603_1608Metric | power_som |
| C6018 | 22u | C_0805_2012Metric | power_som |
| C6019 | 22u | C_0805_2012Metric | power_som |
| C6021 | 22p | C_0603_1608Metric | power_som |
| C6022 | 1u | C_0603_1608Metric | power_som |
| C6023 | 1u | C_0603_1608Metric | power_som |
| C6025 | 100n | C_0603_1608Metric | power_som |
| C7001 | 22u | C_0805_2012Metric | som_decoupling |
| C7002 | 22u | C_0805_2012Metric | som_decoupling |
| C7003 | 100n | C_0402_1005Metric | som_decoupling |
| C7004 | 100n | C_0402_1005Metric | som_decoupling |
| C7005 | 100n | C_0402_1005Metric | som_decoupling |
| C7006 | 100n | C_0402_1005Metric | som_decoupling |
| C7007 | 22u | C_0805_2012Metric | som_decoupling |
| C7008 | 22u | C_0805_2012Metric | som_decoupling |
| C7009 | 100n | C_0402_1005Metric | som_decoupling |
| C7010 | 100n | C_0402_1005Metric | som_decoupling |
| C7011 | 100n | C_0402_1005Metric | som_decoupling |
| C7012 | 100n | C_0402_1005Metric | som_decoupling |
| C7013 | 22u | C_0805_2012Metric | som_decoupling |
| C7014 | 22u | C_0805_2012Metric | som_decoupling |
| C7015 | 100n | C_0402_1005Metric | som_decoupling |
| C7016 | 100n | C_0402_1005Metric | som_decoupling |
| C7017 | 100n | C_0402_1005Metric | som_decoupling |
| C7018 | 100n | C_0402_1005Metric | som_decoupling |
| C11001 | 100n | C_0402_1005Metric | uart_bridge |
| C11002 | 10u | C_0603_1608Metric | uart_bridge |
| C11003 | 100n | C_0402_1005Metric | uart_bridge |
| C11004 | 100n | C_0402_1005Metric | uart_bridge |
| C13001 | 10u | C_0603_1608Metric | fan |
| C13002 | 10u | C_0603_1608Metric | fan |
| L4001 | 10uH | SWPA8040S100MT | power |
| L4002 | 10uH | SWPA8040S100MT | power |
| L6003 | 10uH | SWPA8040S100MT | power_som |
| Q4001 | AO3400A | SOT-23 | power |
| Q13001 | AO3400A | SOT-23 | fan |
| R1004 | 10k | R_0402_1005Metric | debug_boot |
| R1005 | 10k | R_0402_1005Metric | debug_boot |
| R1006 | 10k | R_0402_1005Metric | debug_boot |
| R1007 | 4k7 | R_0402_1005Metric | debug_boot |
| R1008 | 4k7 | R_0402_1005Metric | debug_boot |
| R4001 | 40.2k | R_0603_1608Metric | power |
| R4002 | 10k | R_0402_1005Metric | power |
| R4003 | 1k | R_0402_1005Metric | power |
| R4004 | 23.2k | R_0603_1608Metric | power |
| R4005 | 10k | R_0402_1005Metric | power |
| R4006 | 330R | R_0402_1005Metric | power |
| R4007 | 1k | R_0402_1005Metric | power |
| R4008 | 100k | R_0402_1005Metric | power |
| R4009 | 330R | R_0402_1005Metric | power |
| R4010 | 22k | R_0603_1608Metric | power |
| R4011 | 10R | R_0603_1608Metric | power |
| R4012 | 1k | R_0402_1005Metric | power |
| R4013 | 10R | R_0603_1608Metric | power |
| R4014 | 22k | R_0603_1608Metric | power |
| R4015 | 1k | R_0402_1005Metric | power |
| R4102 | 100k | R_0402_1005Metric | power |
| R4103 | 100k | R_0402_1005Metric | power |
| R5001 | 10k | R_0402_1005Metric | power_mon |
| R6014 | 47k5 | R_0603_1608Metric | power_som |
| R6015 | 13k | R_0603_1608Metric | power_som |
| R6016 | 1k | R_0402_1005Metric | power_som |
| R6017 | 10R | R_0603_1608Metric | power_som |
| R6018 | 22k | R_0603_1608Metric | power_som |
| R6019 | 1k | R_0402_1005Metric | power_som |
| R11001 | 1k | R_0402_1005Metric | uart_bridge |
| R11002 | 22k1 | R_0603_1608Metric | uart_bridge |
| R11003 | 47k5 | R_0603_1608Metric | uart_bridge |
| R11004 | 1k | R_0402_1005Metric | uart_bridge |
| R11006 | 1k | R_0402_1005Metric | uart_bridge |
| R13001 | 13k | R_0603_1608Metric | fan |
| R13002 | 100k | R_0402_1005Metric | fan |
| R13003 | 10k | R_0402_1005Metric | fan |
| R13004 | 1k | R_0402_1005Metric | fan |
| R13005 | 1k | R_0402_1005Metric | fan |
| RS5002 | 10mR | RLM12FTCMR010 | power_mon |
| RS5003 | 10mR | RLM12FTCMR010 | power_mon |
| RS5004 | 20mR | RLM12FTCMR020 | power_mon |
| TP1001 | SDIO_CLK | TestPoint_Pad_D1.5mm | debug_boot |
| TP1002 | SDIO_CMD | TestPoint_Pad_D1.5mm | debug_boot |
| TP1003 | VBUS_OUT_EN | TestPoint_Pad_D1.5mm | debug_boot |
| TP3001 | +VBUS_IN | TestPoint_Pad_D1.5mm | pd_input |
| TP3002 | +VIN | TestPoint_Pad_D1.5mm | pd_input |
| TP4001 | +5V | TestPoint_Pad_D1.5mm | power |
| TP4002 | +3V3 | TestPoint_Pad_D1.5mm | power |
| TP4003 | +1V8 | TestPoint_Pad_D1.5mm | power |
| TP4005 | EN_5V0 | TestPoint_Pad_D1.5mm | power |
| TP4006 | EN_3V3 | TestPoint_Pad_D1.5mm | power |
| TP4007 | EN_1V8 | TestPoint_Pad_D1.5mm | power |
| TP5001 | +3V3_SC | TestPoint_Pad_D1.5mm | power_mon |
| TP5002 | STM32_I2C2_SCL | TestPoint_Pad_D1.5mm | power_mon |
| TP5003 | STM32_I2C2_SDA | TestPoint_Pad_D1.5mm | power_mon |
| TP6001 | +5V_SOM | TestPoint_Pad_D1.5mm | power_som |
| TP11001 | ZYNQ_PS_UART0_TXD | TestPoint_Pad_D1.5mm | uart_bridge |
| TP11002 | ZYNQ_PS_UART0_RXD | TestPoint_Pad_D1.5mm | uart_bridge |
| TP13001 | +5V_FAN | TestPoint_Pad_D1.5mm | fan |
| U4001 | LM61460AANRJRR | LM61460AANRJRR | power |
| U4002 | LM61460AANRJRR | LM61460AANRJRR | power |
| U4003 | AP2112K-1.8 | SOT-23-5 | power |
| U5002 | INA3221AIRGVR | INA3221AIRGVR | power_mon |
| U6004 | LM61460AANRJRR | LM61460AANRJRR | power_som |
| U11001 | CP2102N-A02 | CP2102N-A02-GQFN24R | uart_bridge |
| U13001 | SY6280AAC | SY6280AAC | fan |

NOTES: pin-1 orientation (9 parts, U/Q refs): dot per silkscreen

### Step 2 — Top-side SMD (paste + reflow)

![step 2](../renders/assembly/step_2_top_smd.png)

38 parts (38 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C3001 | 100n | C_0603_1608Metric | pd_input |
| C3002 | 10u | C_1210_3225Metric | pd_input |
| C3003 | 47n | C_0603_1608Metric | pd_input |
| C3004 | 100n | C_0402_1005Metric | pd_input |
| C5001 | 100n | C_0402_1005Metric | power_mon |
| C5003 | 10u | C_0603_1608Metric | power_mon |
| C12001 | 10u | C_0603_1608Metric | usb_uart_connector |
| D3001 | SMBJ22A | D_SMB | pd_input |
| D3002 | green | LED_0201_0603Metric | pd_input |
| D4001 | red | LED_0201_0603Metric | power |
| D4002 | red | LED_0201_0603Metric | power |
| D4003 | red | LED_0201_0603Metric | power |
| D5001 | green | LED_0201_0603Metric | power_mon |
| D6004 | red | LED_0201_0603Metric | power_som |
| D11001 | green | LED_0201_0603Metric | uart_bridge |
| D11002 | green | LED_0201_0603Metric | uart_bridge |
| D11003 | red | LED_0201_0603Metric | uart_bridge |
| D13001 | green | LED_0201_0603Metric | fan |
| R1001 | 4k7 | R_0402_1005Metric | debug_boot |
| R1002 | 4k7 | R_0402_1005Metric | debug_boot |
| R1003 | 100R | R_0603_1608Metric | debug_boot |
| R3003 | 100k | R_0402_1005Metric | pd_input |
| R3004 | 5.49k | R_0603_1608Metric | pd_input |
| R3005 | 5.1k | R_0603_1608Metric | pd_input |
| R3006 | 100k | R_0402_1005Metric | pd_input |
| R3007 | 10k | R_0402_1005Metric | pd_input |
| R4101 | 100k | R_0402_1005Metric | power |
| R5002 | 330R | R_0402_1005Metric | power_mon |
| R11005 | 330R | R_0402_1005Metric | uart_bridge |
| R12001 | 5.1k | R_0603_1608Metric | usb_uart_connector |
| R12002 | 5.1k | R_0603_1608Metric | usb_uart_connector |
| RS5001 | 10mR | RLM12FTCMR010 | power_mon |
| SW1001 | DIP-4 | DSHP04TSGER | debug_boot |
| SW1002 | RESET | TS-2030-2-C | debug_boot |
| U3001 | TPS26631PWPR | TPS26631PWPR | pd_input |
| U3002 | USBLC6-2SC6 | USBLC6-2SC6 | pd_input |
| U5001 | INA3221AIRGVR | INA3221AIRGVR | power_mon |
| U12001 | USBLC6-2SC6 | USBLC6-2SC6 | usb_uart_connector |

NOTES: diode polarity (11 parts, D refs): cathode per silkscreen
NOTES: pin-1 orientation (U3001, U3002, U5001, U12001): dot per silkscreen

### Step 3 — Through-hole (short-to-tall)

![step 3](../renders/assembly/step_3_tht.png)

No parts in this step on this board.

### Step 4 — Connectors + mechanical hardware

![step 4](../renders/assembly/step_4_connectors_mech.png)

15 parts (15 top / 0 bottom)

| ref | value | package | sheet | joint |
|---|---|---|---|---|
| H2001 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical | THT |
| H2002 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical | THT |
| H2003 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical | THT |
| H2004 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical | THT |
| J1001 | 878311420 | 878311420 | debug_boot | THT |
| J1002 | HX_JN1.27-2x5 | HX_JN1.27-2x5_TP_H4.9 | debug_boot | SMD |
| J1003 | HDR_2X4_254_SMD | HDR_2X4_254_SMD | debug_boot | SMD |
| J1004 | HDR_2X10_254_SMD | HDR_2X10_254_SMD | debug_boot | SMD |
| J1005 | HDR_2X10_254_SMD | HDR_2X10_254_SMD | debug_boot | SMD |
| J3001 | TYPE-C-31-M-12 | TYPE-C-31-M-12 | pd_input | SMD |
| J8001 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j1 | SMD |
| J9002 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j2 | SMD |
| J10003 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j3 | SMD |
| J12001 | TYPE-C-31-M-12 | TYPE-C-31-M-12 | usb_uart_connector | SMD |
| J13001 | ZX-SH1.0-4PLT | ZX-SH1.0-4PLT | fan | SMD |

NOTES: J3001 TYPE-C-31-M-12 (PWR): mating face toward the W board edge
NOTES: J12001 TYPE-C-31-M-12 (UART): mating face toward the N board edge
NOTES: J13001 ZX-SH1.0-4PLT: mates from above
NOTES: J8001, J9002, J10003: DF40C SoM receptacles — the SoM module mates onto them (bring-up section, mate phase)

