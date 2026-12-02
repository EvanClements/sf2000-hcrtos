# Ghidra dump scripts

One-off Ghidra scripts used to reverse-engineer the stock SF2000 firmware
(see `docs/FINDINGS.md` for the curated results).

Notes:
- These are historical scratch scripts, not part of the build. They contain
  machine-specific absolute output paths (`/home/evan/Projects/SF2000/...`)
  from when they were run and will need editing to re-run elsewhere.
- `DumpSF2000.java` and `ghidra_dump.py` are two implementations of the same
  string-xref/decompile dump; the `.java` version is the one whose output was
  kept.
- Their output was archived in `docs/ghidra/`.
