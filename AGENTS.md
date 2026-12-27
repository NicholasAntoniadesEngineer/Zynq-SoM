# AGENTS.md — `schgen` Offline C++17 EDA Tool Guide

> **Mission:** `schgen` is a **100% offline, native C++17** EDA engine that generates KiCad schematics, two-sided PCB placements, power-plane pours, full differential-pair & heavy-current routing, manufacturing packages (Gerbers, BOM, CPL), per-layer copper PNGs, and enclosure-dimensioned 3D renders on **zero-surcharge standard JLCPCB stackups** — from **one compiled binary** (`./tool/bin/schgen`) with zero board-specific C++ tweaking.

---

## Repository Layout

| Path | Purpose |
| :--- | :--- |
| `tool/` | C++17 EDA engine (`src/{core,catalog,schematic,placement,power,routing,pcb,manufacturing,audit,cli,rules}/`, `include/schgen/`, `tests/`, `bin/schgen`) |
| `library/` | Reusable board-agnostic hardware data: `parts/`, `subsystems/`, `fabricators/`, `stackups.json`, `verify/`, `symbols/` |
| `boards/` | Concrete boards (`carrier/`, `devkit_mini/`, `motor_carrier/`, `stm32_bringup_som/`, reference `zynq_som/`), each split into `inputs/` and `outputs/` |
| `docs/` | Architecture docs, `FABRICATION.md`, `docs/schemas/` JSON templates, and published `docs/renders/` |
| `schgen.json` | Active board list, stackup selection, density, search settings, and JLCPCB fabrication profiles |
| `./build` / `./run` | Top-level build (`./build --no-tests` to compile only) and full end-to-end board runner (`./run <board>`) |

---

## End-to-End Board Design Flow (Read `.agents/skills/schgen-board-designer/SKILL.md` for Deep Reference)

### 1. Select & Import Missing Components (LCSC / JLCPCB Only)
- **Hard Rule:** **LCSC parts for JLCPCB assembly ONLY** so every board is 100% orderable from JLCPCB. Any in-stock LCSC part (Basic or Extended) is allowed as long as **`stock > 0`** AND **footprint + 3D model exist**.
- **Check existing parts first:** `ls library/parts/` (standard passives use stock KiCad `Device:R`, `Device:C`, `Device:LED` backed by LCSC `Cxxxxxx` in `fields.LCSC`).
- **Verify live LCSC stock:**
  ```bash
  curl -sS "https://wmsc.lcsc.com/ftps/wm/product/detail?productCode=C114408" | python3 -c 'import sys,json; d=json.load(sys.stdin)["result"]; print(d["productModel"], "stock:", d["stockNumber"])'
  ```
- **Import a new LCSC part:**
  1. Add `"<MPN>": {"kind": "general|connector|canned_capacitor|crystal|grid_array"}` to `library/parts/courtyard_classes.json`.
  2. Run `./tool/bin/schgen part-import --parts-root library/parts --lcsc <Cxxxxxx>` (downloads symbol, footprint, 3D WRL/STEP, and `part.json`).
  3. Register electrical & rating metadata in `library/parts/part_facts.json`, `library/parts/part_ratings.json`, `library/parts/assembly_facts.json`, and `library/verify/lcsc_values.json`.
  4. Rebuild `tool/catalog.bin` via `cmake --build tool/build/fast -j4 --target schgen`.

### 2. Design Reusable Subsystems (HARD RULE: Declarative JSON ONLY — NEVER Write Custom C++ for Electronics)
- **HARD RULE:** **NEVER** author custom `.cpp` files or compiled C++ factories for new boards, subsystems, ICs, or electronics. Every subsystem and board MUST be authored as **pure declarative JSON** (`library/subsystems/<name>/subsystem.json` using `schgen.subsystem/1`, and `boards/<board>/inputs/*.json` using `schgen.board/1`), parsed at runtime by `subsystem_authoring_data.cpp` with **zero C++ rebuilds**.
- **C++ (`tool/src/`) is STRICTLY reserved for generic, board-agnostic EDA engine capabilities** (e.g., multi-unit symbol support, 12-layer stripline impedance, 2D BGA escape, routing/DFM/SI algorithms, caching) — never circuit or hardware definitions.
- Create `library/subsystems/<name>/subsystem.json` using schema `schgen.subsystem/1` (see template in `docs/schemas/subsystem.json` and real examples in `library/subsystems/fan/subsystem.json`).
- **100+ pin IC core sheet rule:** Keep 100+ pin ICs on a dedicated core sheet (MCU + decoupling + crystal only, `<= 12` parts), placing buttons, LEDs, SWD headers, pull-ups, and test points on a separate `*_debug_io` sheet with `"class": "port"` inter-sheet nets.
- Declare parts, nets, ports, power draws, passive purposes (`bypass`, `reservoir`, `pull`, `set`, `limit`), and explicit `unconnected` pins so `pin_completeness` and ERC pass with `0` errors.
- Register every passive value in **BOTH** `library/subsystems/component_basis.json` and `boards/<board>/inputs/component_basis.json` using exact schema:
  - `declarations[]`: `{"name": "subsystems.MY_R", "value": "10k", "unit": "ohm", "basis": "...", "class": "datasheet", "numeric": false}` (`class` must be `"datasheet"` or `"standard"`, never `"engineering"`).
  - `uses[]`: `{"sheet": "<name>", "target": "R1", "attribute": "value", "declaration": "subsystems.MY_R", "type": "Device:R"}` (`type` must match the exact symbol, e.g. `"Device:R"` / `"Device:C"`).
