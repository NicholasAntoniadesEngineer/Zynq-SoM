# Assembly order — motor_carrier

Board 101 x 120.75 mm. 399 placed parts (198 top / 201 bottom); 5 fiducials are bare-copper marks, excluded from every phase and step.
Section A is the staged hand-assembly + bring-up order; section B is the PCBA process order. Every part appears in exactly one phase and exactly one step.

## A. Incremental bring-up order

| phase | section | parts | checkpoint |
|---|---|---|---|
| 1 | power entry (esc_power_and_control, pd_input, vbat_supply) | 166 | verify +VBAT_D at TP21004; verify +VBUS_IN at TP10001; verify +VESC at TP6002; verify +VESC_F at TP6005; verify +VESC_IN at TP6001; verify +VESC_MID at TP6006; verify +VESC_P at TP6007; verify +VBAT_SW at TP21001; verify +VIN at TP21003; verify +VIN_PD at TP10002; verify +VPRE at TP21002; verify +5V_MOTOR_IO at TP6004 |
| 2 | power_mon | 12 | — |
| 3 | power | 50 | verify +5V at TP11001; verify +3V3 at TP11002; verify +1V8 at TP11003 |
| 4 | power_som | 20 | verify +5V_SOM at TP13001 |
| 5 | SoM interface (som_j1, som_j2, som_j3) | 3 | — |
| 6 | SoM module mate | 0 | boot/debug via debug_boot: J4001, J4002, SW4001, SW4002 |
| 7 | bringup_en | 15 | — |
| 8 | ethernet | 11 | — |
| 9 | microsd | 17 | verify +3V3 at TP11002 |
| 10 | usb_uart_connector | 5 | — |
| 11 | board_control | 23 | — |
| 12 | can_bus | 13 | verify GND_MOTOR at TP6003 |
| 13 | debug_boot | 11 | — |
| 14 | fan | 12 | verify +5V_FAN at TP22001 |
| 15 | rj45_connector | 3 | — |
| 16 | som_decoupling | 18 | — |
| 17 | uart_bridge | 16 | — |
| 18 | mechanical hardware (mechanical) | 4 | — |

### Phase 1 — power entry (esc_power_and_control, pd_input, vbat_supply)

![phase 1](../renders/assembly/phase_01_power_entry.png)

