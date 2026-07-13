---
name: project-docs
description: Create and maintain this repo's PLATFORM_NOTES.md and CLAUDE.md. Use whenever recording hardware-test results, new platform facts, dead ends, or investigation state — and when either file drifts toward narrative bloat and needs consolidation.
---

# Managing PLATFORM_NOTES.md and CLAUDE.md

Two documents, two contracts:

- **`CLAUDE.md`** (repo root): orientation for an agent's *first minute*
  in the repo. What this is, how to build, how to test, where things
  live, the 3–5 conventions that prevent wasted work. Budget: ~60
  lines. Changes rarely.
- **`docs/PLATFORM_NOTES.md`**: the project's *technical memory*. Facts
  first, chronology last. An LLM (or human) reading only this file must
  be able to continue the work without replaying history. Budget:
  ~300–400 lines; if an edit pushes past it, consolidate before
  committing.

## PLATFORM_NOTES.md structure (keep these sections, in this order)

1. **Current state** — status table per workstream, the active test,
   and a *decision tree* for the pending hardware run ("if the log
   shows X → conclusion/next-step A; if Y → B"). A reader must know
   what to do next from this section alone.
2. **Hardware facts** — short bullets, each independently true and
   confirmed on device (label anything derived/unverified).
3. **Working recipes** — proven call sequences worth copying, plus the
   gotchas registry (each entry: symptom → cause → rule).
4. **Dead ends** — what was tried, the verdict in one line, the
   *residual facts* worth keeping, and explicit reopen conditions.
5. **Active investigation(s)** — current hypothesis, evidence, next
   probe. This is the only section allowed to be provisional.
6. **Reference** — device nodes, source/blob boundary, prior art.
7. **Open questions** — numbered, each with known candidate answers.
8. **History index** — one line per finished round, pointing at
   `git log --follow -p docs/PLATFORM_NOTES.md` for the full story.

## Update algorithm (after every hardware round or significant finding)

1. Append nothing as pure narrative. Instead, route the result:
   - confirmed capability → **Working recipes** or **Hardware facts**
   - falsified hypothesis → **Dead ends** (with residual facts) or the
     gotchas registry if it's a codebase trap
   - still open → update **Active investigation** and the **Current
     state** decision tree for the next run
2. Update the **Current state** table/next-test lines — they must never
   describe a previous round as pending.
3. Add one line to the **History index**.
4. Delete any prose the routing made redundant. The git commit message
   carries the round's story; the file carries only its conclusions.
5. Check size (`wc -l`); consolidate if over budget.

## Writing rules (both files)

- Facts over story: "X is true (evidence)" not "we then discovered".
- Every claim carries its evidence class: measured on hardware, read
  from source, derived from symbols/DTS, or assumption (say which).
- Preserve exact identifiers: ioctl names, config symbols, file paths,
  register fields, magic values (193/196-style observations included).
- Dead ends must state what would reopen them, or they'll be retried.
- Decision trees before hardware runs: each flash cycle is expensive;
  the log format should decide between hypotheses without another run.
- Never delete a fact during consolidation — only compress its wording
  or move it to the correct section. History detail may be dropped from
  the file because git retains it; facts may not.

## CLAUDE.md contract

Keep sections: What this repo is (2–3 lines) · Build (commands only) ·
Hardware-test workflow (selector defines, log/LED conventions, what to
ask the human to do) · Key paths · Conventions/gotchas (top 3–5, link
to PLATFORM_NOTES.md for the rest) · Pointers (PLATFORM_NOTES.md, this
skill). Update it only when build/test workflow or a top-tier
convention changes — not per round.
