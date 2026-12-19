# Layout constraint byte contracts

`projects.json` freezes the committed carrier and devkit CSV/rule outputs before
switching the constraints generator to C++. CSV CRLF endings, ordering, researched
per-net skew citations, stackup geometry and legacy provenance text are preserved.
The runner reads authoritative project IR and SI target data, compares all output
bytes, and requires missing differential-pair research to fail. Synthetic cases
cover CSV quoting, multiline metadata, bus policy, voltage classes and no invented
geometry for unsupported impedance. It never regenerates its own expectations.

Stack-up refresh (2026-11-19): the boards moved to the six-layer JLC06161H-3313
stack-up. The stack-up header, the geometry source text and the differential pair
widths (90 ohm 0.1455 mm, 100 ohm 0.1148 mm) changed in every pair row and rule;
net order, pairing, skew targets and research citations are unchanged.

Reset-button removal (2026-11-20): bringup_rails dropped SW5 and C4, so its
`STM32_NRST` port row left the carrier CSV; no other byte changed.

## Re-captured from the native engine (2026-11-30)

The carrier and devkit CSVs are the native result for the current sheets:
the fan sheet's nets are added on both boards and the motor sheets' nets are
gone from the carrier. The rule files did not change.

## FMC_LA08 moved to IO_L16_35 (2026-12-02)

The carrier CSV is the regenerated `carrier/manufacturing/layout_constraints.csv`: the
FMC_LA08 pair rows name the sheet `som_j3` in place of `som_j1`, IO_L1_P/N_35 appear as
single nets of `som_j1` and IO_L16_P/N_35 are gone. The rule files did not change.
