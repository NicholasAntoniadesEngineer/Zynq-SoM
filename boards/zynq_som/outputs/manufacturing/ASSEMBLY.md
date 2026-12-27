# Assembly order — zynq_som

Board 50 x 42 mm. 301 placed parts (126 top / 175 bottom); 3 fiducials are bare-copper marks, excluded from every phase and step.
Section A is the staged hand-assembly + bring-up order; section B is the PCBA process order. Every part appears in exactly one phase and exactly one step.

## A. Incremental bring-up order

| phase | section | parts | checkpoint |
|---|---|---|---|
| 1 | som_j1 | 1 | — |
| 2 | som_j2 | 1 | — |
| 3 | som_j3 | 1 | — |
| 4 | us_power_buck_1v8 | 10 | — |
| 5 | us_gtr_clkgen | 6 | — |
| 6 | us_pl_banks_hp | 12 | — |
| 7 | us_power_buck_1v2 | 12 | — |
| 8 | us_qspi_boot | 5 | — |
| 9 | us_ddr4_term | 19 | — |
| 10 | us_jtag_uart_shifters | 7 | — |
| 11 | us_pl_banks_hd | 14 | — |
| 12 | us_power_core_0v85 | 14 | — |
| 13 | us_shifters_ctrl | 17 | — |
| 14 | us_shifters_i2c_spi | 11 | — |
| 15 | us_stm32_sc | 17 | — |
| 16 | us_ddr4_ctrl | 12 | — |
| 17 | us_ddr4_hi | 25 | — |
| 18 | us_ddr4_lo | 8 | — |
| 19 | us_emmc | 10 | — |
| 20 | us_eth_phy | 21 | — |
| 21 | us_gtr_bank505 | 19 | — |
| 22 | us_imu | 3 | — |
| 23 | us_pl_core_pwr | 11 | — |
| 24 | us_power_por | 11 | — |
| 25 | us_usb_phy | 16 | — |
| 26 | us_zynq_ps_mio | 1 | — |
| 27 | us_zynq_ps_pwr | 17 | — |

### Phase 1 — som_j1

![phase 1](../renders/assembly/phase_01_som_j1.png)