- Validate: `./tool/bin/schgen subsystem-check` and `./tool/bin/schgen basis-check`.

### 3. Create a New Board
- Create `boards/<board>/inputs/` containing: `board.json`, `project.json`, `som_mapping.json`, `escape_triage.json`, `sheet_index.json`, `component_basis.json`, and `research/si_spec.json` (see `docs/schemas/`).
- All generated outputs are written to (and committed in) `boards/<board>/outputs/` (configured via `"output": "boards/{board}/outputs"` in `schgen.json`; there is no top-level `out/` folder).
- Add `<board>` entries (`stackup`, `density`, `overmold_parts`, `fabrication`) in `schgen.json` using a **zero-surcharge standard JLCPCB stackup** from `library/stackups.json`:
  - 4L: `JLC04161H-3313` | 6L: `JLC06161H-3313` | 8L: `JLC08161H-3313` | 10L: `JLC10161H-2116`
- Validate before generating: `./tool/bin/schgen board-check --project <board>` and `./tool/bin/schgen basis-check`.

### 4. Generate, Route, Render & Verify Outputs
- **Full end-to-end run:** `./run <board>` (writes directly into `boards/<board>/outputs/`, including `reports/build_metrics.json` and `reports/build_metrics.md` with total & per-stage timings, board envelope, and gate/render counts).
- **Staged commands (fast iteration):**
  - Schematics + ERC + BOM + SPICE only: `./tool/bin/schgen board --project <board> --precheck` (NOT `--no-pcb`)
  - Power planes: `./tool/bin/schgen route-power ...`
  - Signal routing: `./tool/bin/schgen route-try ...` (supports `--resume`, `--checkpoint-out`, `--from-checkpoint`)
  - Rule & EE Scorecard check: `./tool/bin/schgen route-check [--scorecard-json out.json] BOARD PROJ SETUP`
  - DFM check: `./tool/bin/schgen route-dfm BOARD`
  - Per-layer + combined copper PNGs: `./tool/bin/schgen render-layers --project <board>` (or `--pcb BOARD -o DIR --dpi 300`)
  - 8× enclosure-dimensioned 3D model views: `./tool/bin/schgen render3d --project <board>` (or `--pcb BOARD -o DIR`)
- **Offline self-help:** `./tool/bin/schgen guide` prints this workflow and all commands offline.

---

## Mandatory Definition of Done (Every Board)
1. **Schematics:** `ERC = 0`, `pin_completeness = PASS`, `bom_values = PASS`, `part_rules = PASS`.
2. **Routing & DRC:** `100.00%` routed (`0` open nets), `route-check = PASS` (`0` keep-outs, `0` 2 kV bridge/barrier crossings), `kicad-cli pcb drc --refill-zones` = **`0` errors, `0` unconnected**.
3. **Visual Outputs:** Individual layer PNGs (`layer_01..NN`), combined PNGs (`all_layers_combined`, `all_signal_layers`, `all_power_layers`), and 8× enclosure-dimensioned 3D model views (`3d_top..persp_rear`).
4. **Lead EE Holistic High-Level Routing Audit:** Inspect full-board `all_layers_combined.png`, `all_signal_layers.png`, `all_power_layers.png`, and every individual copper layer (`layer_01..NN`) together with `si.txt`, `return_path.txt`, `return_stitch.txt`, `power_layer.txt`, `decoupling.txt`, `thermal.txt`, `copper_debt.txt`, and `routing.txt` across **High-Speed Signals** (diff pairs, clocks/crystals, impedance/skew, reference-plane continuity, stitching vias, isolation moats), **Low-Speed Signals** (I2C/UART/SPI/JTAG/SWD/GPIO directness, noisy SW-node/inductor avoidance), and **Power & Planes** (ampacity bottlenecks, plane splits/swiss-cheesing, buck loops, Kelvin sense pairs, decoupling inductance, thermal vias) — must achieve **`0 CRITICAL`** findings.
5. **Lead EE Microscopic Visual Audit:** Split 1200-DPI auto-cropped signal copper into **20 tiles** and inspect every tile — must achieve **`0 CRITICAL`** findings.

