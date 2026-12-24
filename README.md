# schgen

Generates the Zynq carrier, motor carrier, and mini devkit boards end-to-end in 100% native C++ from their circuit definitions: checked schematics, two-sided placement, power-plane planning, full differential-pair and heavy-current routing, design rules, manufacturing files, and populated 3D renders on zero-surcharge JLCPCB standard stackups.

## Boards & 3D Renders

All three boards are generated, placed, power-planned, and routed **100% offline** by one native C++17 `schgen` binary on zero-surcharge standard JLCPCB stackups, achieving **100.00% routing completion**, **`0` `route-check` faults**, **`0` KiCad 10 DRC errors (`--refill-zones`)**, **`0` unconnected items**, **`0` keep-out violations** (including 2 kV Ethernet bridge & internal transformer creepage barriers), and **`0 CRITICAL`** findings across mandatory 20-tile 1200-DPI Lead EE visual audits.

| Board | JLCPCB Stackup | Size | Nets | `route-check` | KiCad 10 DRC | Highlights |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- |
| **`devkit_mini`** | 6L `JLC06161H-3313` | `77.50 × 73.50 mm` | `268 / 268` | **PASS (0 faults)** | **0 err / 0 open** | **14 / 14** EE Scorecard `PASS`, `0` copper DFM errors, clean 6L power plane (`In3.Cu`) |
| **`motor_carrier`** | 8L `JLC08161H-3313` | `99.00 × 128.50 mm` | `381 / 381` (`1,029/1,029` conn) | **PASS (0 faults)** | **0 err / 0 open** | **20 / 20** 1200-DPI Lead EE tiles (`18 CLEAN / 2 MINOR / 0 CRITICAL`), `0` 2 kV `T7001`/`J14001` bridge & internal barrier violations, `0` acute angles |
| **`carrier`** | 10L `JLC10161H-2116` | `134.50 × 113.00 mm` | `437 / 437` (`1,510/1,510` conn) | **PASS (0 faults)** | **0 err / 0 open** | **20 / 20** 1200-DPI Lead EE tiles (`0 CRITICAL`), `29 / 41` coupled diff pairs (`1,424 mm`), `0` 2 kV `T10001`/`J23001` moat violations, full 10L `In4.Cu` power plane (`In1/5/8.Cu` GND) |

### 1. `devkit_mini` — 6-Layer `JLC06161H-3313`

| Isometric Top (3D Parts) | Isometric Bottom (3D Parts) |
| :---: | :---: |
| ![devkit_mini 3D Isometric Top](docs/renders/devkit_mini_3d_iso_top.jpg) | ![devkit_mini 3D Isometric Bottom](docs/renders/devkit_mini_3d_iso_bottom.jpg) |

| Top View (3D Parts) | Bottom View (3D Parts) |
| :---: | :---: |
| ![devkit_mini 3D Top](docs/renders/devkit_mini_3d_top.jpg) | ![devkit_mini 3D Bottom](docs/renders/devkit_mini_3d_bottom.jpg) |

| Signal Copper (`F.Cu`, `In2.Cu`, `B.Cu`) | Power Plane (`In3.Cu`) |
| :---: | :---: |
| ![devkit_mini Signal Routing](docs/renders/devkit_mini_signals.jpg) | ![devkit_mini Power Plane](docs/renders/devkit_mini_power.png) |

### 2. `motor_carrier` — 8-Layer `JLC08161H-3313`

| Isometric Top (3D Parts) | Isometric Bottom (3D Parts) |
| :---: | :---: |
| ![motor_carrier 3D Isometric Top](docs/renders/motor_carrier_3d_iso_top.jpg) | ![motor_carrier 3D Isometric Bottom](docs/renders/motor_carrier_3d_iso_bottom.jpg) |

| Top View (3D Parts) | Bottom View (3D Parts — Clear 2 kV Zone Under `T7001`/`J14001`) |
| :---: | :---: |
| ![motor_carrier 3D Top](docs/renders/motor_carrier_3d_top.jpg) | ![motor_carrier 3D Bottom](docs/renders/motor_carrier_3d_bottom.jpg) |

