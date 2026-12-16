# Read-mode test, lab PC: notes (2026-12-16)

Dantagger 0.3.2 (e98aeef), installed into ~/.local; app 0.3.0 loading library 0.3.2.
Lab PC, FT601 at USB 3 (5000 Mb/s), FIFO clock 50 MHz, Release 6.
Working copies on the lab PC: `~/readmode/` (the app trace goes to
`~/readmode/stress/`).

## Summary (for the next agent)

1. **The runbook was not followed as written: the user overrode it** (below).
   No usbmon capture; a visual stress vs nocancel comparison.
2. `read-test`: default OK (~100 ms D3XX expiry); stress OK but **D3XX
   ignored the 10 ms pipe timeout** (idle reads ended at ~81 ms; the stress is
   the staggering only).
3. **nocancel does not work: it hangs before any read is queued in full.**
   gdb: `FT_ReadPipeAsync` blocks in D3XX's `acquire_pipe_slot`
   (`ftd3xx_library.c:739`) inside `D3xxTransport::begin_pipelined_reads`.
   D3XX seems to hold fewer async slots per pipe than 64; with pipe timeout 0
   and an idle board no slot ever frees. **Fix needed in Dantagger before the
   nocancel run** (queue no more reads than D3XX has slots, or queue only when
   one is free; find D3XX's slot count). `gdb-nocancel.txt` has the stacks.
4. **Stress run 1 (09:05-09:38): no stall in ~33 min** (1962 s streaming at
   3.98 MB/s, the 12-15 rate), against default-mode stalls at ~5 min (12-14)
   and 1009.5 s (12-15). FPGA stall count unchanged (11), 0 dropped, FIFO max
   69. Measured dose (app trace): **276.7 part-filled endings/s (8.4x the
   12-15 baseline of 33.1) and 508.5 empty/s (11x, baseline 44.8)**, 543 000
   part-filled endings in all where default mode stalled after ~20 000-40 000.
   **So the hypothesis is refuted: read endings (part-filled or empty) are
   not the trigger.**
5. ~~New lead: the deep queue (64 reads) prevents the stall~~. **Refuted by
   run 2** (item 6): the queue was full when it froze.
6. **Stress run 2 (09:40-09:58): froze at 1065.3 s** (09:57:58.526), about
   when default mode freezes. Report: **`STRESS-2-REPORT.md`**. Key facts:
   - 278.0 part-filled/s, 506.9 empty/s (same dose as run 1);
   - **63-64 of 64 reads were waiting when the data stopped**, and the PC kept
     asking (785 empty FT_TIMEOUT reads in 2 s, all resubmitted);
   - **probe recovered at step 2 (FT_AbortPipe)**; step 1 (fresh process,
     new reads) got nothing and STATUS was unanswered. So the stuck state
     survives a reopen and an IN-pipe abort clears it;
   - stall 12, 929 s (last data to the probe's abort); 48 850 events dropped;
   - **first near-miss on record:** the FPGA's longest self-ending wait for the
     FT601 went from 2.36 µs (still so after run 1) to **8.03 ms** during run 2.

   **Conclusion: the PC's read pattern (endings, depth) is not the trigger.**
7. FPGA stall count: 7 after the 12-15 diagnosis, 11 at the start today (4
   more stalls overnight, ended by app reconnects' automatic RESET_USB).

The 12-15 diagnosis report is in `../2026-12-15-stall-diagnosis/`.

## Deviation from docs/READ_MODE_TEST.md (user's decision)

**The user overrode the runbook's procedure** (2026-12-16, ~08:55): "I just
want to try running it in stress and nocancel mode and see visually if
there's a difference. We don't need 6GB logs." Agreed plan:

- **No usbmon capture** (no sudo, no 6 GB ring), so there is no
  `usb_capture_summary` and no measured part-filled/empty endings per second.
- No fixed 30 min / 60 min schedule: the user runs the app in stress mode and
  in nocancel mode and compares by eye (does it freeze, and how soon).
- Kept, because they are cheap: `DANTAGGER_NO_AUTO_USB_RESET=1`, the app's
  `DANTAGGER_USB_TRACE` (a few MB), `tdcctl stall-probe` on each freeze, and
  `tdcctl status` before and after (FPGA stall count).
- Kept: step 2 (`tdcctl read-test` in each mode, board idle).

## Log

- 08:59:43 Board reported stalled by the user, app closed. `stall-probe`
  (`probe-0-preexisting.txt`): RECOVERED at step 1 (reopen, nothing sent).
  Probably not a live stall: the FPGA's last stall (the 11th, 33.7 s, 753 743
  frames into a run) had already ended with RESET_USB (count 16; 12 on
  12-15 after the diagnosis), so an earlier app reconnect without
  DANTAGGER_NO_AUTO_USB_RESET had likely reset it. Stall count since
  12-15: 7 -> 11.
- `status-before.txt`: 50 MHz, 0x54440006, STATUS OK, 11 stalls.
- read-test default: "D3XX ended idle reads after about 100 ms by itself";
  STATUS OK.
- read-test stress: "D3XX ignored the 10 ms pipe timeout: idle reads ended
  after about 81 ms; the stress comes from the staggered submissions only";
  STATUS OK.
- **read-test nocancel: HUNG.** It printed the mode line and nothing else for
  60 s; killed by `timeout 60` (SIGTERM). No tdcctl left running. Then
  `tdcctl status`: STATUS OK, stall count still 11 (not a board stall: a
  host-side hang). Runbook step 2 says: stop and report.
- 09:02:53 nocancel read-test rerun, line-buffered (`read-test-nocancel-2.txt`):
  same hang, killed after 20 s. "holding N reads" never printed, so the hang is
  inside `begin_pipelined_reads`.
- 09:0x nocancel read-test under gdb, interrupted after 10 s (`gdb-nocancel.txt`):
  main thread blocked in **`FT_ReadPipeAsync` -> `acquire_pipe_slot`
  (libftd3xx/ftd3xx_library.c:739, pthread_cond_wait)**, called from
  `D3xxTransport::begin_pipelined_reads`, while queueing a 4096-byte read.
  D3XX appears to limit how many async reads a pipe may have outstanding,
  and fewer than nocancel's 64. With pipe timeout 0 and the board idle, no
  waiting read ever ends, so no slot frees and the submission waits forever.
  Stress (also 64 reads) passes because D3XX ends idle reads at ~81 ms,
  which frees slots. **nocancel cannot start its reads on an idle board;**
  the app would likely hang the same way if it begins its reads before data
  flows. Needs a fix in Dantagger (depth no more than D3XX's slot count, or
  submit only while slots are free) before the nocancel run.
- After: tdcctl status OK, stall count unchanged.

## Stress run (app, visual)

- 09:05:36 app started with DANTAGGER_READ_MODE=stress, DANTAGGER_USB_TRACE=~/readmode/stress,
  DANTAGGER_NO_AUTO_USB_RESET=1; log confirms "read mode stress: up to 64 x 256 KiB streaming
  reads, submitted 1562 us apart, pipe timeout 10 ms". Stall count at connect: 11.
- ~4 min in: no stall (user).
- 09:22 ~1000 s of streaming in: no stall (user). For comparison, default mode froze at
  1009.5 s on 12-15 and after ~5 min on 12-14. The runbook predicted 1-2 min if the hypothesis held.
- 09:38 ~1940 s (32 min) of streaming: no stall (user). Past the runbook's 30 min stress limit,
  and past every default-mode stall seen (longest: 1009.5 s on 12-15).
- 09:38:43 user stopped the run and closed the app. **No stall in ~33 min** (1962 s of
  streaming, from the read counts).
- App log: no warnings or errors after connect (`data/logs/dantagger-2026-12-16.log`).
- **Measured dose** (app trace header, `stress-1-trace-header.txt`; the full 1.4 MB trace stays in
  `~/readmode/stress/` on the lab PC): 0 full, **542 839 ended part-filled (276.7/s)**,
  **997 613 ended empty (508.5/s)**, 0 errors; 7811.1 MB (~3.98 MB/s, the same rate as 12-15);
  reads lived 81.5 ms (median). Baseline 12-15 (default mode): 33.1 part-filled/s, 44.8 empty/s.
  So stress gave **8.4x the part-filled endings and 11x the empty ones**.
- `status-after-stress-1.txt`: STATUS OK, **stall count still 11** (no silent stall), run
  dropped 0, FIFO max 69 (12-15 default run: FIFO max 188 before the stall).
- **Reading:** if each part-filled ending carried a fixed chance of a stall, the default mode's
  ~20 000-40 000 endings per stall (33/s for 5-17 min) predict ~15-25 stalls in 543 000 endings.
  There were none. **Part-filled (or empty) read endings are not the trigger.** Stress mode's
  other difference is depth: 64 reads of 256 KiB queued (16 MiB waiting) against default's 8
  (2 MiB). Lead: the stall may need the PC's queue to run dry or nearly so; a deep queue would
  prevent it. One run only: the user is doing a longer stress run next.
