---
name: schgen-board-designer
description: Complete end-to-end guide for AI agents using the offline C++17 `schgen` EDA tool to source/import LCSC components for JLCPCB, design declarative JSON subsystems, create new boards, run schematic/placement/power/routing/render flows, and pass all mandatory Lead EE verification gates.
---

# `schgen` Board Designer Skill

Use this skill whenever asked to:
- Select, check stock for, or import a new component into `library/parts/`
- Design or modify a reusable circuit subsystem in `library/subsystems/`
- Create a new board in `boards/<name>/`
- Generate schematics, PCB placement, power planes, routing, per-layer/3D renders, or manufacturing outputs

---

## Phase 1: Component Sourcing & Import (LCSC / JLCPCB Only)

### Sourcing Policy
1. **LCSC for JLCPCB ONLY:** Every BOM component must have a valid LCSC part code (`Cxxxxxx`) orderable for JLCPCB PCB assembly. Never use DigiKey-only or Mouser-only parts.
2. **Stock & Model Requirement:** Any JLCPCB Basic or Extended part is allowed provided:
   - Live LCSC stock **`> 0`**
   - Valid KiCad footprint **AND** 3D model (`.wrl` or `.step`) exist
3. **Standard Passives (`R`, `C`, `L`, `LED`):** Use stock KiCad symbols (`Device:R`, `Device:C`, `Device:LED`, `Connector:TestPoint`) with standard KiCad footprints (`Resistor_SMD:R_0603_1608Metric`, `Capacitor_SMD:C_0603_1608Metric`, etc.) and an in-stock LCSC code in `"fields": {"LCSC": "Cxxxxx"}` that is registered in `library/verify/lcsc_values.json`.

### Step-by-Step: Adding a Missing IC / Connector / Module
1. **Check if already in library:**
   ```bash
   ls library/parts/ | grep -i <keyword>
   ```
2. **Verify live LCSC stock & package:**
   ```bash
   curl -sS "https://wmsc.lcsc.com/ftps/wm/product/detail?productCode=<Cxxxxxx>" | python3 -c '
   import sys, json
   d = json.load(sys.stdin).get("result") or {}
   p = (d.get("productPriceList") or [{}])[0].get("productPrice")
   print(d.get("productModel"), "| pkg:", d.get("encapStandard"), "| stock:", d.get("stockNumber"), "| $", p)
   '
   ```
   Confirm `stock > 0`.
3. **Register Courtyard Class:**
   Add `"<MPN>": {"kind": "<class>"}` to `library/parts/courtyard_classes.json` where `<class>` is one of:
   - `general` (ICs, MOSFETs, diodes, small passives)
   - `connector` (headers, USB-C, RJ45, mezzanine DF40, XT60)
   - `canned_capacitor` (tall electrolytic cans)
   - `crystal` (crystals & oscillators — automatically triggers quiet-zone keepout)
   - `grid_array` (BGA/QFN fine-pitch arrays)
4. **Run Native Importer (downloads symbol, footprint, 3D WRL/STEP, and `part.json`):**
   ```bash
   ./tool/bin/schgen part-import --parts-root library/parts --lcsc <Cxxxxxx>
   ```
   Verify `library/parts/<MPN>/` contains `<MPN>.kicad_sym`, `<MPN>.kicad_mod`, `<MPN>.wrl` (or `.step`), and `part.json`.
5. **Register Electrical & Assembly Metadata:**
   - `library/parts/part_facts.json` — part class (`ic`, `regulator`, `connector`, `mosfet`, etc.), supply rails, I2C address if applicable.
   - `library/parts/part_ratings.json` — voltage/current/power ratings for `bom_ratings` verification.
   - `library/parts/assembly_facts.json` — JLCPCB assembly attributes (SMT/THT, basic/extended).
   - `library/verify/lcsc_values.json` — LCSC code -> verified value/MPN mapping for `bom_values` gate.
6. **Rebuild Binary Catalog:**
   ```bash
   cmake --build tool/build/fast -j4 --target schgen
   ```

---

## Phase 2: Designing Reusable Subsystems (Declarative JSON)

