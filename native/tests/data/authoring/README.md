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
