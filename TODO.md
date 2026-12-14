# TODO

## Orchestrate agent: prove (or disprove) that it helps

First eval, 2026-12-13 (`scripts/eval/results/2026-12-13-partial.jsonl` holds 61 of 72 runs, stopped early; the table uses the first 59; Inkling 2 Mini, sandbox on):

| mode                 | passed | mean time |
|----------------------|--------|-----------|
| build                | 18/20  | 207 s     |
| orchestrate          | 17/19  | 373 s     |
| orchestrate-noreview | 18/20  | 156 s     |

Findings:
- **The tasks are too easy to tell the modes apart.** Every task except `py_cli` was solved in all three modes;
  all `py_cli` failures are the eval's fault (see below). Excluding it: build 17/18, orchestrate 17/17,
  orchestrate-noreview 18/18.
- **The reviewer never over-flagged:** 33 approvals, 0 rejections. It also never caught anything, so its value
  is unproven, and it more than doubles the time (373 s vs 156 s without review).
- The only genuine model failure was `py_intervals` in build mode (broke `scheduler.free_slots`); the
  orchestrated runs did not make that mistake. One data point, not a conclusion.
- `orchestrate-noreview` was faster than plain `build` on average.

To do:
- [ ] Fix `py_cli`: the prompt says "rounded to 2 decimals in every format", the hidden test expects
      `south: 3.0`; models print `3.00`. Compare numerically (or state the text format exactly).
- [ ] **Add harder tasks** where the build agent fails a meaningful share of runs, otherwise no comparison is
      possible. Ideas: changes across 5+ files; tasks that need reading a lot of existing code first; bugs that
      only show up in an existing test suite; C++ template/build-system work; tasks with several requirements
      where models tend to forget one; a long-horizon feature split into 4–6 steps.
- [ ] Rerun with ≥3 reps on the harder set; compare build vs orchestrate vs orchestrate-noreview.
- [ ] Decide on the reviewer from data: keep it, make it opt-in, or only run it when verification is absent
      or not a gate. Track false rejections (rejected but hidden check passed) and catches (rejected, revised,
      then passed).
- [ ] If orchestrate does not beat build on the harder set, remove it (it is isolated in `src/orchestrate/`
      plus the `mode` field and the engine hook), or keep only the parts that help (e.g. hermit-run verification).
- [ ] Measure the reviewer calibration (scratchpad experiment: 36/36 correct on planted bugs) on real diffs.

## Housekeeping

- [ ] Images stay in session history and are re-sent every request; consider dropping old images from
      requests after N turns.
- [ ] Clean up sandbox containers left by crashes on startup (they are labelled `org.hermit.pid`).
