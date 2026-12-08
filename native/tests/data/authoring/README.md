# Authoring gate fixtures

Re-capture (2026-12-02): the boards' sheets changed (the carrier lost `motor_pwm` and
`motor_sense`, every board gained `fan`, `esc_io` and `esc_power` became
`esc_power_and_control` on the motor carrier) and the owner ruled out backwards
compatibility. The historical projection that turned the live circuits back into the
Python-era captures is retired. `gate_library.json`, `gate_carrier.json`,
`gate_devkit_mini.json`, `connector_carrier.json` and `connector_devkit_mini.json` were
re-captured from the current native gates and factories (37 library packages, compact
JSON as before) and their `SHA256SUMS` lines recomputed. The contract still checks
every circuit exactly, rejects mutated circuits, requires each dynamic connector case
to depend on its edits, and keeps the inert legacy report bytes and error cases.

FMC_LA08 move (2026-12-02): the carrier maps FMC_LA08 onto IO_L16_35 (J3 pins 31/29) in place of
IO_L1_35 (J1 pins 74/92). In `gate_carrier.json` the `som_j1` circuit now carries
IO_L1_P_35/IO_L1_N_35 on J1.74/J1.92 without the FMC_LA08 pair ports, and the `som_j3` circuit
carries FMC_LA08_N/FMC_LA08_P on J3.29/J3.31 with their diff_pair ports, exactly as the
regenerated `carrier/subsystems/som_j1|som_j3/circuit.json`; the J1 case of
`connector_carrier.json` changes the same way. Their SHA256SUMS lines are recomputed.
