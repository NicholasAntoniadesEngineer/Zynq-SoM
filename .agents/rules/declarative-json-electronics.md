---
trigger: always_on
description: Never write custom C++ files for boards, subsystems, or electronics — use declarative JSON (schgen.subsystem/1 and schgen.board/1) only.
---

# Declarative JSON Electronics Rule (HARD RULE)

- **NEVER write custom `.cpp` files or C++ circuit factories for new boards, subsystems, ICs, or hardware.**
- Every subsystem MUST be authored purely as declarative JSON in `library/subsystems/<name>/subsystem.json` (`schema: "schgen.subsystem/1"`), loaded at runtime by `tool/src/schematic/subsystem_authoring_data.cpp` with zero C++ recompiles.
- Every board MUST be defined purely in `boards/<board>/inputs/*.json` (`schgen.board/1`) and `schgen.json`.
- **C++ in `tool/src/` is strictly reserved for generic, board-agnostic EDA engine capabilities** (e.g., multi-unit symbols, 2D BGA escape, stackup impedance, routing/DFM/SI algorithms, performance optimizations) — never specific hardware circuits, board names, refdes, or net names.
