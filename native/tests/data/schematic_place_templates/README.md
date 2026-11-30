# Frozen template contracts

Each `*.json` holds one template operation's complete input, initial state and
expected state, captured from the original Python placement.

## Re-captured from the native engine (2026-11-30)

Fifteen cases (`02`, `03`, `05`, `06`, `08`, `09`, `11`, `12`, `14`, `15`,
`17`, `18`, `32`, `34`, `38`) drew a rail symbol upside down where its stub
reached it from the side its body belongs on. `Engine::power` now turns such a
stub aside to an upright symbol, so their expected state is the native result.
The three cluster cases checked against `schematic_visual_corrections` are
unchanged.
