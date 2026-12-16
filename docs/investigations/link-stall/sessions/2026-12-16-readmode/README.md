# 2026-12-16: read-mode test (lab PC, USB 3)

What ran:

- Dantagger 0.3.2 with `DANTAGGER_READ_MODE` (runbook
  `../../runbooks/READ_MODE_TEST.md`), run by the lab PC's agent.
- **The user cut the procedure down**: "I just want to try running it in
  stress and nocancel mode and see visually if there's a difference. We
  don't need 6GB logs." So there was no usbmon capture. The app trace, the
  probe and status were kept.

Result:

- `read-test`: D3XX ignored stress's 10 ms pipe timeout (reads ended at
  ~81 ms).
- **nocancel hung in `FT_ReadPipeAsync`** (D3XX `acquire_pipe_slot`) and
  never ran.
- Stress run 1: **no freeze in 1962 s**, with 8.4x the part-filled and 11x
  the empty read endings of 12-15.
- Stress run 2: **froze at 1065.3 s**, with 63-64 of 64 reads waiting.
- **The PC's read pattern is not the trigger.**
- Probe: step 1 (a fresh reopen) failed; **step 2 (FT_AbortPipe)
  recovered**.
- Field 118 rose to 8.03 ms during run 2; when exactly is unknown.

Read `STRESS-2-REPORT.md` first, then `NOTES.md`.

Files:

| File | What |
|---|---|
| `STRESS-2-REPORT.md` | The freeze in stress run 2: timeline, read pattern, conclusions |
| `NOTES.md` | The day's log: read-tests, the nocancel hang, stress run 1 |
| `read-test-*.txt` | `tdcctl read-test` in each mode (nocancel: the hang) |
| `gdb-nocancel.txt` | Stacks of the nocancel hang |
| `probe-0-preexisting.txt` | Probe at the start of the day (no live stall: it recovered at step 1) |
| `status-before.txt`, `status-after-stress-1.txt` | Stall count 11 before and after run 1 |
| `stress-1-trace-header.txt`, `stress-2-trace-close-header.txt` | Read statistics of each run |
| `stress-2-app.txt`, `stress-2-probe.txt` | App log and probe for the run 2 freeze |
| `stress-2-trace-at-stall.txt.gz` | The trace's automatic dump 1 s after the data stopped (last 20 000 FTDI calls) |