| Signal Copper (`F.Cu`, `In2.Cu`, `In5.Cu`, `B.Cu`) | Power Planes (`In3.Cu`, `In4.Cu`) |
| :---: | :---: |
| ![motor_carrier Signal Routing](docs/renders/motor_carrier_signals.jpg) | ![motor_carrier Power Planes](docs/renders/motor_carrier_power.png) |

### 3. `carrier` — 10-Layer `JLC10161H-2116`

| Isometric Top (3D Parts) | Isometric Bottom (3D Parts) |
| :---: | :---: |
| ![carrier 3D Isometric Top](docs/renders/carrier_3d_iso_top.jpg) | ![carrier 3D Isometric Bottom](docs/renders/carrier_3d_iso_bottom.jpg) |

| Top View (3D Parts) | Bottom View (3D Parts — Clear 2 kV Zone & Intact Thermal Vias) |
| :---: | :---: |
| ![carrier 3D Top](docs/renders/carrier_3d_top.jpg) | ![carrier 3D Bottom](docs/renders/carrier_3d_bottom.jpg) |

| Signal Copper (`F.Cu`, `In2/3/6/7.Cu`, `B.Cu`) | Power Plane (`In4.Cu`) |
| :---: | :---: |
| ![carrier Signal Routing](docs/renders/carrier_signals.jpg) | ![carrier Power Plane](docs/renders/carrier_power.png) |

## Build

```sh
./build
```

Compiles the tool and runs the test suite (about 17 minutes). `./build --no-tests`
only compiles. Needs CMake, Ninja, ccache, a C++17 compiler, KiCad 10 and the
libraries listed in [native/ci/README.md](native/ci/README.md).

## Run

```sh
./run
```

Builds every board listed in `schgen.json` into `out/<board>/`. To build one board,
name it: `./run carrier`. A run ends with `BOARD: PASS` or `BOARD: FAIL`.

## Settings

Every setting lives in [`schgen.json`](schgen.json). Edit the file and run again;
nothing needs recompiling. A misspelt or unknown key stops the run with an error.