1 parts (0 top / 1 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| J25001 | DF40C-100DS-0.4V(51) | HRS_DF40C-100DS-0.4V_51_ | som_j1 |

### Phase 2 — som_j2

![phase 2](../renders/assembly/phase_02_som_j2.png)

1 parts (0 top / 1 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| J26002 | DF40C-100DS-0.4V(51) | HRS_DF40C-100DS-0.4V_51_ | som_j2 |

### Phase 3 — som_j3

![phase 3](../renders/assembly/phase_03_som_j3.png)

1 parts (0 top / 1 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| J27003 | DF40C-100DS-0.4V(51) | HRS_DF40C-100DS-0.4V_51_ | som_j3 |

### Phase 4 — us_power_buck_1v8

![phase 4](../renders/assembly/phase_04_us_power_buck_1v8.png)

10 parts (9 top / 1 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C3001 | 4.7u | C_0402_1005Metric | us_power_buck_1v8 |
| C3002 | 100n | C_0201_0603Metric | us_power_buck_1v8 |
| C3003 | 22u | C_0603_1608Metric | us_power_buck_1v8 |
| C3005 | 100n | C_0201_0603Metric | us_power_buck_1v8 |
| C3006 | 16p | C_0402_1005Metric | us_power_buck_1v8 |
| L3001 | 0.47uH | L_Changjiang_FNR252012S | us_power_buck_1v8 |
| R3001 | 20k | R_0402_1005Metric | us_power_buck_1v8 |
| R3002 | 10k | R_0402_1005Metric | us_power_buck_1v8 |
| R3003 | 10k | R_0402_1005Metric | us_power_buck_1v8 |
| U3001 | TPS62826DMQR | TPS62826DMQR | us_power_buck_1v8 |

### Phase 5 — us_gtr_clkgen

![phase 5](../renders/assembly/phase_05_us_gtr_clkgen.png)

6 parts (6 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C15001 | 16p | C_0402_1005Metric | us_gtr_clkgen |
| C15002 | 16p | C_0402_1005Metric | us_gtr_clkgen |
| C15003 | 100n | C_0201_0603Metric | us_gtr_clkgen |
| C15007 | 2.2u | C_0402_1005Metric | us_gtr_clkgen |
| U15001 | CDCI6214RGER | CDCI6214RGER | us_gtr_clkgen |
| Y15001 | 25MHz | Crystal_SMD_2016-4Pin_2.0x1.6mm | us_gtr_clkgen |

### Phase 6 — us_pl_banks_hp

![phase 6](../renders/assembly/phase_06_us_pl_banks_hp.png)

12 parts (9 top / 3 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C23001 | 2.2u | C_0402_1005Metric | us_pl_banks_hp |
| C23003 | 4.7u | C_0402_1005Metric | us_pl_banks_hp |
| C23004 | 100n | C_0201_0603Metric | us_pl_banks_hp |
| C23007 | 4.7u | C_0402_1005Metric | us_pl_banks_hp |
| C23008 | 100n | C_0201_0603Metric | us_pl_banks_hp |
| R23001 | 240R | R_0402_1005Metric | us_pl_banks_hp |
| R23002 | 240R | R_0402_1005Metric | us_pl_banks_hp |
| R23003 | 240R | R_0402_1005Metric | us_pl_banks_hp |
| R23004 | 100k | R_0402_1005Metric | us_pl_banks_hp |
| R23005 | 100k | R_0402_1005Metric | us_pl_banks_hp |
| U23002 | TPS22918DBVR | TPS22918DBVR | us_pl_banks_hp |
| U23003 | TPS22918DBVR | TPS22918DBVR | us_pl_banks_hp |

### Phase 7 — us_power_buck_1v2

![phase 7](../renders/assembly/phase_07_us_power_buck_1v2.png)

12 parts (1 top / 11 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C4001 | 100n | C_0201_0603Metric | us_power_buck_1v2 |
| C4002 | 22u | C_0603_1608Metric | us_power_buck_1v2 |
| C4003 | 100n | C_0201_0603Metric | us_power_buck_1v2 |
| C4004 | 16p | C_0402_1005Metric | us_power_buck_1v2 |
| C4005 | 4.7u | C_0402_1005Metric | us_power_buck_1v2 |
| C4006 | 100n | C_0201_0603Metric | us_power_buck_1v2 |
| L4001 | 0.47uH | L_Changjiang_FNR252012S | us_power_buck_1v2 |
| R4001 | 10k | R_0402_1005Metric | us_power_buck_1v2 |
| R4002 | 10k | R_0402_1005Metric | us_power_buck_1v2 |
| R4003 | 10k | R_0402_1005Metric | us_power_buck_1v2 |
| U4001 | TPS62826DMQR | TPS62826DMQR | us_power_buck_1v2 |
| U4002 | TPS7A2012PDBVR | TPS7A2012PDBVR | us_power_buck_1v2 |

### Phase 8 — us_qspi_boot

![phase 8](../renders/assembly/phase_08_us_qspi_boot.png)

5 parts (0 top / 5 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C14001 | 2.2u | C_0402_1005Metric | us_qspi_boot |
| C14002 | 100n | C_0201_0603Metric | us_qspi_boot |
| R14001 | 10k | R_0402_1005Metric | us_qspi_boot |
| R14004 | 22R | R_0402_1005Metric | us_qspi_boot |
| U14001 | W25Q256JWEIQ | W25Q256JWEIQ | us_qspi_boot |

### Phase 9 — us_ddr4_term

![phase 9](../renders/assembly/phase_09_us_ddr4_term.png)

19 parts (1 top / 18 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C12002 | 100n | C_0201_0603Metric | us_ddr4_term |
| C12004 | 100n | C_0201_0603Metric | us_ddr4_term |
| C12006 | 2.2u | C_0402_1005Metric | us_ddr4_term |
| C12007 | 4.7u | C_0402_1005Metric | us_ddr4_term |
| R12001 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12002 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12003 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12004 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12005 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12006 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12007 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12008 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12009 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12010 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12011 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12012 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12013 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12014 | 39R | R_0402_1005Metric | us_ddr4_term |
| U12001 | TLV75725PDYDR | TLV75725PDYDR | us_ddr4_term |

### Phase 10 — us_jtag_uart_shifters

![phase 10](../renders/assembly/phase_10_us_jtag_uart_shifters.png)

7 parts (4 top / 3 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C7001 | 100n | C_0201_0603Metric | us_jtag_uart_shifters |
| C7002 | 100n | C_0201_0603Metric | us_jtag_uart_shifters |
| R7001 | 10k | R_0402_1005Metric | us_jtag_uart_shifters |
| R7002 | 4k7 | R_0402_1005Metric | us_jtag_uart_shifters |
| R7005 | 10k | R_0402_1005Metric | us_jtag_uart_shifters |
| U7001 | TXU0304RUTR | TXU0304RUTR | us_jtag_uart_shifters |
| U7002 | TXU0202DCUR | TXU0202DCUR | us_jtag_uart_shifters |

### Phase 11 — us_pl_banks_hd

![phase 11](../renders/assembly/phase_11_us_pl_banks_hd.png)

14 parts (0 top / 14 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C22001 | 4.7u | C_0402_1005Metric | us_pl_banks_hd |
| C22003 | 100n | C_0201_0603Metric | us_pl_banks_hd |
| C22004 | 4.7u | C_0402_1005Metric | us_pl_banks_hd |
| C22006 | 100n | C_0201_0603Metric | us_pl_banks_hd |
| C22009 | 4.7u | C_0402_1005Metric | us_pl_banks_hd |
| C22010 | 100n | C_0201_0603Metric | us_pl_banks_hd |
| C22011 | 22u | C_0603_1608Metric | us_pl_banks_hd |
| C22012 | 100n | C_0201_0603Metric | us_pl_banks_hd |
| C22013 | 16p | C_0402_1005Metric | us_pl_banks_hd |
| L22001 | 0.47uH | L_Changjiang_FNR252012S | us_pl_banks_hd |
| R22001 | 100k | R_0402_1005Metric | us_pl_banks_hd |
| R22002 | 22k | R_0402_1005Metric | us_pl_banks_hd |
| R22003 | 10k | R_0402_1005Metric | us_pl_banks_hd |
| U22002 | TPS62826DMQR | TPS62826DMQR | us_pl_banks_hd |

### Phase 12 — us_power_core_0v85

![phase 12](../renders/assembly/phase_12_us_power_core_0v85.png)

14 parts (12 top / 2 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C2001 | 22u | C_0603_1608Metric | us_power_core_0v85 |
| C2003 | 100n | C_0201_0603Metric | us_power_core_0v85 |
| C2004 | 22u | C_0603_1608Metric | us_power_core_0v85 |
| C2007 | 100n | C_0201_0603Metric | us_power_core_0v85 |
| C2008 | 100p | C_0603_1608Metric | us_power_core_0v85 |
| L2001 | 0.47uH | L_Changjiang_FNR252012S | us_power_core_0v85 |
| R2001 | 10k | R_0402_1005Metric | us_power_core_0v85 |
| R2002 | 24k | R_0402_1005Metric | us_power_core_0v85 |
| R2003 | 100k | R_0402_1005Metric | us_power_core_0v85 |
| R2004 | 100k | R_0402_1005Metric | us_power_core_0v85 |
| R2005 | 100k | R_0402_1005Metric | us_power_core_0v85 |
| R2006 | 10k | R_0402_1005Metric | us_power_core_0v85 |
| R2007 | 10k | R_0402_1005Metric | us_power_core_0v85 |
| U2001 | MP2147GD-Z | MP2147GD-Z | us_power_core_0v85 |

### Phase 13 — us_shifters_ctrl

![phase 13](../renders/assembly/phase_13_us_shifters_ctrl.png)

17 parts (10 top / 7 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C21001 | 100n | C_0201_0603Metric | us_shifters_ctrl |
| C21002 | 100n | C_0201_0603Metric | us_shifters_ctrl |
| C21005 | 100n | C_0201_0603Metric | us_shifters_ctrl |
| C21006 | 100n | C_0201_0603Metric | us_shifters_ctrl |
| C21007 | 100n | C_0201_0603Metric | us_shifters_ctrl |
| C21008 | 100n | C_0201_0603Metric | us_shifters_ctrl |
| R21001 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21003 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21004 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21005 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21006 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21007 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21008 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21009 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21010 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| U21001 | TXU0304RUTR | TXU0304RUTR | us_shifters_ctrl |
| U21002 | TXU0304RUTR | TXU0304RUTR | us_shifters_ctrl |

### Phase 14 — us_shifters_i2c_spi

![phase 14](../renders/assembly/phase_14_us_shifters_i2c_spi.png)

11 parts (11 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C6001 | 100n | C_0201_0603Metric | us_shifters_i2c_spi |
| C6002 | 100n | C_0201_0603Metric | us_shifters_i2c_spi |
| C6004 | 100n | C_0201_0603Metric | us_shifters_i2c_spi |
| R6001 | 100k | R_0402_1005Metric | us_shifters_i2c_spi |
| R6002 | 4k7 | R_0402_1005Metric | us_shifters_i2c_spi |
| R6003 | 4k7 | R_0402_1005Metric | us_shifters_i2c_spi |
| R6004 | 4k7 | R_0402_1005Metric | us_shifters_i2c_spi |
| R6005 | 4k7 | R_0402_1005Metric | us_shifters_i2c_spi |
| R6006 | 10k | R_0402_1005Metric | us_shifters_i2c_spi |
| U6001 | PCA9306DCUR | PCA9306DCUR | us_shifters_i2c_spi |
| U6002 | TXU0304RUTR | TXU0304RUTR | us_shifters_i2c_spi |

### Phase 15 — us_stm32_sc

![phase 15](../renders/assembly/phase_15_us_stm32_sc.png)

17 parts (5 top / 12 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C19001 | 4.7u | C_0402_1005Metric | us_stm32_sc |
| C19002 | 100n | C_0201_0603Metric | us_stm32_sc |
| C19004 | 100n | C_0201_0603Metric | us_stm32_sc |
| C19005 | 100n | C_0201_0603Metric | us_stm32_sc |
| C19006 | 100n | C_0201_0603Metric | us_stm32_sc |
| C19009 | 100n | C_0201_0603Metric | us_stm32_sc |
| R19001 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19002 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19003 | 4k7 | R_0402_1005Metric | us_stm32_sc |
| R19004 | 4k7 | R_0402_1005Metric | us_stm32_sc |
| R19009 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19010 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19011 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19012 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19013 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19014 | 10k | R_0402_1005Metric | us_stm32_sc |
| U19001 | STM32G431CBU6 | STM32G431CBU6 | us_stm32_sc |

### Phase 16 — us_ddr4_ctrl

![phase 16](../renders/assembly/phase_16_us_ddr4_ctrl.png)

12 parts (4 top / 8 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C9001 | 4.7u | C_0402_1005Metric | us_ddr4_ctrl |
| C9003 | 100n | C_0201_0603Metric | us_ddr4_ctrl |
| C9005 | 100n | C_0201_0603Metric | us_ddr4_ctrl |
| C9006 | 100n | C_0201_0603Metric | us_ddr4_ctrl |
| C9008 | 100n | C_0201_0603Metric | us_ddr4_ctrl |
| C9009 | 22u | C_0603_1608Metric | us_ddr4_ctrl |
| C9010 | 100n | C_0201_0603Metric | us_ddr4_ctrl |
| R9001 | 240R | R_0402_1005Metric | us_ddr4_ctrl |
| R9002 | 10k | R_0402_1005Metric | us_ddr4_ctrl |
| R9003 | 10k | R_0402_1005Metric | us_ddr4_ctrl |
| R9004 | 10k | R_0402_1005Metric | us_ddr4_ctrl |
| U9002 | TPS51200DRCR | TPS51200DRCR | us_ddr4_ctrl |

### Phase 17 — us_ddr4_hi

![phase 17](../renders/assembly/phase_17_us_ddr4_hi.png)

25 parts (0 top / 25 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C11001 | 4.7u | C_0402_1005Metric | us_ddr4_hi |
| C11003 | 100n | C_0201_0603Metric | us_ddr4_hi |
| C11004 | 100n | C_0201_0603Metric | us_ddr4_hi |
| C11009 | 2.2u | C_0402_1005Metric | us_ddr4_hi |
| C11010 | 100n | C_0201_0603Metric | us_ddr4_hi |
| C11012 | 100n | C_0201_0603Metric | us_ddr4_hi |
| C11013 | 100n | C_0201_0603Metric | us_ddr4_hi |
| C11014 | 10n | C_0603_1608Metric | us_ddr4_hi |
| C11015 | 100n | C_0201_0603Metric | us_ddr4_hi |
| R11001 | 240R | R_0402_1005Metric | us_ddr4_hi |
| R11002 | 4k7 | R_0402_1005Metric | us_ddr4_hi |
| R11003 | 1k | R_0402_1005Metric | us_ddr4_hi |
| R11004 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11005 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11006 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11007 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11008 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11009 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11010 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11011 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11012 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11013 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11014 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11015 | 39R | R_0402_1005Metric | us_ddr4_hi |
| U11001 | MT40A512M16LY-062E:E | MT40A512M16LY-062E_E | us_ddr4_hi |

### Phase 18 — us_ddr4_lo

![phase 18](../renders/assembly/phase_18_us_ddr4_lo.png)

8 parts (8 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C10001 | 4.7u | C_0402_1005Metric | us_ddr4_lo |
| C10003 | 100n | C_0201_0603Metric | us_ddr4_lo |
| C10004 | 100n | C_0201_0603Metric | us_ddr4_lo |
| C10009 | 2.2u | C_0402_1005Metric | us_ddr4_lo |
| C10010 | 100n | C_0201_0603Metric | us_ddr4_lo |
| C10012 | 100n | C_0201_0603Metric | us_ddr4_lo |
| R10001 | 240R | R_0402_1005Metric | us_ddr4_lo |
| U10001 | MT40A512M16LY-062E:E | MT40A512M16LY-062E_E | us_ddr4_lo |

### Phase 19 — us_emmc

![phase 19](../renders/assembly/phase_19_us_emmc.png)

10 parts (0 top / 10 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C13001 | 2.2u | C_0402_1005Metric | us_emmc |
| C13002 | 100n | C_0201_0603Metric | us_emmc |
| C13003 | 4.7u | C_0402_1005Metric | us_emmc |
| C13005 | 100n | C_0201_0603Metric | us_emmc |
| C13007 | 4.7u | C_0402_1005Metric | us_emmc |
| C13009 | 100n | C_0201_0603Metric | us_emmc |
| R13001 | 10k | R_0402_1005Metric | us_emmc |
| R13009 | 10k | R_0402_1005Metric | us_emmc |
| R13011 | 10k | R_0402_1005Metric | us_emmc |
| U13001 | KLM8G1GETF-B041 | KLM8G1GETF-B041 | us_emmc |

### Phase 20 — us_eth_phy

![phase 20](../renders/assembly/phase_20_us_eth_phy.png)

21 parts (15 top / 6 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C17001 | 4.7u | C_0402_1005Metric | us_eth_phy |
| C17002 | 100n | C_0201_0603Metric | us_eth_phy |
| C17007 | 100n | C_0201_0603Metric | us_eth_phy |
| C17008 | 4.7u | C_0402_1005Metric | us_eth_phy |
| C17009 | 100n | C_0201_0603Metric | us_eth_phy |
| C17013 | 100n | C_0201_0603Metric | us_eth_phy |
| C17014 | 16p | C_0402_1005Metric | us_eth_phy |
| C17015 | 16p | C_0402_1005Metric | us_eth_phy |
| L17001 | 2.2uH | L_Wuerth_PMCI-201210 | us_eth_phy |
| R17002 | 2.49k | R_0402_1005Metric | us_eth_phy |
| R17003 | 1.5k | R_0402_1005Metric | us_eth_phy |
| R17004 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17005 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17006 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17007 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17008 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17009 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17010 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17011 | 4k7 | R_0402_1005Metric | us_eth_phy |
| U17001 | RTL8211FI-CG | RTL8211FI-CG | us_eth_phy |
| Y17001 | 25MHz | Crystal_SMD_2016-4Pin_2.0x1.6mm | us_eth_phy |

### Phase 21 — us_gtr_bank505

![phase 21](../renders/assembly/phase_21_us_gtr_bank505.png)

19 parts (2 top / 17 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C16001 | 4.7u | C_0402_1005Metric | us_gtr_bank505 |
| C16002 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16004 | 4.7u | C_0402_1005Metric | us_gtr_bank505 |
| C16005 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16007 | 2.2u | C_0402_1005Metric | us_gtr_bank505 |
| C16010 | 2.2u | C_0402_1005Metric | us_gtr_bank505 |
| C16011 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16012 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16013 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16014 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16015 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16016 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16017 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16018 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| R16001 | 499R | R_0402_1005Metric | us_gtr_bank505 |
| R16006 | 12k | R_0402_1005Metric | us_gtr_bank505 |
| R16007 | 22k | R_0402_1005Metric | us_gtr_bank505 |
| U16003 | TLV75718PDYDR | TLV75718PDYDR | us_gtr_bank505 |
| U16004 | TPS74501PDRVR | TPS74501PDRVR | us_gtr_bank505 |

### Phase 22 — us_imu

![phase 22](../renders/assembly/phase_22_us_imu.png)

3 parts (0 top / 3 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C20001 | 100n | C_0201_0603Metric | us_imu |
| C20002 | 100n | C_0201_0603Metric | us_imu |
| U20001 | BMI323 | BMI323 | us_imu |

### Phase 23 — us_pl_core_pwr

![phase 23](../renders/assembly/phase_23_us_pl_core_pwr.png)

11 parts (6 top / 5 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C24001 | 22u | C_0603_1608Metric | us_pl_core_pwr |
| C24003 | 4.7u | C_0402_1005Metric | us_pl_core_pwr |
| C24004 | 4.7u | C_0402_1005Metric | us_pl_core_pwr |
| C24010 | 4.7u | C_0402_1005Metric | us_pl_core_pwr |
| C24011 | 100n | C_0201_0603Metric | us_pl_core_pwr |
| C24012 | 100n | C_0201_0603Metric | us_pl_core_pwr |
| C24014 | 4.7u | C_0402_1005Metric | us_pl_core_pwr |
| C24016 | 100n | C_0201_0603Metric | us_pl_core_pwr |
| C24025 | 100n | C_0201_0603Metric | us_pl_core_pwr |
| R24001 | 100k | R_0402_1005Metric | us_pl_core_pwr |
| U24003 | TPS7A2033PDBVR | TPS7A2033PDBVR | us_pl_core_pwr |

### Phase 24 — us_power_por

![phase 24](../renders/assembly/phase_24_us_power_por.png)

11 parts (8 top / 3 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C1001 | 100n | C_0201_0603Metric | us_power_por |
| C1002 | 100n | C_0201_0603Metric | us_power_por |
| R1001 | 27k | R_0402_1005Metric | us_power_por |
| R1002 | 4k7 | R_0402_1005Metric | us_power_por |
| R1003 | 4k7 | R_0402_1005Metric | us_power_por |
| R1004 | 10k | R_0402_1005Metric | us_power_por |
| R1005 | 10k | R_0402_1005Metric | us_power_por |
| TP1001 | PS_POR_B | TestPoint_Pad_D1.0mm | us_power_por |
| TP1002 | GND | TestPoint_Pad_D1.0mm | us_power_por |
| TP1005 | +3V3_SC_EXT | TestPoint_Pad_D1.0mm | us_power_por |
| U1001 | TPS3808G01DBVR | TPS3808G01DBVR | us_power_por |

### Phase 25 — us_usb_phy

![phase 25](../renders/assembly/phase_25_us_usb_phy.png)

16 parts (11 top / 5 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C18001 | 100n | C_0201_0603Metric | us_usb_phy |
| C18002 | 1u | C_0402_1005Metric | us_usb_phy |
| C18003 | 100n | C_0201_0603Metric | us_usb_phy |
| C18004 | 2.2u | C_0402_1005Metric | us_usb_phy |
| C18005 | 100n | C_0201_0603Metric | us_usb_phy |
| C18006 | 2.2u | C_0402_1005Metric | us_usb_phy |
| C18007 | 100n | C_0201_0603Metric | us_usb_phy |
| C18008 | 100n | C_0201_0603Metric | us_usb_phy |
| C18009 | 12p | C_0402_1005Metric | us_usb_phy |
| C18010 | 12p | C_0402_1005Metric | us_usb_phy |
| R18001 | 1k | R_0402_1005Metric | us_usb_phy |
| R18002 | 8.06k | R_0402_1005Metric | us_usb_phy |
| R18003 | 10k | R_0402_1005Metric | us_usb_phy |
| R18004 | 10k | R_0402_1005Metric | us_usb_phy |
| U18001 | USB3320C-EZK-TR | USB3320C-EZK-TR | us_usb_phy |
| Y18001 | 24MHz | X201624MOB4SI | us_usb_phy |

### Phase 26 — us_zynq_ps_mio

![phase 26](../renders/assembly/phase_26_us_zynq_ps_mio.png)

1 parts (1 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| U5001 | XCZU2CG-1SFVC784E | XCZU2CG-1SFVC784E | us_zynq_ps_mio |

### Phase 27 — us_zynq_ps_pwr

![phase 27](../renders/assembly/phase_27_us_zynq_ps_pwr.png)

17 parts (3 top / 14 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C8001 | 4.7u | C_0402_1005Metric | us_zynq_ps_pwr |
| C8007 | 100n | C_0201_0603Metric | us_zynq_ps_pwr |
| C8010 | 100n | C_0201_0603Metric | us_zynq_ps_pwr |
| C8013 | 100n | C_0201_0603Metric | us_zynq_ps_pwr |
| R8001 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8002 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8003 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8004 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8005 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8006 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8007 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8008 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8009 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8010 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8012 | 22R | R_0402_1005Metric | us_zynq_ps_pwr |
| R8013 | 10k | R_0402_1005Metric | us_zynq_ps_pwr |
| Y8001 | 33.3333MHz | X1G0041710120 | us_zynq_ps_pwr |

## B. Production process order

### Step 1 — Bottom-side SMD (paste + reflow)

![step 1](../renders/assembly/step_1_bottom_smd.png)

172 parts (0 top / 172 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C4001 | 100n | C_0201_0603Metric | us_power_buck_1v2 |
| C4002 | 22u | C_0603_1608Metric | us_power_buck_1v2 |
| C4003 | 100n | C_0201_0603Metric | us_power_buck_1v2 |
| C4004 | 16p | C_0402_1005Metric | us_power_buck_1v2 |
| C4005 | 4.7u | C_0402_1005Metric | us_power_buck_1v2 |
| C4006 | 100n | C_0201_0603Metric | us_power_buck_1v2 |
| C8001 | 4.7u | C_0402_1005Metric | us_zynq_ps_pwr |
| C8007 | 100n | C_0201_0603Metric | us_zynq_ps_pwr |
| C8010 | 100n | C_0201_0603Metric | us_zynq_ps_pwr |
| C8013 | 100n | C_0201_0603Metric | us_zynq_ps_pwr |
| C9001 | 4.7u | C_0402_1005Metric | us_ddr4_ctrl |
| C9003 | 100n | C_0201_0603Metric | us_ddr4_ctrl |
| C9008 | 100n | C_0201_0603Metric | us_ddr4_ctrl |
| C9009 | 22u | C_0603_1608Metric | us_ddr4_ctrl |
| C9010 | 100n | C_0201_0603Metric | us_ddr4_ctrl |
| C11001 | 4.7u | C_0402_1005Metric | us_ddr4_hi |
| C11003 | 100n | C_0201_0603Metric | us_ddr4_hi |
| C11004 | 100n | C_0201_0603Metric | us_ddr4_hi |
| C11009 | 2.2u | C_0402_1005Metric | us_ddr4_hi |
| C11010 | 100n | C_0201_0603Metric | us_ddr4_hi |
| C11012 | 100n | C_0201_0603Metric | us_ddr4_hi |
| C11013 | 100n | C_0201_0603Metric | us_ddr4_hi |
| C11014 | 10n | C_0603_1608Metric | us_ddr4_hi |
| C11015 | 100n | C_0201_0603Metric | us_ddr4_hi |
| C12002 | 100n | C_0201_0603Metric | us_ddr4_term |
| C12004 | 100n | C_0201_0603Metric | us_ddr4_term |
| C12007 | 4.7u | C_0402_1005Metric | us_ddr4_term |
| C13001 | 2.2u | C_0402_1005Metric | us_emmc |
| C13002 | 100n | C_0201_0603Metric | us_emmc |
| C13003 | 4.7u | C_0402_1005Metric | us_emmc |
| C13005 | 100n | C_0201_0603Metric | us_emmc |
| C13007 | 4.7u | C_0402_1005Metric | us_emmc |
| C13009 | 100n | C_0201_0603Metric | us_emmc |
| C14001 | 2.2u | C_0402_1005Metric | us_qspi_boot |
| C14002 | 100n | C_0201_0603Metric | us_qspi_boot |
| C16001 | 4.7u | C_0402_1005Metric | us_gtr_bank505 |
| C16002 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16004 | 4.7u | C_0402_1005Metric | us_gtr_bank505 |
| C16005 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16007 | 2.2u | C_0402_1005Metric | us_gtr_bank505 |
| C16010 | 2.2u | C_0402_1005Metric | us_gtr_bank505 |
| C16011 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16012 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16014 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16015 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16016 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16018 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C17013 | 100n | C_0201_0603Metric | us_eth_phy |
| C18001 | 100n | C_0201_0603Metric | us_usb_phy |
| C18002 | 1u | C_0402_1005Metric | us_usb_phy |
| C18004 | 2.2u | C_0402_1005Metric | us_usb_phy |
| C18005 | 100n | C_0201_0603Metric | us_usb_phy |
| C18007 | 100n | C_0201_0603Metric | us_usb_phy |
| C19001 | 4.7u | C_0402_1005Metric | us_stm32_sc |
| C19002 | 100n | C_0201_0603Metric | us_stm32_sc |
| C19004 | 100n | C_0201_0603Metric | us_stm32_sc |
| C19005 | 100n | C_0201_0603Metric | us_stm32_sc |
| C19009 | 100n | C_0201_0603Metric | us_stm32_sc |
| C20001 | 100n | C_0201_0603Metric | us_imu |
| C20002 | 100n | C_0201_0603Metric | us_imu |
| C21006 | 100n | C_0201_0603Metric | us_shifters_ctrl |
| C21007 | 100n | C_0201_0603Metric | us_shifters_ctrl |
| C22001 | 4.7u | C_0402_1005Metric | us_pl_banks_hd |
| C22003 | 100n | C_0201_0603Metric | us_pl_banks_hd |
| C22004 | 4.7u | C_0402_1005Metric | us_pl_banks_hd |
| C22006 | 100n | C_0201_0603Metric | us_pl_banks_hd |
| C22009 | 4.7u | C_0402_1005Metric | us_pl_banks_hd |
| C22010 | 100n | C_0201_0603Metric | us_pl_banks_hd |
| C22011 | 22u | C_0603_1608Metric | us_pl_banks_hd |
| C22012 | 100n | C_0201_0603Metric | us_pl_banks_hd |
| C22013 | 16p | C_0402_1005Metric | us_pl_banks_hd |
| C24004 | 4.7u | C_0402_1005Metric | us_pl_core_pwr |
| C24011 | 100n | C_0201_0603Metric | us_pl_core_pwr |
| C24012 | 100n | C_0201_0603Metric | us_pl_core_pwr |
| C24014 | 4.7u | C_0402_1005Metric | us_pl_core_pwr |
| C24016 | 100n | C_0201_0603Metric | us_pl_core_pwr |
| L4001 | 0.47uH | L_Changjiang_FNR252012S | us_power_buck_1v2 |
| L22001 | 0.47uH | L_Changjiang_FNR252012S | us_pl_banks_hd |
| R1003 | 4k7 | R_0402_1005Metric | us_power_por |
| R1004 | 10k | R_0402_1005Metric | us_power_por |
| R1005 | 10k | R_0402_1005Metric | us_power_por |
| R2005 | 100k | R_0402_1005Metric | us_power_core_0v85 |
| R2006 | 10k | R_0402_1005Metric | us_power_core_0v85 |
| R3003 | 10k | R_0402_1005Metric | us_power_buck_1v8 |
| R4001 | 10k | R_0402_1005Metric | us_power_buck_1v2 |
| R4002 | 10k | R_0402_1005Metric | us_power_buck_1v2 |
| R7002 | 4k7 | R_0402_1005Metric | us_jtag_uart_shifters |
| R7005 | 10k | R_0402_1005Metric | us_jtag_uart_shifters |
| R8001 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8003 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8004 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8005 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8006 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8007 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8008 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8009 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8013 | 10k | R_0402_1005Metric | us_zynq_ps_pwr |
| R9001 | 240R | R_0402_1005Metric | us_ddr4_ctrl |
| R9004 | 10k | R_0402_1005Metric | us_ddr4_ctrl |
| R11001 | 240R | R_0402_1005Metric | us_ddr4_hi |
| R11002 | 4k7 | R_0402_1005Metric | us_ddr4_hi |
| R11003 | 1k | R_0402_1005Metric | us_ddr4_hi |
| R11004 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11005 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11006 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11007 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11008 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11009 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11010 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11011 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11012 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11013 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11014 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R11015 | 39R | R_0402_1005Metric | us_ddr4_hi |
| R12001 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12002 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12003 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12004 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12005 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12006 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12007 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12008 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12009 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12010 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12011 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12012 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12013 | 39R | R_0402_1005Metric | us_ddr4_term |
| R12014 | 39R | R_0402_1005Metric | us_ddr4_term |
| R13001 | 10k | R_0402_1005Metric | us_emmc |
| R13009 | 10k | R_0402_1005Metric | us_emmc |
| R13011 | 10k | R_0402_1005Metric | us_emmc |
| R14001 | 10k | R_0402_1005Metric | us_qspi_boot |
| R14004 | 22R | R_0402_1005Metric | us_qspi_boot |
| R16001 | 499R | R_0402_1005Metric | us_gtr_bank505 |
| R16006 | 12k | R_0402_1005Metric | us_gtr_bank505 |
| R16007 | 22k | R_0402_1005Metric | us_gtr_bank505 |
| R17003 | 1.5k | R_0402_1005Metric | us_eth_phy |
| R17004 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17006 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17008 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17011 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R19001 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19002 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19003 | 4k7 | R_0402_1005Metric | us_stm32_sc |
| R19004 | 4k7 | R_0402_1005Metric | us_stm32_sc |
| R19010 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19012 | 10k | R_0402_1005Metric | us_stm32_sc |
| R21005 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21007 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21009 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21010 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R22001 | 100k | R_0402_1005Metric | us_pl_banks_hd |
| R22002 | 22k | R_0402_1005Metric | us_pl_banks_hd |
| R22003 | 10k | R_0402_1005Metric | us_pl_banks_hd |
| R23001 | 240R | R_0402_1005Metric | us_pl_banks_hp |
| R23002 | 240R | R_0402_1005Metric | us_pl_banks_hp |
| R23003 | 240R | R_0402_1005Metric | us_pl_banks_hp |
| U4001 | TPS62826DMQR | TPS62826DMQR | us_power_buck_1v2 |
| U4002 | TPS7A2012PDBVR | TPS7A2012PDBVR | us_power_buck_1v2 |
| U7002 | TXU0202DCUR | TXU0202DCUR | us_jtag_uart_shifters |
| U9002 | TPS51200DRCR | TPS51200DRCR | us_ddr4_ctrl |
| U11001 | MT40A512M16LY-062E:E | MT40A512M16LY-062E_E | us_ddr4_hi |
| U12001 | TLV75725PDYDR | TLV75725PDYDR | us_ddr4_term |
| U13001 | KLM8G1GETF-B041 | KLM8G1GETF-B041 | us_emmc |
| U14001 | W25Q256JWEIQ | W25Q256JWEIQ | us_qspi_boot |
| U16003 | TLV75718PDYDR | TLV75718PDYDR | us_gtr_bank505 |
| U16004 | TPS74501PDRVR | TPS74501PDRVR | us_gtr_bank505 |
| U19001 | STM32G431CBU6 | STM32G431CBU6 | us_stm32_sc |
| U20001 | BMI323 | BMI323 | us_imu |
| U21002 | TXU0304RUTR | TXU0304RUTR | us_shifters_ctrl |
| U22002 | TPS62826DMQR | TPS62826DMQR | us_pl_banks_hd |
| Y8001 | 33.3333MHz | X1G0041710120 | us_zynq_ps_pwr |

NOTES: pin-1 orientation (14 parts, U/Q refs): dot per silkscreen

### Step 2 — Top-side SMD (paste + reflow)

![step 2](../renders/assembly/step_2_top_smd.png)

126 parts (126 top / 0 bottom)

| ref | value | package | sheet |
|---|---|---|---|
| C1001 | 100n | C_0201_0603Metric | us_power_por |
| C1002 | 100n | C_0201_0603Metric | us_power_por |
| C2001 | 22u | C_0603_1608Metric | us_power_core_0v85 |
| C2003 | 100n | C_0201_0603Metric | us_power_core_0v85 |
| C2004 | 22u | C_0603_1608Metric | us_power_core_0v85 |
| C2007 | 100n | C_0201_0603Metric | us_power_core_0v85 |
| C2008 | 100p | C_0603_1608Metric | us_power_core_0v85 |
| C3001 | 4.7u | C_0402_1005Metric | us_power_buck_1v8 |
| C3002 | 100n | C_0201_0603Metric | us_power_buck_1v8 |
| C3003 | 22u | C_0603_1608Metric | us_power_buck_1v8 |
| C3005 | 100n | C_0201_0603Metric | us_power_buck_1v8 |
| C3006 | 16p | C_0402_1005Metric | us_power_buck_1v8 |
| C6001 | 100n | C_0201_0603Metric | us_shifters_i2c_spi |
| C6002 | 100n | C_0201_0603Metric | us_shifters_i2c_spi |
| C6004 | 100n | C_0201_0603Metric | us_shifters_i2c_spi |
| C7001 | 100n | C_0201_0603Metric | us_jtag_uart_shifters |
| C7002 | 100n | C_0201_0603Metric | us_jtag_uart_shifters |
| C9005 | 100n | C_0201_0603Metric | us_ddr4_ctrl |
| C9006 | 100n | C_0201_0603Metric | us_ddr4_ctrl |
| C10001 | 4.7u | C_0402_1005Metric | us_ddr4_lo |
| C10003 | 100n | C_0201_0603Metric | us_ddr4_lo |
| C10004 | 100n | C_0201_0603Metric | us_ddr4_lo |
| C10009 | 2.2u | C_0402_1005Metric | us_ddr4_lo |
| C10010 | 100n | C_0201_0603Metric | us_ddr4_lo |
| C10012 | 100n | C_0201_0603Metric | us_ddr4_lo |
| C12006 | 2.2u | C_0402_1005Metric | us_ddr4_term |
| C15001 | 16p | C_0402_1005Metric | us_gtr_clkgen |
| C15002 | 16p | C_0402_1005Metric | us_gtr_clkgen |
| C15003 | 100n | C_0201_0603Metric | us_gtr_clkgen |
| C15007 | 2.2u | C_0402_1005Metric | us_gtr_clkgen |
| C16013 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C16017 | 100n | C_0201_0603Metric | us_gtr_bank505 |
| C17001 | 4.7u | C_0402_1005Metric | us_eth_phy |
| C17002 | 100n | C_0201_0603Metric | us_eth_phy |
| C17007 | 100n | C_0201_0603Metric | us_eth_phy |
| C17008 | 4.7u | C_0402_1005Metric | us_eth_phy |
| C17009 | 100n | C_0201_0603Metric | us_eth_phy |
| C17014 | 16p | C_0402_1005Metric | us_eth_phy |
| C17015 | 16p | C_0402_1005Metric | us_eth_phy |
| C18003 | 100n | C_0201_0603Metric | us_usb_phy |
| C18006 | 2.2u | C_0402_1005Metric | us_usb_phy |
| C18008 | 100n | C_0201_0603Metric | us_usb_phy |
| C18009 | 12p | C_0402_1005Metric | us_usb_phy |
| C18010 | 12p | C_0402_1005Metric | us_usb_phy |
| C19006 | 100n | C_0201_0603Metric | us_stm32_sc |
| C21001 | 100n | C_0201_0603Metric | us_shifters_ctrl |
| C21002 | 100n | C_0201_0603Metric | us_shifters_ctrl |
| C21005 | 100n | C_0201_0603Metric | us_shifters_ctrl |
| C21008 | 100n | C_0201_0603Metric | us_shifters_ctrl |
| C23001 | 2.2u | C_0402_1005Metric | us_pl_banks_hp |
| C23003 | 4.7u | C_0402_1005Metric | us_pl_banks_hp |
| C23004 | 100n | C_0201_0603Metric | us_pl_banks_hp |
| C23007 | 4.7u | C_0402_1005Metric | us_pl_banks_hp |
| C23008 | 100n | C_0201_0603Metric | us_pl_banks_hp |
| C24001 | 22u | C_0603_1608Metric | us_pl_core_pwr |
| C24003 | 4.7u | C_0402_1005Metric | us_pl_core_pwr |
| C24010 | 4.7u | C_0402_1005Metric | us_pl_core_pwr |
| C24025 | 100n | C_0201_0603Metric | us_pl_core_pwr |
| L2001 | 0.47uH | L_Changjiang_FNR252012S | us_power_core_0v85 |
| L3001 | 0.47uH | L_Changjiang_FNR252012S | us_power_buck_1v8 |
| L17001 | 2.2uH | L_Wuerth_PMCI-201210 | us_eth_phy |
| R1001 | 27k | R_0402_1005Metric | us_power_por |
| R1002 | 4k7 | R_0402_1005Metric | us_power_por |
| R2001 | 10k | R_0402_1005Metric | us_power_core_0v85 |
| R2002 | 24k | R_0402_1005Metric | us_power_core_0v85 |
| R2003 | 100k | R_0402_1005Metric | us_power_core_0v85 |
| R2004 | 100k | R_0402_1005Metric | us_power_core_0v85 |
| R2007 | 10k | R_0402_1005Metric | us_power_core_0v85 |
| R3001 | 20k | R_0402_1005Metric | us_power_buck_1v8 |
| R3002 | 10k | R_0402_1005Metric | us_power_buck_1v8 |
| R4003 | 10k | R_0402_1005Metric | us_power_buck_1v2 |
| R6001 | 100k | R_0402_1005Metric | us_shifters_i2c_spi |
| R6002 | 4k7 | R_0402_1005Metric | us_shifters_i2c_spi |
| R6003 | 4k7 | R_0402_1005Metric | us_shifters_i2c_spi |
| R6004 | 4k7 | R_0402_1005Metric | us_shifters_i2c_spi |
| R6005 | 4k7 | R_0402_1005Metric | us_shifters_i2c_spi |
| R6006 | 10k | R_0402_1005Metric | us_shifters_i2c_spi |
| R7001 | 10k | R_0402_1005Metric | us_jtag_uart_shifters |
| R8002 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8010 | 4k7 | R_0402_1005Metric | us_zynq_ps_pwr |
| R8012 | 22R | R_0402_1005Metric | us_zynq_ps_pwr |
| R9002 | 10k | R_0402_1005Metric | us_ddr4_ctrl |
| R9003 | 10k | R_0402_1005Metric | us_ddr4_ctrl |
| R10001 | 240R | R_0402_1005Metric | us_ddr4_lo |
| R17002 | 2.49k | R_0402_1005Metric | us_eth_phy |
| R17005 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17007 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17009 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R17010 | 4k7 | R_0402_1005Metric | us_eth_phy |
| R18001 | 1k | R_0402_1005Metric | us_usb_phy |
| R18002 | 8.06k | R_0402_1005Metric | us_usb_phy |
| R18003 | 10k | R_0402_1005Metric | us_usb_phy |
| R18004 | 10k | R_0402_1005Metric | us_usb_phy |
| R19009 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19011 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19013 | 10k | R_0402_1005Metric | us_stm32_sc |
| R19014 | 10k | R_0402_1005Metric | us_stm32_sc |
| R21001 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21003 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21004 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21006 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R21008 | 10k | R_0402_1005Metric | us_shifters_ctrl |
| R23004 | 100k | R_0402_1005Metric | us_pl_banks_hp |
| R23005 | 100k | R_0402_1005Metric | us_pl_banks_hp |
| R24001 | 100k | R_0402_1005Metric | us_pl_core_pwr |
| TP1001 | PS_POR_B | TestPoint_Pad_D1.0mm | us_power_por |
| TP1002 | GND | TestPoint_Pad_D1.0mm | us_power_por |
| TP1005 | +3V3_SC_EXT | TestPoint_Pad_D1.0mm | us_power_por |
| U1001 | TPS3808G01DBVR | TPS3808G01DBVR | us_power_por |
| U2001 | MP2147GD-Z | MP2147GD-Z | us_power_core_0v85 |
| U3001 | TPS62826DMQR | TPS62826DMQR | us_power_buck_1v8 |
| U5001 | XCZU2CG-1SFVC784E | XCZU2CG-1SFVC784E | us_zynq_ps_mio |
| U6001 | PCA9306DCUR | PCA9306DCUR | us_shifters_i2c_spi |
| U6002 | TXU0304RUTR | TXU0304RUTR | us_shifters_i2c_spi |
| U7001 | TXU0304RUTR | TXU0304RUTR | us_jtag_uart_shifters |
| U10001 | MT40A512M16LY-062E:E | MT40A512M16LY-062E_E | us_ddr4_lo |
| U15001 | CDCI6214RGER | CDCI6214RGER | us_gtr_clkgen |
| U17001 | RTL8211FI-CG | RTL8211FI-CG | us_eth_phy |
| U18001 | USB3320C-EZK-TR | USB3320C-EZK-TR | us_usb_phy |
| U21001 | TXU0304RUTR | TXU0304RUTR | us_shifters_ctrl |
| U23002 | TPS22918DBVR | TPS22918DBVR | us_pl_banks_hp |
| U23003 | TPS22918DBVR | TPS22918DBVR | us_pl_banks_hp |
| U24003 | TPS7A2033PDBVR | TPS7A2033PDBVR | us_pl_core_pwr |
| Y15001 | 25MHz | Crystal_SMD_2016-4Pin_2.0x1.6mm | us_gtr_clkgen |
| Y17001 | 25MHz | Crystal_SMD_2016-4Pin_2.0x1.6mm | us_eth_phy |
| Y18001 | 24MHz | X201624MOB4SI | us_usb_phy |

NOTES: pin-1 orientation (15 parts, U/Q refs): dot per silkscreen

### Step 3 — Through-hole (short-to-tall)

![step 3](../renders/assembly/step_3_tht.png)

No parts in this step on this board.

### Step 4 — Connectors + mechanical hardware

![step 4](../renders/assembly/step_4_connectors_mech.png)

3 parts (0 top / 3 bottom)

| ref | value | package | sheet | joint |
|---|---|---|---|---|
| J25001 | DF40C-100DS-0.4V(51) | HRS_DF40C-100DS-0.4V_51_ | som_j1 | SMD |
| J26002 | DF40C-100DS-0.4V(51) | HRS_DF40C-100DS-0.4V_51_ | som_j2 | SMD |
| J27003 | DF40C-100DS-0.4V(51) | HRS_DF40C-100DS-0.4V_51_ | som_j3 | SMD |

NOTES: J25001, J26002, J27003: DF40C SoM receptacles — the SoM module mates onto them (bring-up section, mate phase)

