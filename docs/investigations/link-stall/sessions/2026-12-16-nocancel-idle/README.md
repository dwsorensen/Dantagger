# 2026-12-16: nocancel idle read test (0.3.3, 0.3.4, 0.3.5)

Lab PC (bellamd2), Release 6 at 50 MHz, USB 3 (5000 Mb/s), board idle, no
run started. Step 3 of `runbooks/NOCANCEL.md`:
`DANTAGGER_READ_MODE=nocancel tdcctl read-test 3`.

## Result

**D3XX 1.1.8 does not end zero-timeout reads by itself or with
`FT_AbortPipe`. Letting the board fill them with STATUS replies does (0.3.5:
PASS). The streaming trial (runbook step 4) is ready.**

1. **0.3.3**: four 4 KiB reads submitted (`FT_IO_PENDING`), pipe timeout 0
   `FT_OK`, all four pending for the 3 s hold (as intended). The cleanup then
   hung for good (killed by `timeout` at 30 s; reproduced once more). gdb
   (`gdb-0.3.3-cleanup.txt`): `FT_AbortPipe(0x82)` had **returned**; the main
   thread waited in `FT_GetOverlappedResult(bWait=TRUE)` →
   `FT_W32_WaitForSingleObject(INFINITE)` on an aborted read that never
   completed.
2. **0.3.4** (cleanup polls with deadlines, aborts twice, leaves reads that
   never end to D3XX until close; `trace-0.3.4-close.txt`): no hang. Each
   `FT_AbortPipe` returned `FT_OK` after ~0.7 s. After two aborts **read 0
   ended (`FT_OK`, 0 bytes); reads 1-3 stayed `FT_IO_INCOMPLETE`**. The
   STATUS that followed was written (`FT_OK`), but synchronous reads got
   nothing for 3 s: the three stuck reads still hold the IN pipe. Verdict
   FAIL. `tdcctl` exited normally (`FT_Close` returned).
3. A fresh process afterwards (`status-after.txt`): STATUS OK, stall count
   12 and RESET_USB count 16, both unchanged. Every test here left the
   board healthy.
4. **Why** (disassembly of the bundled `libftd3xx.so.1.1.8`, which has
   debug symbols): `FT_AbortPipe` walks the pipe's transfer list and calls
   `libusb_cancel_transfer` only when the transfer's libusb `status` field
   is neither 0 (COMPLETED) nor 3 (CANCELLED). Transfers seem to be reused
   from a pool without resetting that field, so a pending read whose slot
   last ended normally (or never ran) is skipped. The function then sleeps
   0.5 s (the ~0.7 s per abort seen), sends the FT601 the session abort
   (command 0) and drains the pipe with a 64 KiB read (200 ms timeout). In
   default mode every read expires by itself, which hides this. The
   behaviour is inferred from machine code, not watched with a debugger.
5. **0.3.5** (`read-test-0.3.5.txt`, `trace-0.3.5-close.txt`, 11:33; again
   on the final build, `read-test-0.3.5-final.txt`, 11:38): the teardown
   sent four STATUS commands (`w` x4, `Q 0 FT_OK 4 4`). All four reads ended
   `FT_OK 4096` within 1.1 ms: `reads: 4 full, ... 4 ended at the teardown
   by frames asked for`, `READ TEST (nocancel): PASS`, `STATUS after the
   test: OK`. No abort. `status-after-0.3.5.txt`: STATUS OK, 12 stalls.

## What it means

- With pipe timeout 0, D3XX's abort completes at most one pending read on
  this PC. A streaming run in nocancel mode would end with the IN pipe
  unusable until the device is closed (no STOP reply, no STATUS), and so
  would any automatic recovery built on aborting zero-timeout reads.
- Fixed in 0.3.5 by ending them with data. At the end of a run (or the
  read test) the transport asks the session for one frame per waiting read.
  The session sends that many STATUS commands, and the replies, one 4 KiB
  frame each, fill the reads and are dropped. Nothing aborts the IN pipe,
  so a freeze is also no longer cleared by the teardown. On a freeze the
  FPGA cannot answer, and the reads stay pending until `FT_Close`.

## Files

| File | What |
|---|---|
| `status-before.txt` | `tdcctl status` before (12 stalls) |
| `read-test-0.3.3.txt`, `trace-0.3.3-before-abort.txt` | 0.3.3 run: output up to the hang, trace before the abort |
| `gdb-0.3.3-cleanup.txt` | 0.3.3 reproduction under gdb: all threads' backtraces during the hang |
| `read-test-0.3.4.txt`, `trace-0.3.4-close.txt` | 0.3.4 run: output and the full trace (O open … X close) |
| `status-after.txt` | `tdcctl status` after the 0.3.4 test |
| `read-test-0.3.5.txt`, `read-test-0.3.5-final.txt`, `trace-0.3.5-close.txt` | 0.3.5: PASS twice; the trace of the first |
| `status-after-0.3.5.txt` | `tdcctl status` after the 0.3.5 tests |