| Key | Default | Meaning |
|---|---|---|
| `boards` | `["carrier", "devkit_mini"]` | Boards to build, each a folder in this repository |
| `output` | `"out"` | Folder that receives one sub-folder per board |
| `squeeze` | `true` | Compact the placed board to the smallest outline that passes every rule. When the parts have settled, every two-pad part is offered a half turn where it stands and keeps it when that shortens its wiring and breaks no rule, so a resistor or shunt does not sit crossed against the pins it joins |
| `arrange` | `true` | Before squeezing, move clusters of parts off sides of the module so those sides can close up; needs `squeeze` |
| `construct` | `false` | Before repair and squeezing, take every part that belongs to an owner off the board and seat it again by the layout rules; needs `squeeze` |
| `plan` | `true` | After the start is repaired, lift every group of tied parts that is free to move and seat it again, sheet by sheet, nearest the pins it connects to, with power and fast nets counted more heavily; then offer each group a nearer place. Every layout rule is checked on each seat. `reports/board_plan.txt` lists the wiring between sheets and how compact each sheet is; needs `squeeze` |
| `route` | `false` | Route the published board: pairs kept to the outer layers their width was solved for, rail pins dropped into their pours, copper sized from the power tree. The routed board goes to `routed/` beside the unrouted one, with `route_setup.json`, the exact setup it was routed with (`schgen route-try` takes it as it is; it is written before routing starts, so a long routing that is stopped can be run again on its own), `reports/routing.txt` names every connection left open and why, and the gate `routing` passes only when every connection is made and KiCad, with the pours filled, reports no error and nothing unconnected. When several layout seeds passed layout they are taken in the order of the search objective, and the first whose rail copper is wide enough with one of its power seeds and whose routed board is complete and clean in KiCad is the one published (a layout seed whose plane is too narrow with every power seed is not routed); `reports/seed_routing.txt` lists each layout seed tried with the power seed it kept, and a seed tried and passed over keeps its boards in `seeds/seed_N/`. If none is clean the best by layout is published and the gate fails. Minutes on a small board, far longer on a large one |
| `seed_boards` | `false` | Keep the board of every seed whose layout passed, not only the chosen one. Each goes to `seeds/seed_N/` as an unrouted board and, when `route` is on, a routed one in `seeds/seed_N/routed/`; `reports/seeds.txt` lists them side by side (size, the power seed kept and whether its plane is wide enough, what routing left unfinished if anything, KiCad verdict) so one can be picked. Routing time is spent once per seed |
| `renders` | `true` | Produce the 3D and per-sheet images |
| `labels` | `false` | After the layout is final, seat each part's reference label beside it on its own face and draw the function labels. Parts never move for a label; one with no free seat is hidden and listed in `reports/label_seats.txt` |
| `timing` | `true` | Print how long each stage took |
| `plane_net` | `"GND"` | Net of the reference planes |
| `audit_projections` | `2` | Source audits run side by side (1 or 2) |
| `stackup` | `JLC06161H-3313` per board | Layer build-up, by name from the catalogue below |
| `density` | `10` per board | Layout density from 1 (sparse) to 10 (dense). 10 lets courtyards touch; each level below it adds 0.25 mm between courtyards on the same face, so 5 adds 1.25 mm and 1 adds 2.25 mm. No other rule is relaxed. Parts that a rule keeps together (a decoupling capacitor and its pin, a regulator and its loop, parts on one thermal area) keep no added gap between them; the gap opens between such clusters and around parts tied to nothing. One subsystem can state its own level with `"density": N` on its row under `sheets` in the board's `board.json`. Needs `squeeze` below 10. `reports/layout_density.txt` states the levels, the gaps, the table with its sources and every pair another rule limited |
| `overmold_parts` | `["HDMI-019S"]` on the carrier | Connectors whose cable overmould needs side clearance |
| `fabrication` | per board: `fabricator`, `copper`, `finish`, `assembly_service`, `build_count` | Which fabricator profile (`fabricators/<name>.json`) judges the board and orders it; see [docs/FABRICATION.md](docs/FABRICATION.md) |
| `study` | four builds, one per layer count | Optional: `stackups` lists the builds `study layers` compares |
| `search.layout_seeds` | `8` | Number of layout seeds, a whole number of at least 1: the board is laid out with seeds 0 to N-1. Seed 0 takes every first candidate; every other seed draws its own edge assignment, arrangement finalist and squeeze edge order. `reports/search.txt` lists every seed, what it reached and which was chosen |
| `search.power_seeds` | `4` | Number of power-plane variants tried for each layout seed, a whole number of at least 1. Power seed 0 is the reference planner; each further seed draws the order the rails are laid and offered another layer, the growth of the charge for sharing a cell and how much dearer a tight cell is. The seeds are tried from 0 up and the first plane wide enough everywhere is kept, else the one with the least copper missing; see [Power layer](#power-layer) |
| `search.route_seeds` | `6` | Number of orders of the nets a board is routed in, a whole number of at least 1. Order 0 is the stated order (short nets first). All the orders are routed at the same time. When order 0 comes out complete and clean it is kept as it is and the others stop; otherwise the lowest order that is complete and clean is kept, and when none is, the route with the fewest connections open, then the fewest faults, then the least track is kept |
| `search.mode` | `"quick"` | `quick` lays out `threads` seeds at a time; `release` lays out `promote` seeds first. Either stops after the first batch that holds a correct seed |
| `search.promote` | `3` | Seeds laid out in the first batch in `release` mode; at most `layout_seeds` |
| `search.threads` | `4` | Seeds laid out side by side |
| `search.objective` | `["area", "airwire"]` | Keys that rank the correct seeds, the first deciding: `area`, `long_side`, `airwire`, `rear_parts`, smaller first |
| `search.max_minutes` | `null` | Ceiling on the layout search; past it nothing is published. `null` for none |
| `search.max_outline_mm` | `null` | `{"w": W, "h": H}`: a seed whose outline is larger is not correct. `null` for no bound |
| `search.reliability` | pass rate 0.8, area spread 0.05 | `pass_rate`, `area_spread` and their `basis`: `reports/search.txt` calls the sweep HANDLED when at least that share of the seeds laid out is correct and their median area is within that spread of the best, FRAGILE otherwise |

## Layer build-ups

[`native/stackups.json`](native/stackups.json) lists the fabricator's standard
4, 6, 8 and 10-layer builds. To try another, put its name under `stackup` and run
again. The placed layout carries over between any two builds that have a ground
plane under both faces. To add a build, add an entry to that file.

To compare builds side by side, run `native/bin/schgen study layers` (optionally
`devkit_mini --stackups JLC06161H-3313,JLC08161H-3313`). Each build goes to
`out/study/<build>/<board>/` and the comparison to `out/study/layers_<board>.txt`
and `.json`. A build that fails a gate is recorded in its column; the rest still run.

## Power layer

A build-up with a power layer (role `P`, In3 on the six-layer build) gets that
layer divided among the board's power rails when the board is published; ground
keeps its own two layers. A build-up with two power layers (In3 and In4 on the
eight-layer build) shares the rails between them: each rail lies on one layer,
and rails whose pins cover the same part of the board are put on different
layers. When a rail's pour then comes out too narrow for its current, that rail
and each rail whose pins lie over the same ground are tried on the other layer,
and the move that leaves the least copper missing, with no fewer pins over their
copper, is kept; the report names every rail moved and why. A rail still too
narrow then takes one cell along its whole boundary with a neighbour, up to four
times, each time only if that neighbour and every other rail keep the width
their own current needs and no pin loses its copper. Each rail gets one pour that reaches as many of its
pins as it can, and each stretch of a pour is as wide as the current through it
needs (IPC-2221, 10 K rise, on that layer's copper).

The currents come from the power tree: what each regulator, series element
(a resistor, fuse or transistor between two rails), connector and load feeds
into a rail or draws from it, pin by pin, and what each
part returns through its ground pins. `reports/power_layer.txt` lists every
rail's pour, the pins left to be joined by tracks, and the pin currents used.
Pins that carry current are given their place on the layer first, before any
other pin of any rail, and a rail's copper is grown from the group of pins that
carries the most current; a pin carrying current is never dropped from its rail.
The gate `power_layer` fails the board when a rail's planned pour is measurably
narrower than its current needs at some point, and the report says where. A rail
whose current-carrying pin the pour does not reach is marked not measured in the
plan; its copper is measured on the routed board instead.

A rail whose current is all drawn at one pin carries it along one path, where a
pour divides nothing. When its pour would have to be wider than a track sized for
the same current on outer copper (IPC-2221, 10 K rise), or than its class width,
the rail gets no pour and the router lays it as that track; the report lists such
rails under `RAILS LEFT TO TRACKS`. A pin whose vias, dropped beside its pad,
would leave its pour too narrow takes its current along outer copper sized for it
to a line of vias where the pour has room; the vias stand as far apart as it
takes, from the closest pitch the hole rules allow, for the pour around them to
be as wide as the current needs. Pours are planned to the width the route check
asks for, no wider.

The planner is tried more than once per layout, as `search.power_seeds` says.
Power seed 0 is the planner described above. Each further power seed draws, from
the seed with the same SplitMix64 generator the layout search uses, the order the
rails are laid in every round and settled in (rails that need more than the least
width still settle first), the order they are given a power layer and offered
another, the growth of the charge for sharing a cell (between 4/3 and 3 times a
round, 2 for seed 0) and how much dearer a tight cell is (between 2 and 32 times,
8 for seed 0). The seeds are tried from 0 up; the first plane that is wide enough
everywhere is kept, and when none is, the one with the least copper missing (the
lower seed on a tie). `reports/power_layer.txt` opens with the kept seed and lists
every seed tried with its draws, the copper it left missing and where each rail
came out too narrow.

When no power seed is wide enough everywhere, the rail that the kept seed left
with the most width missing, if its whole current (the larger of what its pins feed and what
they draw, which bounds the current along any stretch of a track tree between
them) needs a narrower track on outer copper than the width it lacked on the
power layer, gets no pour; the router lays it as tracks, and the power seeds are
planned again without it, one rail a sweep, until a plane is wide enough or no rail is left to
move. The report lists each sweep and the moved rails under
`RAILS MOVED TO OUTER COPPER`. The route check measures every track against the
current of all the pins it joins, not just the pin it starts from.

With `route` off, the board published is the best layout seed by the search
objective among those whose kept plane is wide enough everywhere: the layout seeds
are planned in that order until one is. When none is, the best by objective is
published and the gate fails, naming every layout seed and power seed tried.
`reports/search.txt` names the power seed used for each layout seed, and a layout
seed planned and passed over keeps its board and report in `seeds/seed_N/`.

A part with a pin on each side of a series element measures across it. When the
board is routed, each such pin runs on its own track to the element's pad and
does not touch the pour on the way; the rail's pour is kept clear of the pin so
that its via has a place, and these tracks are laid before any other rail pin is
joined.

The pours are planned on a quarter-millimetre grid, fine enough for a pour to
pass between the two pads of a shunt, and a pour counts only where it is at
least as wide as the fabricator's minimum once the neighbouring pours' clearance
is taken off.

A rail on three or more sheets no longer pulls its parts together in the board
plan, since its pour reaches them wherever they stand.

`native/bin/schgen route-power BOARD.kicad_pcb PROJECT.kicad_pro LAYER[,LAYER...] CLASS SETUP.json POWER_SEEDS OUT.kicad_pcb`
plans the pours for one board file outside the pipeline; name every power layer,
separated by commas, to have the rails shared between them as the pipeline does.
`POWER_SEEDS` is the number of power seeds to try, as `search.power_seeds`.

## Routing trial

`native/bin/schgen route-try BOARD.kicad_pcb PROJECT.kicad_pro SETUP.json [OUT.kicad_pcb]`
routes a placed board and reports what it joined; with `OUT` it also writes the
copper into a copy of the board. The layer count (1 to 12), the plane layers, the
net classes, the via sizes and every clearance are read from the two KiCad files.
It needs no network and no other program.

| Key in `SETUP.json` | Usual value | Meaning |
|---|---|---|
| `schema` | `"schgen.route.setup/1"` | Format of the file |
| `pitch_mm` | `0.05` | Spacing of the points a track may pass through |
| `passes` | `6` | Rounds of pulling blocking nets out and routing them again |
| `search_budget` | `400000` | Points one search for one connection may open |
| `pairs_only` | `false` | Stop after the differential pairs |
| `via_in_pad` | `true` | Whether a via may stand in a pad of its own net. The pipeline sets it from the fabricator's data: true where vias are filled and capped as standard (JLCPCB: six layers and up, via diameters to 0.55 mm). The report counts such vias |
| `class_layers` | `{"DP100_DIFF": ["F.Cu", "B.Cu"]}` | Net classes whose tracks may lie only on the named layers; `{}` when none is kept to a layer. A pair's width and gap give its impedance only on the layers they were solved for |
| `pin_current_a` | `{"L4001.2": 2.2, "J8001.1": -0.08}` | Amperes each named pin feeds into its net (positive) or draws from it (negative). The power layer plan sizes each stretch of a rail's copper for the current through it, by IPC-2221 at a 10 K rise; `{}` when none is stated |
| `pair_skew_mm` | `{"USB_D+": 3.81}` | For either net of a pair, the most its two tracks may differ in length. A pair over it gets small bumps on its shorter track, starting at the end where the lengths part, until it is within the limit; the report says how many, or that there was no room; `{}` when no pair is matched |
| `continuous_reference` | `["SDIO_CLK", "USB_D+"]` | Nets whose tracks may not cross from one pour of their reference plane to another, nor run where that plane has no pour. The reference of a signal layer is the plane nearest to it through the dielectric, read from the board's stack-up. Such a net may leave its plane only into a stated gap in it that holds one of the net's own pads, as the isolation gap under an Ethernet transformer does; `[]` when no net is held to this |
| `taps` | `{"U5001.15": "RS5002.1"}` | Pins that sense at another pin of their net. Such a pin is taken on its own track to the named pad and is not dropped into its rail's pour, so a shunt is measured at its own pads (a four-wire connection). Its track keeps the class clearance from every other pad, track and via of its own net and meets them only at the named pad.; `{}` when no pin senses |

A fine-pitch pin gets a short exit stub before anything else is routed, and the
three millimetres in front of that stub stay closed to every other net, tracks and
vias alike, until the pin's own track has left it. No via of another net is placed where its
hole in a plane would cut the spokes that join a through-hole pin to that plane
(the zone's thermal gap plus its clearance, read from the board file). Nor is a
via placed where its clearance hole, alone or joined to the holes already there
or to the edge of a pour, would cut a pour in two: a hole may bite the edge of a
pour or stand in the gap between two, but not close off a neck or finish a row
of holes across one. The check draws each plane layer with every clearance hole
cut and the copper too narrow to survive removed, and counts pins as joined by a
pour only when they stand on the same piece of it. On that same picture it
measures, for every pour that carries current, the narrowest copper between the
pins that feed the rail and those that draw from it (each pin's current entering
through its vias), and fails the routed board where it is narrower than the
current needs (IPC-2221, on that layer's copper) or where a pour takes current
from one side only. Vias are counted for each group of pins joined by tracks,
against the current that group puts into its plane, and a track may be as narrow
as its pad only within the neck next to that pad. The report
names every connection
left open, why, and what was tried for it; every
pair that could not be routed as a coupled pair, changes layer without return vias
or is over its length limit; and every fine-pitch pin whose straight way out is shut
by another part's pad. `route-exits BOARD PROJECT` lists only those shut pins, without
routing. `route-explain BOARD PROJECT SETUP REFERENCE.PAD` says what stops one pad in
each direction, then searches from that pad alone to the rest of its net (or, for
a pin that senses, to the pad it senses at) with no lane closed, and gives the
path found or names every item that stopped the search.

To judge the copper, run `kicad-cli pcb drc --severity-error --refill-zones` on the
output. Give the output the same file name as its project file, or KiCad judges it
by default rules.

## Architecture & Folder Layout

| Folder | Holds |
|---|---|
| `tool/` | The native C++17 `schgen` binary, headers (`tool/include/schgen/`), domain sources (`tool/src/`), and contract tests (`tool/tests/`) |
| `library/` | Shared parts catalog (`library/parts/`), reusable subsystems (`library/subsystems/`), stackups, fabricator profiles, and SoM definitions |
| `boards/` | Board designs and generated outputs (`boards/carrier/`, `boards/motor_carrier/`, `boards/devkit_mini/`) |
| `docs/` | Background ([docs/OVERVIEW.md](docs/OVERVIEW.md)) and board renders ([docs/renders/](docs/renders/)) |

`tool/src/` is organized into 10 domain modules plus `rules/`:

- `tool/src/core/` — JSON/S-expr parsing, atomic files, precision ops, stackups, design rules, and shared primitives
- `tool/src/catalog/` — Part catalog, BOM/rated BOM, symbol/footprint/3D model handling, and part import
- `tool/src/schematic/` — Circuit authoring IR, schematic placement/routing, subsystem scaffolding, and board definitions
- `tool/src/placement/` — Floorplanning, two-sided PCB packing, occupancy, legalization, compose repair, and ratsnest
- `tool/src/power/` — Power-plane planning, rail currents, ampacity, thermal checks, and SPICE analysis
- `tool/src/routing/` — Differential-pair and signal routing, meanders, escape, global routing, and checkpoints
- `tool/src/pcb/` — PCB emission, KiCad project/DRC, escape copper, silkscreen, measurement, and 3D rendering
- `tool/src/manufacturing/` — Gerber/CPL/BOM export, assembly plans/documents, and fabricator checks
- `tool/src/audit/` — Board pipeline, policy/ledger checks, libclang authoring purity & C++ source audits, and selftests
- `tool/src/cli/` — `schgen` CLI entrypoints, run configuration, studies, and experiment tools
- `tool/src/rules/` — Declarative placement and electrical rule book

`tool/bin/schgen tools` lists the individual commands used for diagnosis.

<!-- schgen:gallery -->
<!-- GENERATED by `schgen gallery` — edits between these markers are overwritten -->
## Generated board + schematics

`schgen board` regenerates the placed-board 3D views, the block diagram and all 36 boards/carrier/outputs sheets,
each PNG passing the netlist, ERC and visual gates.

<img src="boards/carrier/outputs/renders/3d_persp.png" alt="Generated 3D board render (perspective)" width="900">

<img src="boards/carrier/outputs/docs/block_diagram.svg" alt="Generated block diagram" width="900">

[<img src="boards/carrier/outputs/renders/ratsnest_top.png" alt="Board ratsnest (top)" width="420">](boards/carrier/outputs/README.md#ratsnest-views)<br>**[Ratsnest views](boards/carrier/outputs/README.md#ratsnest-views)** — airwires per subsystem.

See **[boards/carrier/outputs/README.md](boards/carrier/outputs/README.md#generated-3d-board-views)** for all 8 board views + the full sheet gallery (thumbnails + descriptions).
<!-- /schgen:gallery -->