Subsystems live in `library/subsystems/<name>/subsystem.json` (`schema: "schgen.subsystem/1"`). **No C++ code changes or recompilation are required.**

1. Copy the template from `docs/schemas/subsystem.json` (or inspect `library/subsystems/fan/subsystem.json` as a clean reference).
2. Required sections:
   - `interface`: all power, ground, and signal net names crossing the sheet boundary.
   - `parts`: either `{"ref": "U1", "part": "<MPN>"}` (resolves from `library/parts/<MPN>/`) or stock KiCad passive `{"ref": "R1", "symbol": "Device:R", "value": "10k", "footprint": "Resistor_SMD:R_0603_1608Metric", "fields": {"LCSC": "C25804"}}`.
   - `nets`: pin connections (`"U1.1"`, `"R1.2"`), marking inter-sheet signals with `"class": "port"`.
   - `unconnected`: explicitly list every intentionally unused IC pin (`"U1.42"`) so `pin_completeness` and KiCad ERC pass with `0` errors.
   - `ports`: signal class (`single`, `diff_pair`, `i2c`, `power`) and `expect` constraints.
   - `draws`: current draw per rail in amps with engineering basis note (feeds IPC-2152 trace & power-plane sizing!).
   - `purpose`: passive placement roles (`bypass`, `reservoir`, `pull`, `set`, `limit`, `filter`) pinned to their parent IC pin so the placement engine keeps decoupling loops tight!
3. Register every passive value in **BOTH** `library/subsystems/component_basis.json` AND `boards/<board>/inputs/component_basis.json`:
   - `declarations[]`: `{"name": "subsystems.MY_R", "value": "10k", "unit": "ohm", "basis": "...", "class": "datasheet", "numeric": false}` (`class` must be `"datasheet"` or `"standard"` — NOT `"engineering"`).
   - `uses[]`: `{"sheet": "<name>", "target": "R1", "attribute": "value", "declaration": "subsystems.MY_R", "type": "Device:R"}` (`type` must match the exact KiCad symbol, e.g. `"Device:R"` / `"Device:C"` — NOT `"component"`).
   - For large-pin-count ICs (100–144 pins), keep the IC on a dedicated core sheet (MCU + decoupling + crystal only, `<= 12` parts) and move buttons, LEDs, SWD headers, pull-ups, and test points onto a separate `*_debug_io` sheet linked via `"class": "port"` nets; bind every passive via `purpose` to its IC pin so schematic auto-placement succeeds on Pass 1 with zero overlaps.
4. Validate:
   ```bash
   ./tool/bin/schgen subsystem-check
   ./tool/bin/schgen basis-check
   ```

---

## Phase 3: Creating a New Board

1. Create `boards/<board>/inputs/` with the 7 board definition files (templates in `docs/schemas/`):
   - `board.json` — board name, file stem, optional parent module (`boards/zynq_som`), power sources/rails, sheet list, and per-sheet settings.
   - `project.json` — placement hints (`wired_sheets`, `pilot_prox_sheets`, `module_face_anchors`), silk labels, escape genuine pairs.
   - `som_mapping.json` — pin/function mapping when mating to a mezzanine module.
   - `escape_triage.json` — escape priority classification.
   - `sheet_index.json` — sheet ordering & hierarchy.
   - `component_basis.json` — board-level component basis declarations.
   - `research/si_spec.json` — signal integrity / impedance constraints.
2. Add `<board>` to `schgen.json` using a **zero-surcharge JLCPCB standard stackup** from `library/stackups.json`:
   - 4-layer: `JLC04161H-3313`
   - 6-layer: `JLC06161H-3313`
   - 8-layer: `JLC08161H-3313`
   - 10-layer: `JLC10161H-2116`
3. Validate the board definition before running:
   ```bash
   ./tool/bin/schgen board-check --project <board>
   ./tool/bin/schgen basis-check
   ```

---

## Phase 4: Generating Outputs & Running Staged Iteration

### Full End-to-End Build
```bash
./run <board>
```
Produces schematics, ERC, BOM/CPL, Gerbers, placed & routed PCB, per-layer copper PNGs (`renders/layers/`), and 8× enclosure-dimensioned 3D renders (`renders/3d_*.png`).