166 parts (85 top / 81 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C6001 | 100n/100V | C_0603_1608Metric | esc_power_and_control |
| C6002 | 100n | C_0402_1005Metric | esc_power_and_control |
| C6003 | 470u | RVT1H471M1213 | esc_power_and_control |
| C6004 | 470u | RVT1H471M1213 | esc_power_and_control |
| C6005 | 100n/100V | C_0603_1608Metric | esc_power_and_control |
| C6006 | 100n/100V | C_0603_1608Metric | esc_power_and_control |
| C6007 | 1u | C_0603_1608Metric | esc_power_and_control |
| C6008 | 1u/100V | C_1206_3216Metric | esc_power_and_control |
| C6009 | 1u | C_0603_1608Metric | esc_power_and_control |
| C6010 | 100n | C_0402_1005Metric | esc_power_and_control |
| C6011 | 100n/100V | C_0603_1608Metric | esc_power_and_control |
| C6012 | 100n | C_0402_1005Metric | esc_power_and_control |
| C6013 | 10u | C_0603_1608Metric | esc_power_and_control |
| C6014 | 10u | C_0603_1608Metric | esc_power_and_control |
| C6015 | 100n | C_0402_1005Metric | esc_power_and_control |
| C6016 | 100n | C_0402_1005Metric | esc_power_and_control |
| C6017 | 100n | C_0402_1005Metric | esc_power_and_control |
| C6018 | 100n | C_0402_1005Metric | esc_power_and_control |
| C10001 | 100n | C_0603_1608Metric | pd_input |
| C10002 | 10u | C_1210_3225Metric | pd_input |
| C10003 | 47n | C_0603_1608Metric | pd_input |
| C10004 | 100n | C_0402_1005Metric | pd_input |
| C21001 | 47n | C_0603_1608Metric | vbat_supply |
| C21002 | 100n/100V | C_0603_1608Metric | vbat_supply |
| C21003 | 4u7/100V | C_1210_3225Metric | vbat_supply |
| C21004 | 4u7/100V | C_1210_3225Metric | vbat_supply |
| C21005 | 100n/100V | C_0603_1608Metric | vbat_supply |
| C21006 | 100n/100V | C_0603_1608Metric | vbat_supply |
| C21007 | 1u | C_0603_1608Metric | vbat_supply |
| C21008 | 1u | C_0603_1608Metric | vbat_supply |
| C21009 | 100n | C_0603_1608Metric | vbat_supply |
| C21010 | 22u | C_0805_2012Metric | vbat_supply |
| C21011 | 22u | C_0805_2012Metric | vbat_supply |
| C21012 | 22p | C_0603_1608Metric | vbat_supply |
| C21013 | 4u7/100V | C_1210_3225Metric | vbat_supply |
| C21014 | 470u | RVT1H471M1213 | vbat_supply |
| C21015 | 100n | C_0603_1608Metric | vbat_supply |
| C21016 | 100n | C_0603_1608Metric | vbat_supply |
| C21017 | 100n | C_0603_1608Metric | vbat_supply |
| C21018 | 100n | C_0603_1608Metric | vbat_supply |
| C21019 | 10n | C_0603_1608Metric | vbat_supply |
| C21020 | 100n | C_0603_1608Metric | vbat_supply |
| D6001 | SMBJ36A-13-F | SMBJ36A-13-F | esc_power_and_control |
| D6002 | SMBJ36A-13-F | SMBJ36A-13-F | esc_power_and_control |
| D6003 | SS54 | D_SMA | esc_power_and_control |
| D6004 | red | LED_0201_0603Metric | esc_power_and_control |
| D6005 | SMBJ36A-13-F | SMBJ36A-13-F | esc_power_and_control |
| D6006 | SRV05-4 | SOT-23-6 | esc_power_and_control |
| D6007 | SRV05-4 | SOT-23-6 | esc_power_and_control |
| D6008 | SRV05-4 | SOT-23-6 | esc_power_and_control |
| D6009 | blue | LED_0603_1608Metric | esc_power_and_control |
| D10001 | SMBJ22A | D_SMB | pd_input |
| D10002 | green | LED_0201_0603Metric | pd_input |
| D21001 | red | LED_0201_0603Metric | vbat_supply |
| D21002 | SS54 | D_SMA | vbat_supply |
| D21003 | BZT52C12 | D_SOD-123 | vbat_supply |
| D21004 | 1N4148WS | D_SOD-323 | vbat_supply |
| F6001 | 10A | 0458010.DR | esc_power_and_control |
| J6001 | XT60PW-M | XT60PW-M | esc_power_and_control |
| J6002 | XT60PW-F | XT60PW-F | esc_power_and_control |
| J6003 | HX PZ2.54-3x8P ZZ | HX_PZ2.54-3x8P_ZZ | esc_power_and_control |
| J6004 | ZX-SH1.0-4PLT | ZX-SH1.0-4PLT | esc_power_and_control |
| J10001 | TYPE-C-31-M-12 | TYPE-C-31-M-12 | pd_input |
| L21001 | 10uH | SWPA8040S100MT | vbat_supply |
| Q6001 | IPT007N06N | IPT007N06N | esc_power_and_control |
| Q6002 | IPT007N06N | IPT007N06N | esc_power_and_control |
| Q21001 | Si2318CDS-T1-GE3 | Si2318CDS-T1-GE3 | vbat_supply |
| Q21002 | Si2318CDS-T1-GE3 | Si2318CDS-T1-GE3 | vbat_supply |
| Q21003 | MMBT3906LT1G | SOT-23 | vbat_supply |
| Q21004 | MMBT3904LT1G | SOT-23 | vbat_supply |
| Q21005 | MMBT3904LT1G | SOT-23 | vbat_supply |
| R6001 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6002 | 5.1k | R_0603_1608Metric | esc_power_and_control |
| R6003 | 5.1k | R_0603_1608Metric | esc_power_and_control |
| R6004 | 100R | R_0603_1608Metric | esc_power_and_control |
| R6005 | 49.9R | R_0603_1608Metric | esc_power_and_control |
| R6006 | 4k7 | R_0603_1608Metric | esc_power_and_control |
| R6007 | 18.2k | R_0603_1608Metric | esc_power_and_control |
| R6008 | 2.49k | R_0603_1608Metric | esc_power_and_control |
| R6009 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6010 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6011 | 100k | R_0402_1005Metric | esc_power_and_control |
| R6012 | 100k | R_0603_1608Metric | esc_power_and_control |
| R6013 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6014 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6015 | 1M | R_0603_1608Metric | esc_power_and_control |
| R6016 | 22.6k | R_0603_1608Metric | esc_power_and_control |
| R6017 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6018 | 13k | R_0603_1608Metric | esc_power_and_control |
| R6019 | 100k | R_0402_1005Metric | esc_power_and_control |
| R6020 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6021 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6022 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6023 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6024 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6025 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6026 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6027 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6028 | 100k | R_0402_1005Metric | esc_power_and_control |
| R6029 | 1k | R_0402_1005Metric | esc_power_and_control |
| R6030 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6031 | 1k | R_0402_1005Metric | esc_power_and_control |
| R6032 | 10k | R_0402_1005Metric | esc_power_and_control |
| R10003 | 100k | R_0402_1005Metric | pd_input |
| R10004 | 5.49k | R_0603_1608Metric | pd_input |
| R10005 | 5.1k | R_0603_1608Metric | pd_input |
| R10006 | 100k | R_0402_1005Metric | pd_input |
| R10007 | 10k | R_0402_1005Metric | pd_input |
| R21001 | 1M | R_0603_1608Metric | vbat_supply |
| R21002 | 100k | R_0402_1005Metric | vbat_supply |
| R21003 | 51k | R_0603_1608Metric | vbat_supply |
| R21004 | 5.49k | R_0603_1608Metric | vbat_supply |
| R21005 | 100k | R_0402_1005Metric | vbat_supply |
| R21006 | 10R | R_0603_1608Metric | vbat_supply |
| R21007 | 22k | R_0603_1608Metric | vbat_supply |
| R21008 | 47k5 | R_0603_1608Metric | vbat_supply |
| R21009 | 6.8k | R_0603_1608Metric | vbat_supply |
| R21010 | 1k | R_0402_1005Metric | vbat_supply |
| R21011 | 1k | R_0603_1608Metric | vbat_supply |
| R21012 | 470k | R_0603_1608Metric | vbat_supply |
| R21013 | 100k | R_0402_1005Metric | vbat_supply |
| R21014 | 22k | R_0603_1608Metric | vbat_supply |
| R21015 | 100k | R_0402_1005Metric | vbat_supply |
| R21016 | 100k | R_0402_1005Metric | vbat_supply |
| R21017 | 1M | R_0603_1608Metric | vbat_supply |
| R21018 | 10k | R_0402_1005Metric | vbat_supply |
| R21019 | 100k | R_0402_1005Metric | vbat_supply |
| RN6001 | 4D03WGJ0330T5E | 4D03WGJ0330T5E | esc_power_and_control |
| RN6002 | 4D03WGJ0330T5E | 4D03WGJ0330T5E | esc_power_and_control |
| RS6001 | 5mR | RLP25FEGMR005 | esc_power_and_control |
| RT6001 | 0.5mR | RLM25FEGMR50M | esc_power_and_control |
| SW6001 | DIP-4 | DSHP04TSGER | esc_power_and_control |
| TP6001 | +VESC_IN | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6002 | +VESC | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6003 | GND_MOTOR | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6004 | +5V_MOTOR_IO | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6005 | +VESC_F | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6006 | +VESC_MID | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6007 | +VESC_P | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6008 | ESC_PWR_EN | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6009 | PROT_IMON | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6010 | VSENSE_DIV | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6011 | ESC_BIAS | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6012 | OE_BUF_N | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP10001 | +VBUS_IN | TestPoint_Pad_D1.5mm | pd_input |
| TP10002 | +VIN_PD | TestPoint_Pad_D1.5mm | pd_input |
| TP21001 | +VBAT_SW | TestPoint_Pad_D1.5mm | vbat_supply |
| TP21002 | +VPRE | TestPoint_Pad_D1.5mm | vbat_supply |
| TP21003 | +VIN | TestPoint_Pad_D1.5mm | vbat_supply |
| TP21004 | +VBAT_D | TestPoint_Pad_D1.5mm | vbat_supply |
| TP21005 | VBAT_SHDN | TestPoint_Pad_D1.5mm | vbat_supply |
| TP21006 | VBAT_KILL | TestPoint_Pad_D1.5mm | vbat_supply |
| U6001 | INA237AIDGSR | INA237AIDGSR | esc_power_and_control |
| U6002 | LM74930QRGERQ1 | LM74930QRGERQ1 | esc_power_and_control |
| U6003 | SN74HCT245PWR | SN74HCT245PWR | esc_power_and_control |
| U6004 | SY6280AAC | SY6280AAC | esc_power_and_control |
| U6005 | SN74LVC125ADR | SN74LVC125ADR | esc_power_and_control |
| U6006 | SN74LVC125ADR | SN74LVC125ADR | esc_power_and_control |
| U6007 | SN74LVC1G08 | SOT-23-5 | esc_power_and_control |
| U6008 | SN74LVC1G08 | SOT-23-5 | esc_power_and_control |
| U10001 | TPS26631PWPR | TPS26631PWPR | pd_input |
| U10002 | USBLC6-2SC6 | USBLC6-2SC6 | pd_input |
| U21001 | TPS26631PWPR | TPS26631PWPR | vbat_supply |
| U21002 | LM61460AANRJRR | LM61460AANRJRR | vbat_supply |
| U21003 | LM74700QDBVRQ1 | LM74700QDBVRQ1 | vbat_supply |
| U21004 | LM74700QDBVRQ1 | LM74700QDBVRQ1 | vbat_supply |

CHECKPOINT: verify +VBAT_D at TP21004
CHECKPOINT: verify +VBUS_IN at TP10001
CHECKPOINT: verify +VESC at TP6002
CHECKPOINT: verify +VESC_F at TP6005
CHECKPOINT: verify +VESC_IN at TP6001
CHECKPOINT: verify +VESC_MID at TP6006
CHECKPOINT: verify +VESC_P at TP6007
CHECKPOINT: verify +VBAT_SW at TP21001
CHECKPOINT: verify +VIN at TP21003
CHECKPOINT: verify +VIN_PD at TP10002
CHECKPOINT: verify +VPRE at TP21002
CHECKPOINT: verify +5V_MOTOR_IO at TP6004

### Phase 2 — power_mon

![phase 2](../renders/assembly/phase_02_power_mon.png)

12 parts (4 top / 8 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C12001 | 100n | C_0402_1005Metric | power_mon |
| C12002 | 100n | C_0402_1005Metric | power_mon |
| C12003 | 10u | C_0603_1608Metric | power_mon |
| D12001 | green | LED_0201_0603Metric | power_mon |
| R12001 | 10k | R_0402_1005Metric | power_mon |
| R12002 | 330R | R_0402_1005Metric | power_mon |
| RS12001 | 10mR | RLM12FTCMR010 | power_mon |
| RS12002 | 10mR | RLM12FTCMR010 | power_mon |
| RS12003 | 10mR | RLM12FTCMR010 | power_mon |
| RS12004 | 20mR | RLM12FTCMR020 | power_mon |
| U12001 | INA3221AIRGVR | INA3221AIRGVR | power_mon |
| U12002 | INA3221AIRGVR | INA3221AIRGVR | power_mon |

### Phase 3 — power

![phase 3](../renders/assembly/phase_03_power.png)

50 parts (22 top / 28 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C11001 | 100n | C_0603_1608Metric | power |
| C11002 | 10u | C_1206_3216Metric | power |
| C11003 | 10u | C_1206_3216Metric | power |
| C11004 | 100n | C_0603_1608Metric | power |
| C11005 | 22u | C_0805_2012Metric | power |
| C11006 | 22u | C_0805_2012Metric | power |
| C11007 | 100n | C_0402_1005Metric | power |
| C11008 | 22u | C_0805_2012Metric | power |
| C11009 | 100n | C_0603_1608Metric | power |
| C11010 | 22u | C_0805_2012Metric | power |
| C11011 | 22u | C_0805_2012Metric | power |
| C11012 | 1u | C_0603_1608Metric | power |
| C11013 | 1u | C_0603_1608Metric | power |
| C11023 | 22p | C_0603_1608Metric | power |
| C11024 | 1u | C_0603_1608Metric | power |
| C11025 | 100n | C_0603_1608Metric | power |
| C11026 | 22u | C_0805_2012Metric | power |
| C11027 | 22p | C_0603_1608Metric | power |
| C11028 | 1u | C_0603_1608Metric | power |
| C11029 | 100n | C_0402_1005Metric | power |
| C11030 | 22u | C_0805_2012Metric | power |
| C11031 | 1u | C_0603_1608Metric | power |
| C11032 | 1u | C_0603_1608Metric | power |
| D11001 | red | LED_0201_0603Metric | power |
| D11002 | red | LED_0201_0603Metric | power |
| D11003 | red | LED_0201_0603Metric | power |
| L11001 | 10uH | SWPA8040S100MT | power |
| L11002 | 10uH | SWPA8040S100MT | power |
| Q11001 | AO3400A | SOT-23 | power |
| R11001 | 40.2k | R_0603_1608Metric | power |
| R11002 | 10k | R_0402_1005Metric | power |
| R11003 | 1k | R_0402_1005Metric | power |
| R11004 | 23.2k | R_0603_1608Metric | power |
| R11005 | 10k | R_0402_1005Metric | power |
| R11006 | 330R | R_0402_1005Metric | power |
| R11007 | 1k | R_0402_1005Metric | power |
| R11008 | 100k | R_0402_1005Metric | power |
| R11009 | 330R | R_0402_1005Metric | power |
| R11010 | 22k | R_0603_1608Metric | power |
| R11011 | 10R | R_0603_1608Metric | power |
| R11012 | 1k | R_0402_1005Metric | power |
| R11013 | 10R | R_0603_1608Metric | power |
| R11014 | 22k | R_0603_1608Metric | power |
| R11015 | 1k | R_0402_1005Metric | power |
| TP11001 | +5V | TestPoint_Pad_D1.5mm | power |
| TP11002 | +3V3 | TestPoint_Pad_D1.5mm | power |
| TP11003 | +1V8 | TestPoint_Pad_D1.5mm | power |
| U11001 | LM61460AANRJRR | LM61460AANRJRR | power |
| U11002 | LM61460AANRJRR | LM61460AANRJRR | power |
| U11003 | AP2112K-1.8 | SOT-23-5 | power |

CHECKPOINT: verify +5V at TP11001
CHECKPOINT: verify +3V3 at TP11002
CHECKPOINT: verify +1V8 at TP11003

### Phase 4 — power_som

![phase 4](../renders/assembly/phase_04_power_som.png)

20 parts (18 top / 2 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C13014 | 100n | C_0603_1608Metric | power_som |
| C13015 | 10u | C_1206_3216Metric | power_som |
| C13016 | 10u | C_1206_3216Metric | power_som |
| C13017 | 100n | C_0603_1608Metric | power_som |
| C13018 | 22u | C_0805_2012Metric | power_som |
| C13019 | 22u | C_0805_2012Metric | power_som |
| C13021 | 22p | C_0603_1608Metric | power_som |
| C13022 | 1u | C_0603_1608Metric | power_som |
| C13023 | 1u | C_0603_1608Metric | power_som |
| C13025 | 100n | C_0603_1608Metric | power_som |
| D13004 | red | LED_0201_0603Metric | power_som |
| L13003 | 10uH | SWPA8040S100MT | power_som |
| R13014 | 47k5 | R_0603_1608Metric | power_som |
| R13015 | 13k | R_0603_1608Metric | power_som |
| R13016 | 1k | R_0402_1005Metric | power_som |
| R13017 | 10R | R_0603_1608Metric | power_som |
| R13018 | 22k | R_0603_1608Metric | power_som |
| R13019 | 1k | R_0402_1005Metric | power_som |
| TP13001 | +5V_SOM | TestPoint_Pad_D1.5mm | power_som |
| U13004 | LM61460AANRJRR | LM61460AANRJRR | power_som |

CHECKPOINT: verify +5V_SOM at TP13001

### Phase 5 — SoM interface (som_j1, som_j2, som_j3)

![phase 5](../renders/assembly/phase_05_som_interface.png)

3 parts (3 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| J16001 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j1 |
| J17002 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j2 |
| J18003 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j3 |

### Phase 6 — SoM module mate

![phase 6](../renders/assembly/phase_06_som_mate.png)

No solder parts. Mate the SoM module onto J16001, J17002, J18003 after the rail checkpoints above.

CHECKPOINT: boot/debug via debug_boot: J4001, J4002, SW4001, SW4002

### Phase 7 — bringup_en

![phase 7](../renders/assembly/phase_07_bringup_en.png)

15 parts (1 top / 14 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C2001 | 100n | C_0402_1005Metric | bringup_en |
| C2002 | 100n | C_0402_1005Metric | bringup_en |
| C2003 | 100n | C_0402_1005Metric | bringup_en |
| R2001 | 100k | R_0402_1005Metric | bringup_en |
| R2002 | 100k | R_0402_1005Metric | bringup_en |
| R2003 | 100k | R_0402_1005Metric | bringup_en |
| R2004 | 100k | R_0402_1005Metric | bringup_en |
| R2005 | 100k | R_0402_1005Metric | bringup_en |
| R2006 | 100k | R_0402_1005Metric | bringup_en |
| TP2001 | EN_5V0 | TestPoint_Pad_D1.5mm | bringup_en |
| TP2002 | EN_3V3 | TestPoint_Pad_D1.5mm | bringup_en |
| TP2003 | EN_1V8 | TestPoint_Pad_D1.5mm | bringup_en |
| U2001 | SN74LVC1G08 | SOT-23-5 | bringup_en |
| U2002 | SN74LVC1G08 | SOT-23-5 | bringup_en |
| U2003 | SN74LVC1G08 | SOT-23-5 | bringup_en |

### Phase 8 — ethernet

![phase 8](../renders/assembly/phase_08_ethernet.png)

11 parts (10 top / 1 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C7001 | 1n | C_1206_3225Metric | ethernet |
| C7002 | 1n | C_1206_3225Metric | ethernet |
| C7003 | 1n | C_1206_3225Metric | ethernet |
| C7004 | 1n | C_1206_3225Metric | ethernet |
| C7005 | 1n | C_1206_3225Metric | ethernet |
| C7006 | 100n | C_0402_1005Metric | ethernet |
| R7001 | 75R | R_0603_1608Metric | ethernet |
| R7002 | 75R | R_0603_1608Metric | ethernet |
| R7003 | 75R | R_0603_1608Metric | ethernet |
| R7004 | 75R | R_0603_1608Metric | ethernet |
| T7001 | HX5008NLT | HX5008NLT | ethernet |

### Phase 9 — microsd

![phase 9](../renders/assembly/phase_09_microsd.png)

17 parts (14 top / 3 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C9001 | 100n | C_0402_1005Metric | microsd |
| C9002 | 100n | C_0402_1005Metric | microsd |
| C9003 | 22u | C_0805_2012Metric | microsd |
| C9004 | 100n | C_0402_1005Metric | microsd |
| D9001 | green | LED_0201_0603Metric | microsd |
| J9001 | TF-01A | TF-01A | microsd |
| R9001 | 100k | R_0402_1005Metric | microsd |
| R9002 | 100k | R_0402_1005Metric | microsd |
| R9003 | 100k | R_0402_1005Metric | microsd |
| R9004 | 100k | R_0402_1005Metric | microsd |
| R9005 | 100k | R_0402_1005Metric | microsd |
| R9006 | 10k | R_0402_1005Metric | microsd |
| R9007 | 330R | R_0402_1005Metric | microsd |
| TP9001 | SDIO_CMD | TestPoint_Pad_D1.5mm | microsd |
| TP9002 | SDIO_CLK | TestPoint_Pad_D1.5mm | microsd |
| U9001 | TXS02612RTWR | TXS02612RTWR | microsd |
| U9002 | TPD6E001RSER | TPD6E001RSER | microsd |

CHECKPOINT: verify +3V3 at TP11002

### Phase 10 — usb_uart_connector

![phase 10](../renders/assembly/phase_10_usb_uart_connector.png)

5 parts (5 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C20001 | 10u | C_0603_1608Metric | usb_uart_connector |
| J20001 | TYPE-C-31-M-12 | TYPE-C-31-M-12 | usb_uart_connector |
| R20001 | 5.1k | R_0603_1608Metric | usb_uart_connector |
| R20002 | 5.1k | R_0603_1608Metric | usb_uart_connector |
| U20001 | USBLC6-2SC6 | USBLC6-2SC6 | usb_uart_connector |

### Phase 11 — board_control

![phase 11](../renders/assembly/phase_11_board_control.png)

23 parts (7 top / 16 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C1001 | 100n | C_0402_1005Metric | board_control |
| D1001 | green | LED_0201_0603Metric | board_control |
| D1002 | red | LED_0201_0603Metric | board_control |
| R1001 | 4k7 | R_0402_1005Metric | board_control |
| R1002 | 4k7 | R_0402_1005Metric | board_control |
| R1003 | 10k | R_0402_1005Metric | board_control |
| R1004 | 100k | R_0402_1005Metric | board_control |
| R1005 | 330R | R_0402_1005Metric | board_control |
| R1006 | 1k | R_0402_1005Metric | board_control |
| R1007 | 10k | R_0402_1005Metric | board_control |
| R1008 | 1k | R_0402_1005Metric | board_control |
| R1009 | 100k | R_0402_1005Metric | board_control |
| SW1001 | DIP-4 | DSHP04TSGER | board_control |
| SW1002 | USER | TS-2030-2-C | board_control |
| TP1001 | VBAT_KILL | TestPoint_Pad_D1.5mm | board_control |
| TP1002 | XP17 | TestPoint_Pad_D1.5mm | board_control |
| TP1005 | STM32_I2C2_SCL | TestPoint_Pad_D1.5mm | board_control |
| TP1006 | STM32_I2C2_SDA | TestPoint_Pad_D1.5mm | board_control |
| TP1007 | +3V3_SC | TestPoint_Pad_D1.5mm | board_control |
| TP1008 | SC_INT_N | TestPoint_Pad_D1.5mm | board_control |
| TP1009 | PUDC_34 | TestPoint_Pad_D1.5mm | board_control |
| TP1011 | ESC_PWR_REQ | TestPoint_Pad_D1.5mm | board_control |
| U1001 | TCA9535PWR | TCA9535PWR | board_control |

### Phase 12 — can_bus

![phase 12](../renders/assembly/phase_12_can_bus.png)

13 parts (6 top / 7 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C3001 | 100n | C_0402_1005Metric | can_bus |
| C3002 | 100n | C_0402_1005Metric | can_bus |
| D3001 | NUP2105LT1G | NUP2105LT1G | can_bus |
| D3002 | green | LED_0201_0603Metric | can_bus |
| J3001 | ZX-SH1.0-4PLT | ZX-SH1.0-4PLT | can_bus |
| J3002 | ZX-SH1.0-4PLT | ZX-SH1.0-4PLT | can_bus |
| R3001 | 10k | R_0402_1005Metric | can_bus |
| R3002 | 120R | R_0603_1608Metric | can_bus |
| R3003 | 1k | R_0402_1005Metric | can_bus |
| SW3001 | DIP-4 | DSHP04TSGER | can_bus |
| TP3001 | CAN_H | TestPoint_Pad_D1.5mm | can_bus |
| TP3002 | CAN_L | TestPoint_Pad_D1.5mm | can_bus |
| U3001 | TCAN1042HGVDR | TCAN1042HGVDR | can_bus |

CHECKPOINT: verify GND_MOTOR at TP6003

### Phase 13 — debug_boot

![phase 13](../renders/assembly/phase_13_debug_boot.png)

11 parts (9 top / 2 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| J4001 | 878311420 | 878311420 | debug_boot |
| J4002 | HX_JN1.27-2x5 | HX_JN1.27-2x5_TP_H4.9 | debug_boot |
| R4001 | 4k7 | R_0402_1005Metric | debug_boot |
| R4002 | 4k7 | R_0402_1005Metric | debug_boot |
| R4003 | 100R | R_0603_1608Metric | debug_boot |
| R4004 | 10k | R_0402_1005Metric | debug_boot |
| R4005 | 10k | R_0402_1005Metric | debug_boot |
| R4006 | 10k | R_0402_1005Metric | debug_boot |
| SW4001 | DIP-4 | DSHP04TSGER | debug_boot |
| SW4002 | RESET | TS-2030-2-C | debug_boot |
| TP4001 | VBUS_OUT_EN | TestPoint_Pad_D1.5mm | debug_boot |

### Phase 14 — fan

![phase 14](../renders/assembly/phase_14_fan.png)

12 parts (2 top / 10 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C22001 | 10u | C_0603_1608Metric | fan |
| C22002 | 10u | C_0603_1608Metric | fan |
| D22001 | green | LED_0201_0603Metric | fan |
| J22001 | ZX-SH1.0-4PLT | ZX-SH1.0-4PLT | fan |
| Q22001 | AO3400A | SOT-23 | fan |
| R22001 | 13k | R_0603_1608Metric | fan |
| R22002 | 100k | R_0402_1005Metric | fan |
| R22003 | 10k | R_0402_1005Metric | fan |
| R22004 | 1k | R_0402_1005Metric | fan |
| R22005 | 1k | R_0402_1005Metric | fan |
| TP22001 | +5V_FAN | TestPoint_Pad_D1.5mm | fan |
| U22001 | SY6280AAC | SY6280AAC | fan |

CHECKPOINT: verify +5V_FAN at TP22001

### Phase 15 — rj45_connector

![phase 15](../renders/assembly/phase_15_rj45_connector.png)

3 parts (2 top / 1 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| J14001 | KH-5224-8P8C-D | KH-5224-8P8C-D | rj45_connector |
| R14001 | 330R | R_0402_1005Metric | rj45_connector |
| R14002 | 330R | R_0402_1005Metric | rj45_connector |

### Phase 16 — som_decoupling

![phase 16](../renders/assembly/phase_16_som_decoupling.png)

18 parts (0 top / 18 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C15001 | 22u | C_0805_2012Metric | som_decoupling |
| C15002 | 22u | C_0805_2012Metric | som_decoupling |
| C15003 | 100n | C_0402_1005Metric | som_decoupling |
| C15004 | 100n | C_0402_1005Metric | som_decoupling |
| C15005 | 100n | C_0402_1005Metric | som_decoupling |
| C15006 | 100n | C_0402_1005Metric | som_decoupling |
| C15007 | 22u | C_0805_2012Metric | som_decoupling |
| C15008 | 22u | C_0805_2012Metric | som_decoupling |
| C15009 | 100n | C_0402_1005Metric | som_decoupling |
| C15010 | 100n | C_0402_1005Metric | som_decoupling |
| C15011 | 100n | C_0402_1005Metric | som_decoupling |
| C15012 | 100n | C_0402_1005Metric | som_decoupling |
| C15013 | 22u | C_0805_2012Metric | som_decoupling |
| C15014 | 22u | C_0805_2012Metric | som_decoupling |
| C15015 | 100n | C_0402_1005Metric | som_decoupling |
| C15016 | 100n | C_0402_1005Metric | som_decoupling |
| C15017 | 100n | C_0402_1005Metric | som_decoupling |
| C15018 | 100n | C_0402_1005Metric | som_decoupling |

### Phase 17 — uart_bridge

![phase 17](../renders/assembly/phase_17_uart_bridge.png)

16 parts (6 top / 10 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C19001 | 100n | C_0402_1005Metric | uart_bridge |
| C19002 | 10u | C_0603_1608Metric | uart_bridge |
| C19003 | 100n | C_0402_1005Metric | uart_bridge |
| C19004 | 100n | C_0402_1005Metric | uart_bridge |
| D19001 | green | LED_0201_0603Metric | uart_bridge |
| D19002 | green | LED_0201_0603Metric | uart_bridge |
| D19003 | red | LED_0201_0603Metric | uart_bridge |
| R19001 | 1k | R_0402_1005Metric | uart_bridge |
| R19002 | 22k1 | R_0603_1608Metric | uart_bridge |
| R19003 | 47k5 | R_0603_1608Metric | uart_bridge |
| R19004 | 1k | R_0402_1005Metric | uart_bridge |
| R19005 | 330R | R_0402_1005Metric | uart_bridge |
| R19006 | 1k | R_0402_1005Metric | uart_bridge |
| TP19001 | ZYNQ_PS_UART0_TXD | TestPoint_Pad_D1.5mm | uart_bridge |
| TP19002 | ZYNQ_PS_UART0_RXD | TestPoint_Pad_D1.5mm | uart_bridge |
| U19001 | CP2102N-A02 | CP2102N-A02-GQFN24R | uart_bridge |

### Phase 18 — mechanical hardware (mechanical)

![phase 18](../renders/assembly/phase_18_mechanical.png)

4 parts (4 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| H8001 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical |
| H8002 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical |
| H8003 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical |
| H8004 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical |

## B. Production process order

### Step 1 — Bottom-side SMD (paste + reflow)

![step 1](../renders/assembly/step_1_bottom_smd.png)

201 parts (0 top / 201 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C1001 | 100n | C_0402_1005Metric | board_control |
| C2001 | 100n | C_0402_1005Metric | bringup_en |
| C2002 | 100n | C_0402_1005Metric | bringup_en |
| C2003 | 100n | C_0402_1005Metric | bringup_en |
| C3001 | 100n | C_0402_1005Metric | can_bus |
| C3002 | 100n | C_0402_1005Metric | can_bus |
| C6001 | 100n/100V | C_0603_1608Metric | esc_power_and_control |
| C6002 | 100n | C_0402_1005Metric | esc_power_and_control |
| C6006 | 100n/100V | C_0603_1608Metric | esc_power_and_control |
| C6009 | 1u | C_0603_1608Metric | esc_power_and_control |
| C6010 | 100n | C_0402_1005Metric | esc_power_and_control |
| C6013 | 10u | C_0603_1608Metric | esc_power_and_control |
| C6014 | 10u | C_0603_1608Metric | esc_power_and_control |
| C6015 | 100n | C_0402_1005Metric | esc_power_and_control |
| C6016 | 100n | C_0402_1005Metric | esc_power_and_control |
| C6017 | 100n | C_0402_1005Metric | esc_power_and_control |
| C6018 | 100n | C_0402_1005Metric | esc_power_and_control |
| C7006 | 100n | C_0402_1005Metric | ethernet |
| C9003 | 22u | C_0805_2012Metric | microsd |
| C10004 | 100n | C_0402_1005Metric | pd_input |
| C11007 | 100n | C_0402_1005Metric | power |
| C11008 | 22u | C_0805_2012Metric | power |
| C11009 | 100n | C_0603_1608Metric | power |
| C11010 | 22u | C_0805_2012Metric | power |
| C11011 | 22u | C_0805_2012Metric | power |
| C11012 | 1u | C_0603_1608Metric | power |
| C11013 | 1u | C_0603_1608Metric | power |
| C11023 | 22p | C_0603_1608Metric | power |
| C11029 | 100n | C_0402_1005Metric | power |
| C11030 | 22u | C_0805_2012Metric | power |
| C11031 | 1u | C_0603_1608Metric | power |
| C11032 | 1u | C_0603_1608Metric | power |
| C12002 | 100n | C_0402_1005Metric | power_mon |
| C12003 | 10u | C_0603_1608Metric | power_mon |
| C15001 | 22u | C_0805_2012Metric | som_decoupling |
| C15002 | 22u | C_0805_2012Metric | som_decoupling |
| C15003 | 100n | C_0402_1005Metric | som_decoupling |
| C15004 | 100n | C_0402_1005Metric | som_decoupling |
| C15005 | 100n | C_0402_1005Metric | som_decoupling |
| C15006 | 100n | C_0402_1005Metric | som_decoupling |
| C15007 | 22u | C_0805_2012Metric | som_decoupling |
| C15008 | 22u | C_0805_2012Metric | som_decoupling |
| C15009 | 100n | C_0402_1005Metric | som_decoupling |
| C15010 | 100n | C_0402_1005Metric | som_decoupling |
| C15011 | 100n | C_0402_1005Metric | som_decoupling |
| C15012 | 100n | C_0402_1005Metric | som_decoupling |
| C15013 | 22u | C_0805_2012Metric | som_decoupling |
| C15014 | 22u | C_0805_2012Metric | som_decoupling |
| C15015 | 100n | C_0402_1005Metric | som_decoupling |
| C15016 | 100n | C_0402_1005Metric | som_decoupling |
| C15017 | 100n | C_0402_1005Metric | som_decoupling |
| C15018 | 100n | C_0402_1005Metric | som_decoupling |
| C19001 | 100n | C_0402_1005Metric | uart_bridge |
| C19002 | 10u | C_0603_1608Metric | uart_bridge |
| C19003 | 100n | C_0402_1005Metric | uart_bridge |
| C19004 | 100n | C_0402_1005Metric | uart_bridge |
| C21001 | 47n | C_0603_1608Metric | vbat_supply |
| C21015 | 100n | C_0603_1608Metric | vbat_supply |
| C21016 | 100n | C_0603_1608Metric | vbat_supply |
| C21017 | 100n | C_0603_1608Metric | vbat_supply |
| C21018 | 100n | C_0603_1608Metric | vbat_supply |
| C22001 | 10u | C_0603_1608Metric | fan |
| C22002 | 10u | C_0603_1608Metric | fan |
| D6003 | SS54 | D_SMA | esc_power_and_control |
| D21002 | SS54 | D_SMA | vbat_supply |
| D21003 | BZT52C12 | D_SOD-123 | vbat_supply |
| L11002 | 10uH | SWPA8040S100MT | power |
| Q6002 | IPT007N06N | IPT007N06N | esc_power_and_control |
| Q11001 | AO3400A | SOT-23 | power |
| Q21001 | Si2318CDS-T1-GE3 | Si2318CDS-T1-GE3 | vbat_supply |
| Q21002 | Si2318CDS-T1-GE3 | Si2318CDS-T1-GE3 | vbat_supply |
| Q21003 | MMBT3906LT1G | SOT-23 | vbat_supply |
| Q21004 | MMBT3904LT1G | SOT-23 | vbat_supply |
| Q21005 | MMBT3904LT1G | SOT-23 | vbat_supply |
| Q22001 | AO3400A | SOT-23 | fan |
| R1001 | 4k7 | R_0402_1005Metric | board_control |
| R1003 | 10k | R_0402_1005Metric | board_control |
| R1004 | 100k | R_0402_1005Metric | board_control |
| R1005 | 330R | R_0402_1005Metric | board_control |
| R1007 | 10k | R_0402_1005Metric | board_control |
| R1008 | 1k | R_0402_1005Metric | board_control |
| R2001 | 100k | R_0402_1005Metric | bringup_en |
| R2002 | 100k | R_0402_1005Metric | bringup_en |
| R2004 | 100k | R_0402_1005Metric | bringup_en |
| R2005 | 100k | R_0402_1005Metric | bringup_en |
| R2006 | 100k | R_0402_1005Metric | bringup_en |
| R3001 | 10k | R_0402_1005Metric | can_bus |
| R3002 | 120R | R_0603_1608Metric | can_bus |
| R4004 | 10k | R_0402_1005Metric | debug_boot |
| R4006 | 10k | R_0402_1005Metric | debug_boot |
| R6001 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6002 | 5.1k | R_0603_1608Metric | esc_power_and_control |
| R6003 | 5.1k | R_0603_1608Metric | esc_power_and_control |
| R6005 | 49.9R | R_0603_1608Metric | esc_power_and_control |
| R6006 | 4k7 | R_0603_1608Metric | esc_power_and_control |
| R6007 | 18.2k | R_0603_1608Metric | esc_power_and_control |
| R6010 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6014 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6018 | 13k | R_0603_1608Metric | esc_power_and_control |
| R6019 | 100k | R_0402_1005Metric | esc_power_and_control |
| R6023 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6024 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6027 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6028 | 100k | R_0402_1005Metric | esc_power_and_control |
| R6029 | 1k | R_0402_1005Metric | esc_power_and_control |
| R6030 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6031 | 1k | R_0402_1005Metric | esc_power_and_control |
| R6032 | 10k | R_0402_1005Metric | esc_power_and_control |
| R10007 | 10k | R_0402_1005Metric | pd_input |
| R11004 | 23.2k | R_0603_1608Metric | power |
| R11005 | 10k | R_0402_1005Metric | power |
| R11006 | 330R | R_0402_1005Metric | power |
| R11007 | 1k | R_0402_1005Metric | power |
| R11008 | 100k | R_0402_1005Metric | power |
| R11009 | 330R | R_0402_1005Metric | power |
| R11013 | 10R | R_0603_1608Metric | power |
| R11014 | 22k | R_0603_1608Metric | power |
| R11015 | 1k | R_0402_1005Metric | power |
| R12001 | 10k | R_0402_1005Metric | power_mon |
| R13016 | 1k | R_0402_1005Metric | power_som |
| R14002 | 330R | R_0402_1005Metric | rj45_connector |
| R19001 | 1k | R_0402_1005Metric | uart_bridge |
| R19002 | 22k1 | R_0603_1608Metric | uart_bridge |
| R19003 | 47k5 | R_0603_1608Metric | uart_bridge |
| R21001 | 1M | R_0603_1608Metric | vbat_supply |
| R21005 | 100k | R_0402_1005Metric | vbat_supply |
| R21011 | 1k | R_0603_1608Metric | vbat_supply |
| R21012 | 470k | R_0603_1608Metric | vbat_supply |
| R21017 | 1M | R_0603_1608Metric | vbat_supply |
| R22001 | 13k | R_0603_1608Metric | fan |
| R22002 | 100k | R_0402_1005Metric | fan |
| R22003 | 10k | R_0402_1005Metric | fan |
| R22004 | 1k | R_0402_1005Metric | fan |
| R22005 | 1k | R_0402_1005Metric | fan |
| RN6001 | 4D03WGJ0330T5E | 4D03WGJ0330T5E | esc_power_and_control |
| RN6002 | 4D03WGJ0330T5E | 4D03WGJ0330T5E | esc_power_and_control |
| RS6001 | 5mR | RLP25FEGMR005 | esc_power_and_control |
| RS12001 | 10mR | RLM12FTCMR010 | power_mon |
| RS12002 | 10mR | RLM12FTCMR010 | power_mon |
| RS12003 | 10mR | RLM12FTCMR010 | power_mon |
| RS12004 | 20mR | RLM12FTCMR020 | power_mon |
| TP1001 | VBAT_KILL | TestPoint_Pad_D1.5mm | board_control |
| TP1002 | XP17 | TestPoint_Pad_D1.5mm | board_control |
| TP1005 | STM32_I2C2_SCL | TestPoint_Pad_D1.5mm | board_control |
| TP1006 | STM32_I2C2_SDA | TestPoint_Pad_D1.5mm | board_control |
| TP1007 | +3V3_SC | TestPoint_Pad_D1.5mm | board_control |
| TP1008 | SC_INT_N | TestPoint_Pad_D1.5mm | board_control |
| TP1009 | PUDC_34 | TestPoint_Pad_D1.5mm | board_control |
| TP1011 | ESC_PWR_REQ | TestPoint_Pad_D1.5mm | board_control |
| TP2001 | EN_5V0 | TestPoint_Pad_D1.5mm | bringup_en |
| TP2002 | EN_3V3 | TestPoint_Pad_D1.5mm | bringup_en |
| TP2003 | EN_1V8 | TestPoint_Pad_D1.5mm | bringup_en |
| TP3001 | CAN_H | TestPoint_Pad_D1.5mm | can_bus |
| TP3002 | CAN_L | TestPoint_Pad_D1.5mm | can_bus |
| TP6001 | +VESC_IN | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6002 | +VESC | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6003 | GND_MOTOR | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6004 | +5V_MOTOR_IO | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6005 | +VESC_F | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6006 | +VESC_MID | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6007 | +VESC_P | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6008 | ESC_PWR_EN | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6009 | PROT_IMON | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6010 | VSENSE_DIV | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6011 | ESC_BIAS | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP6012 | OE_BUF_N | TestPoint_Pad_D1.5mm | esc_power_and_control |
| TP9001 | SDIO_CMD | TestPoint_Pad_D1.5mm | microsd |
| TP9002 | SDIO_CLK | TestPoint_Pad_D1.5mm | microsd |
| TP10001 | +VBUS_IN | TestPoint_Pad_D1.5mm | pd_input |
| TP10002 | +VIN_PD | TestPoint_Pad_D1.5mm | pd_input |
| TP11001 | +5V | TestPoint_Pad_D1.5mm | power |
| TP11002 | +3V3 | TestPoint_Pad_D1.5mm | power |
| TP11003 | +1V8 | TestPoint_Pad_D1.5mm | power |
| TP13001 | +5V_SOM | TestPoint_Pad_D1.5mm | power_som |
| TP19001 | ZYNQ_PS_UART0_TXD | TestPoint_Pad_D1.5mm | uart_bridge |
| TP19002 | ZYNQ_PS_UART0_RXD | TestPoint_Pad_D1.5mm | uart_bridge |
| TP21001 | +VBAT_SW | TestPoint_Pad_D1.5mm | vbat_supply |
| TP21002 | +VPRE | TestPoint_Pad_D1.5mm | vbat_supply |
| TP21003 | +VIN | TestPoint_Pad_D1.5mm | vbat_supply |
| TP21004 | +VBAT_D | TestPoint_Pad_D1.5mm | vbat_supply |
| TP21005 | VBAT_SHDN | TestPoint_Pad_D1.5mm | vbat_supply |
| TP21006 | VBAT_KILL | TestPoint_Pad_D1.5mm | vbat_supply |
| TP22001 | +5V_FAN | TestPoint_Pad_D1.5mm | fan |
| U1001 | TCA9535PWR | TCA9535PWR | board_control |
| U2001 | SN74LVC1G08 | SOT-23-5 | bringup_en |
| U2002 | SN74LVC1G08 | SOT-23-5 | bringup_en |
| U2003 | SN74LVC1G08 | SOT-23-5 | bringup_en |
| U3001 | TCAN1042HGVDR | TCAN1042HGVDR | can_bus |
| U6001 | INA237AIDGSR | INA237AIDGSR | esc_power_and_control |
| U6004 | SY6280AAC | SY6280AAC | esc_power_and_control |
| U6005 | SN74LVC125ADR | SN74LVC125ADR | esc_power_and_control |
| U6006 | SN74LVC125ADR | SN74LVC125ADR | esc_power_and_control |
| U6007 | SN74LVC1G08 | SOT-23-5 | esc_power_and_control |
| U6008 | SN74LVC1G08 | SOT-23-5 | esc_power_and_control |
| U11002 | LM61460AANRJRR | LM61460AANRJRR | power |
| U11003 | AP2112K-1.8 | SOT-23-5 | power |
| U12002 | INA3221AIRGVR | INA3221AIRGVR | power_mon |
| U19001 | CP2102N-A02 | CP2102N-A02-GQFN24R | uart_bridge |
| U21003 | LM74700QDBVRQ1 | LM74700QDBVRQ1 | vbat_supply |
| U21004 | LM74700QDBVRQ1 | LM74700QDBVRQ1 | vbat_supply |
| U22001 | SY6280AAC | SY6280AAC | fan |

NOTES: diode polarity (D6003, D21002, D21003): cathode per silkscreen
NOTES: pin-1 orientation (26 parts, U/Q refs): dot per silkscreen

### Step 2 — Top-side SMD (paste + reflow)

![step 2](../renders/assembly/step_2_top_smd.png)

178 parts (178 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C6003 | 470u | RVT1H471M1213 | esc_power_and_control |
| C6004 | 470u | RVT1H471M1213 | esc_power_and_control |
| C6005 | 100n/100V | C_0603_1608Metric | esc_power_and_control |
| C6007 | 1u | C_0603_1608Metric | esc_power_and_control |
| C6008 | 1u/100V | C_1206_3216Metric | esc_power_and_control |
| C6011 | 100n/100V | C_0603_1608Metric | esc_power_and_control |
| C6012 | 100n | C_0402_1005Metric | esc_power_and_control |
| C7001 | 1n | C_1206_3225Metric | ethernet |
| C7002 | 1n | C_1206_3225Metric | ethernet |
| C7003 | 1n | C_1206_3225Metric | ethernet |
| C7004 | 1n | C_1206_3225Metric | ethernet |
| C7005 | 1n | C_1206_3225Metric | ethernet |
| C9001 | 100n | C_0402_1005Metric | microsd |
| C9002 | 100n | C_0402_1005Metric | microsd |
| C9004 | 100n | C_0402_1005Metric | microsd |
| C10001 | 100n | C_0603_1608Metric | pd_input |
| C10002 | 10u | C_1210_3225Metric | pd_input |
| C10003 | 47n | C_0603_1608Metric | pd_input |
| C11001 | 100n | C_0603_1608Metric | power |
| C11002 | 10u | C_1206_3216Metric | power |
| C11003 | 10u | C_1206_3216Metric | power |
| C11004 | 100n | C_0603_1608Metric | power |
| C11005 | 22u | C_0805_2012Metric | power |
| C11006 | 22u | C_0805_2012Metric | power |
| C11024 | 1u | C_0603_1608Metric | power |
| C11025 | 100n | C_0603_1608Metric | power |
| C11026 | 22u | C_0805_2012Metric | power |
| C11027 | 22p | C_0603_1608Metric | power |
| C11028 | 1u | C_0603_1608Metric | power |
| C12001 | 100n | C_0402_1005Metric | power_mon |
| C13014 | 100n | C_0603_1608Metric | power_som |
| C13015 | 10u | C_1206_3216Metric | power_som |
| C13016 | 10u | C_1206_3216Metric | power_som |
| C13017 | 100n | C_0603_1608Metric | power_som |
| C13018 | 22u | C_0805_2012Metric | power_som |
| C13019 | 22u | C_0805_2012Metric | power_som |
| C13021 | 22p | C_0603_1608Metric | power_som |
| C13022 | 1u | C_0603_1608Metric | power_som |
| C13023 | 1u | C_0603_1608Metric | power_som |
| C13025 | 100n | C_0603_1608Metric | power_som |
| C20001 | 10u | C_0603_1608Metric | usb_uart_connector |
| C21002 | 100n/100V | C_0603_1608Metric | vbat_supply |
| C21003 | 4u7/100V | C_1210_3225Metric | vbat_supply |
| C21004 | 4u7/100V | C_1210_3225Metric | vbat_supply |
| C21005 | 100n/100V | C_0603_1608Metric | vbat_supply |
| C21006 | 100n/100V | C_0603_1608Metric | vbat_supply |
| C21007 | 1u | C_0603_1608Metric | vbat_supply |
| C21008 | 1u | C_0603_1608Metric | vbat_supply |
| C21009 | 100n | C_0603_1608Metric | vbat_supply |
| C21010 | 22u | C_0805_2012Metric | vbat_supply |
| C21011 | 22u | C_0805_2012Metric | vbat_supply |
| C21012 | 22p | C_0603_1608Metric | vbat_supply |
| C21013 | 4u7/100V | C_1210_3225Metric | vbat_supply |
| C21014 | 470u | RVT1H471M1213 | vbat_supply |
| C21019 | 10n | C_0603_1608Metric | vbat_supply |
| C21020 | 100n | C_0603_1608Metric | vbat_supply |
| D1001 | green | LED_0201_0603Metric | board_control |
| D1002 | red | LED_0201_0603Metric | board_control |
| D3001 | NUP2105LT1G | NUP2105LT1G | can_bus |
| D3002 | green | LED_0201_0603Metric | can_bus |
| D6001 | SMBJ36A-13-F | SMBJ36A-13-F | esc_power_and_control |
| D6002 | SMBJ36A-13-F | SMBJ36A-13-F | esc_power_and_control |
| D6004 | red | LED_0201_0603Metric | esc_power_and_control |
| D6005 | SMBJ36A-13-F | SMBJ36A-13-F | esc_power_and_control |
| D6006 | SRV05-4 | SOT-23-6 | esc_power_and_control |
| D6007 | SRV05-4 | SOT-23-6 | esc_power_and_control |
| D6008 | SRV05-4 | SOT-23-6 | esc_power_and_control |
| D6009 | blue | LED_0603_1608Metric | esc_power_and_control |
| D9001 | green | LED_0201_0603Metric | microsd |
| D10001 | SMBJ22A | D_SMB | pd_input |
| D10002 | green | LED_0201_0603Metric | pd_input |
| D11001 | red | LED_0201_0603Metric | power |
| D11002 | red | LED_0201_0603Metric | power |
| D11003 | red | LED_0201_0603Metric | power |
| D12001 | green | LED_0201_0603Metric | power_mon |
| D13004 | red | LED_0201_0603Metric | power_som |
| D19001 | green | LED_0201_0603Metric | uart_bridge |
| D19002 | green | LED_0201_0603Metric | uart_bridge |
| D19003 | red | LED_0201_0603Metric | uart_bridge |
| D21001 | red | LED_0201_0603Metric | vbat_supply |
| D21004 | 1N4148WS | D_SOD-323 | vbat_supply |
| D22001 | green | LED_0201_0603Metric | fan |
| F6001 | 10A | 0458010.DR | esc_power_and_control |
| L11001 | 10uH | SWPA8040S100MT | power |
| L13003 | 10uH | SWPA8040S100MT | power_som |
| L21001 | 10uH | SWPA8040S100MT | vbat_supply |
| Q6001 | IPT007N06N | IPT007N06N | esc_power_and_control |
| R1002 | 4k7 | R_0402_1005Metric | board_control |
| R1006 | 1k | R_0402_1005Metric | board_control |
| R1009 | 100k | R_0402_1005Metric | board_control |
| R2003 | 100k | R_0402_1005Metric | bringup_en |
| R3003 | 1k | R_0402_1005Metric | can_bus |
| R4001 | 4k7 | R_0402_1005Metric | debug_boot |
| R4002 | 4k7 | R_0402_1005Metric | debug_boot |
| R4003 | 100R | R_0603_1608Metric | debug_boot |
| R4005 | 10k | R_0402_1005Metric | debug_boot |
| R6004 | 100R | R_0603_1608Metric | esc_power_and_control |
| R6008 | 2.49k | R_0603_1608Metric | esc_power_and_control |
| R6009 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6011 | 100k | R_0402_1005Metric | esc_power_and_control |
| R6012 | 100k | R_0603_1608Metric | esc_power_and_control |
| R6013 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6015 | 1M | R_0603_1608Metric | esc_power_and_control |
| R6016 | 22.6k | R_0603_1608Metric | esc_power_and_control |
| R6017 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6020 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6021 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6022 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6025 | 10k | R_0402_1005Metric | esc_power_and_control |
| R6026 | 10k | R_0402_1005Metric | esc_power_and_control |
| R7001 | 75R | R_0603_1608Metric | ethernet |
| R7002 | 75R | R_0603_1608Metric | ethernet |
| R7003 | 75R | R_0603_1608Metric | ethernet |
| R7004 | 75R | R_0603_1608Metric | ethernet |
| R9001 | 100k | R_0402_1005Metric | microsd |
| R9002 | 100k | R_0402_1005Metric | microsd |
| R9003 | 100k | R_0402_1005Metric | microsd |
| R9004 | 100k | R_0402_1005Metric | microsd |
| R9005 | 100k | R_0402_1005Metric | microsd |
| R9006 | 10k | R_0402_1005Metric | microsd |
| R9007 | 330R | R_0402_1005Metric | microsd |
| R10003 | 100k | R_0402_1005Metric | pd_input |
| R10004 | 5.49k | R_0603_1608Metric | pd_input |
| R10005 | 5.1k | R_0603_1608Metric | pd_input |
| R10006 | 100k | R_0402_1005Metric | pd_input |
| R11001 | 40.2k | R_0603_1608Metric | power |
| R11002 | 10k | R_0402_1005Metric | power |
| R11003 | 1k | R_0402_1005Metric | power |
| R11010 | 22k | R_0603_1608Metric | power |
| R11011 | 10R | R_0603_1608Metric | power |
| R11012 | 1k | R_0402_1005Metric | power |
| R12002 | 330R | R_0402_1005Metric | power_mon |
| R13014 | 47k5 | R_0603_1608Metric | power_som |
| R13015 | 13k | R_0603_1608Metric | power_som |
| R13017 | 10R | R_0603_1608Metric | power_som |
| R13018 | 22k | R_0603_1608Metric | power_som |
| R13019 | 1k | R_0402_1005Metric | power_som |
| R14001 | 330R | R_0402_1005Metric | rj45_connector |
| R19004 | 1k | R_0402_1005Metric | uart_bridge |
| R19005 | 330R | R_0402_1005Metric | uart_bridge |
| R19006 | 1k | R_0402_1005Metric | uart_bridge |
| R20001 | 5.1k | R_0603_1608Metric | usb_uart_connector |
| R20002 | 5.1k | R_0603_1608Metric | usb_uart_connector |
| R21002 | 100k | R_0402_1005Metric | vbat_supply |
| R21003 | 51k | R_0603_1608Metric | vbat_supply |
| R21004 | 5.49k | R_0603_1608Metric | vbat_supply |
| R21006 | 10R | R_0603_1608Metric | vbat_supply |
| R21007 | 22k | R_0603_1608Metric | vbat_supply |
| R21008 | 47k5 | R_0603_1608Metric | vbat_supply |
| R21009 | 6.8k | R_0603_1608Metric | vbat_supply |
| R21010 | 1k | R_0402_1005Metric | vbat_supply |
| R21013 | 100k | R_0402_1005Metric | vbat_supply |
| R21014 | 22k | R_0603_1608Metric | vbat_supply |
| R21015 | 100k | R_0402_1005Metric | vbat_supply |
| R21016 | 100k | R_0402_1005Metric | vbat_supply |
| R21018 | 10k | R_0402_1005Metric | vbat_supply |
| R21019 | 100k | R_0402_1005Metric | vbat_supply |
| RT6001 | 0.5mR | RLM25FEGMR50M | esc_power_and_control |
| SW1001 | DIP-4 | DSHP04TSGER | board_control |
| SW1002 | USER | TS-2030-2-C | board_control |
| SW3001 | DIP-4 | DSHP04TSGER | can_bus |
| SW4001 | DIP-4 | DSHP04TSGER | debug_boot |
| SW4002 | RESET | TS-2030-2-C | debug_boot |
| SW6001 | DIP-4 | DSHP04TSGER | esc_power_and_control |
| T7001 | HX5008NLT | HX5008NLT | ethernet |
| TP4001 | VBUS_OUT_EN | TestPoint_Pad_D1.5mm | debug_boot |
| U6002 | LM74930QRGERQ1 | LM74930QRGERQ1 | esc_power_and_control |
| U6003 | SN74HCT245PWR | SN74HCT245PWR | esc_power_and_control |
| U9001 | TXS02612RTWR | TXS02612RTWR | microsd |
| U9002 | TPD6E001RSER | TPD6E001RSER | microsd |
| U10001 | TPS26631PWPR | TPS26631PWPR | pd_input |
| U10002 | USBLC6-2SC6 | USBLC6-2SC6 | pd_input |
| U11001 | LM61460AANRJRR | LM61460AANRJRR | power |
| U12001 | INA3221AIRGVR | INA3221AIRGVR | power_mon |
| U13004 | LM61460AANRJRR | LM61460AANRJRR | power_som |
| U20001 | USBLC6-2SC6 | USBLC6-2SC6 | usb_uart_connector |
| U21001 | TPS26631PWPR | TPS26631PWPR | vbat_supply |
| U21002 | LM61460AANRJRR | LM61460AANRJRR | vbat_supply |

NOTES: diode polarity (26 parts, D refs): cathode per silkscreen
NOTES: pin-1 orientation (13 parts, U/Q refs): dot per silkscreen

### Step 3 — Through-hole (short-to-tall)

![step 3](../renders/assembly/step_3_tht.png)

No parts in this step on this board.

### Step 4 — Connectors + mechanical hardware

![step 4](../renders/assembly/step_4_connectors_mech.png)

20 parts (20 top / 0 bottom)

| ref | value | package | sheet | joint |
|---|---|---|---|---|
| H8001 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical | THT |
| H8002 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical | THT |
| H8003 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical | THT |
| H8004 | MountingHole_M3 | MountingHole_3.2mm_M3_Pad | mechanical | THT |
| J3001 | ZX-SH1.0-4PLT | ZX-SH1.0-4PLT | can_bus | SMD |
| J3002 | ZX-SH1.0-4PLT | ZX-SH1.0-4PLT | can_bus | SMD |
| J4001 | 878311420 | 878311420 | debug_boot | THT |
| J4002 | HX_JN1.27-2x5 | HX_JN1.27-2x5_TP_H4.9 | debug_boot | SMD |
| J6001 | XT60PW-M | XT60PW-M | esc_power_and_control | THT |
| J6002 | XT60PW-F | XT60PW-F | esc_power_and_control | THT |
| J6003 | HX PZ2.54-3x8P ZZ | HX_PZ2.54-3x8P_ZZ | esc_power_and_control | THT |
| J6004 | ZX-SH1.0-4PLT | ZX-SH1.0-4PLT | esc_power_and_control | SMD |
| J9001 | TF-01A | TF-01A | microsd | SMD |
| J10001 | TYPE-C-31-M-12 | TYPE-C-31-M-12 | pd_input | SMD |
| J14001 | KH-5224-8P8C-D | KH-5224-8P8C-D | rj45_connector | THT |
| J16001 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j1 | SMD |
| J17002 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j2 | SMD |
| J18003 | DF40C-100DP-0.4V(51) | HRS_DF40C-100DP-0.4V_51_ | som_j3 | SMD |
| J20001 | TYPE-C-31-M-12 | TYPE-C-31-M-12 | usb_uart_connector | SMD |
| J22001 | ZX-SH1.0-4PLT | ZX-SH1.0-4PLT | fan | SMD |

NOTES: J3001 ZX-SH1.0-4PLT: mates from above
NOTES: J3002 ZX-SH1.0-4PLT: mates from above
NOTES: J6001 XT60PW-M: mating face toward the S board edge
NOTES: J6002 XT60PW-F: mating face toward the S board edge
NOTES: J6004 ZX-SH1.0-4PLT: mates from above
NOTES: J9001 TF-01A (microSD): mating face toward the W board edge
NOTES: J10001 TYPE-C-31-M-12 (PWR): mating face toward the N board edge
NOTES: J14001 KH-5224-8P8C-D (ETH): mates from above
NOTES: J20001 TYPE-C-31-M-12 (UART): mating face toward the S board edge
NOTES: J22001 ZX-SH1.0-4PLT: mates from above
NOTES: XT60 pair: J6001 () / J6002 () — IN/OUT per silkscreen label
NOTES: J16001, J17002, J18003: DF40C SoM receptacles — the SoM module mates onto them (bring-up section, mate phase)