---

## C++ Engine Code Map (Only Needed When Extending `tool/` — Jump Straight to the Exact File)

| If you need to change... | Go directly to |
| :--- | :--- |
| `board.json` / `module.json` schema & parsing | `tool/include/schgen/board_definition.hpp`, `tool/src/schematic/board_definition.cpp` |
| Repo / board `inputs/` & `outputs/` path resolution | `tool/include/schgen/repo_paths.hpp`, `tool/src/schematic/project.cpp` |
| Declarative `subsystem.json` authoring & module connectors | `tool/src/schematic/subsystem_authoring_data.cpp`, `tool/src/schematic/project_authoring.cpp` |
| Schematic auto-placement & wire routing | `tool/src/schematic/schematic_place_{core,fanout,templates,chain,pages}.cpp`, `schematic_route.cpp` |
| Part import (LCSC) & 3D model verification | `tool/src/catalog/part_import*.cpp`, `tool/src/catalog/model3d_gate.cpp` |
| PCB placement, squeeze, SoM/daughter mating, keepouts | `tool/src/placement/pcb_placement_{inputs,build,model,pack}.cpp`, `layout_kernel.cpp`, `placement_integrity.cpp` |
| Power-plane pour planning & off-plane rail sizing | `tool/src/power/route_power_{plan,sweep,drops,judge,stitch}.cpp`, `route_ampacity.cpp` |
| PCB signal/diff-pair routing, PathFinder & 2 kV barriers | `tool/src/routing/route_pcb.cpp`, `route_search.cpp`, `route_pair.cpp`, `route_run*.cpp`, `route_check.cpp` |
| KiCad `.kicad_pcb` emission & DFM checks | `tool/src/pcb/pcb_emit.cpp`, `pcb_checks_dfm.cpp` |
| Per-layer PNGs, 8× 3D renders & enclosure dimension bars | `tool/src/pcb/native_render.cpp`, `render_dimensions.cpp` |
| Pipeline stages, `build_metrics.{json,md}` & purity/policy audits | `tool/src/audit/board_pipeline*.cpp`, `board_build_metrics.cpp`, `authoring_purity_scope.cpp`, `native_audit_registry.cpp` |
| CLI subcommands (`run`, `board`, `guide`, `render-layers`, `render3d`) | `tool/src/cli/main.cpp`, `run_cli.cpp`, `project_cli.cpp`, `guide_cli.cpp` |

---

## C++ Development Rules (Only When Modifying `tool/`)
- **NEVER write C++ for specific boards, subsystems, or circuits:** All hardware/electronics definitions belong strictly in declarative JSON under `library/subsystems/*/subsystem.json` and `boards/*/inputs/`. C++ in `tool/src/` is strictly for generic, reusable EDA engine features.
- **100% general-purpose C++17:** Never hardcode board names, refdes, or net names in `tool/src/`.
- **Zero C++ comments (`//` or `/* */`)** in `tool/src/` and `tool/include/` (enforced by `schgen_vocabulary_guard_contracts`).
- **Zero unregistered magic numbers** — register policy thresholds as `NamedConstant`.
- **Small single-responsibility functions** (<= 65 lines) in the appropriate domain folder (`tool/src/{core,catalog,schematic,placement,power,routing,pcb,manufacturing,audit,cli}/`).
- **Fast 16-suite test gate (~50 s):**
  ```bash
  cd tool && cmake --build build/fast -j4 --target schgen \
    schgen_route_branch_contracts schgen_route_checkpoint_contracts schgen_vocabulary_guard_contracts \
    schgen_route_fast_contracts schgen_route_global_contracts \
    schgen_layout_kernel_contracts schgen_layout_squeeze_contracts schgen_label_seats_contracts \
    schgen_pcb_emit_contracts schgen_pcb_dfm_contracts schgen_schematic_route_contracts \
    schgen_board_schematic_contracts schgen_board_power_contracts schgen_parallel_audit_contracts \
    schgen_native_cpp_auditor_contracts schgen_buried_policy_contracts && \
  ./build/fast/schgen_vocabulary_guard_contracts .. && \
  ctest --test-dir build/fast -j4 --output-on-failure -R "^native_(route_branch|route_checkpoint|route_fast|route_global|layout_kernel|layout_squeeze|label_seats|pcb_emit|pcb_dfm|schematic_route|board_schematic|board_power|parallel_audit|cpp_auditor|buried_policy)_contracts$"
  ```