### Staged Commands (Fast Iteration)
1. **Schematics + ERC + BOM + Power Tree + SPICE only (~10 s):**
   ```bash
   ./tool/bin/schgen board --project <board> --precheck
   ```
   *(Writes into `boards/<board>/outputs/`, including `reports/build_metrics.json` and `reports/build_metrics.md`.)*
2. **Power-plane planning:**
   ```bash
   ./tool/bin/schgen route-power BOARD PROJ LAYER[,LAYER...] CLASS SETUP POWER_SEEDS THREADS BOARD_OUT
   ```
3. **Signal routing (with lossless checkpoints & `--resume`):**
   ```bash
   ./tool/bin/schgen route-try [--resume] [--order N] BOARD PROJ SETUP BOARD_OUT
   ```
4. **Independent verification & EE Scorecard:**
   ```bash
   ./tool/bin/schgen route-check --scorecard-json scorecard.json BOARD PROJ SETUP
   ./tool/bin/schgen route-dfm BOARD
   kicad-cli pcb drc --refill-zones --severity-error --format json -o drc.json BOARD
   ```
5. **Native per-layer, combined copper, and 8× enclosure-dimensioned 3D renders:**
   ```bash
   ./tool/bin/schgen render-layers --pcb BOARD -o <out>/renders/layers --dpi 300
   ./tool/bin/schgen render3d --pcb BOARD -o <out>/renders
   ```

---

## Phase 5: Mandatory Verification Gates (Before Declaring Any Board Done)

1. **Schematics:** `0` KiCad ERC errors, `pin_completeness = PASS`, `bom_values = PASS`, `part_rules = PASS`.
2. **Power & Routing:** `100.00%` routed (`0` open nets), `route-check = PASS` (`0` shorts, `0` clearance, `0` keep-outs, `0` 2 kV bridge/barrier violations, `0` narrow pours).
3. **KiCad 10 DRC (`--refill-zones`):** **`0` errors, `0` unconnected items**.
4. **Complete Visual Outputs:**
   - Every individual copper layer (`layer_01_F_Cu.png` .. `layer_NN_B_Cu.png`)
   - Combined copper views (`all_layers_combined.png`, `all_signal_layers.png`, `all_power_layers.png`)
   - All 8 enclosure-dimensioned 3D views (`3d_top.png`, `3d_bottom.png`, `3d_left.png`, `3d_right.png`, `3d_front.png`, `3d_back.png`, `3d_persp.png`, `3d_persp_rear.png`)
5. **Mandatory High-Level Holistic Lead EE Routing Audit:**
   - Visually inspect full-board `all_layers_combined.png`, `all_signal_layers.png`, `all_power_layers.png`, and every individual copper layer (`layer_01_F_Cu.png`..`layer_NN_B_Cu.png`), cross-checked against `si.txt`, `return_path.txt`, `return_stitch.txt`, `power_layer.txt`, `decoupling.txt`, `thermal.txt`, `copper_debt.txt`, and `routing.txt`.
   - Explicitly audit all three domains: (a) **High-Speed Signals** (diff pairs, clocks/crystals, skew/length matching, unbroken reference planes, return-via stitching, isolation moats), (b) **Low-Speed Signals** (I2C/UART/SPI/JTAG/SWD/GPIO routing directness, noisy switching-node/inductor avoidance), and (c) **Power & Planes** (split-plane bottlenecks, GND plane continuity/swiss-cheesing, buck/motor power loops, Kelvin sense pairs, decoupling loop inductance, thermal vias).
   - Must achieve **`0 CRITICAL`** findings.
6. **Mandatory 20-Tile 1200-DPI Lead EE Microscopic Audit:**
   - Export signal copper PDF at 1200 DPI, auto-crop to board outline, slice into a `4 × 5` grid (`tile_01.png`..`tile_20.png`).
   - Visually inspect all 20 tiles for: 2 kV isolation moat/barrier cleanliness, acid traps (`< 90°`), dangling stubs, slivers, diff-pair coupling/symmetry, high-current trace widths, crystal quiet zones, and via-in-pad geometry.
   - Must achieve **`0 CRITICAL`** findings.
