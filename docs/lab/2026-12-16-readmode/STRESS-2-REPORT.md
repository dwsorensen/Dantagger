# Stress run 2: freeze at 1065 s (2026-12-16, lab PC)

Dantagger 0.3.2, app 0.3.0, Release 6 (0x54440006), FT601 at 50 MHz and USB 3.
Lighter procedure at the user's request (see `NOTES.md`): no usbmon capture.
Evidence: the app log, the app's USB trace (its automatic dump when the data
stopped, and the dump at close), `tdcctl stall-probe`, and the FPGA's stall
record.

## Short version

> **Stress mode froze too:** at **09:57:58.526**, **1065.3 s** after START
> (1 032 686 DATA frames, 3.97 MB/s). Stress run 1 ran 1962 s with no freeze.
> Default mode froze at ~300 s (12-14), ~777 s (overnight 12-15/16) and 1009.5 s
> (12-15). **Stress makes no visible difference to when it freezes**, despite
> 8.4x the part-filled and 11x the empty read endings.
> **The PC's queue was full when the data stopped:** 63-64 of 64 reads of
> 256 KiB were waiting. So the "queue runs dry" lead from run 1 is refuted too.
> **Probe: recovered at step 2 (FT_AbortPipe).** Step 1 (a fresh process
> opening the FT601 with new reads) brought nothing, and STATUS got no answer
> after it. This confirms the reading of 12-15: an abort of the IN pipe clears
> the freeze; a reopen does not.

## Timeline

| Time | Event | Source |
|---|---|---|
| 09:40:08 | App started: stress mode confirmed (`read mode stress: up to 64 x 256 KiB ... 1562 us apart`), `DANTAGGER_NO_AUTO_USB_RESET=1`. Stall count 11 | `stress-2-app.txt` |
| ~09:40:15 | START (1065.3 s before the 2 s watchdog at ~09:58:00.5) | app log |
| up to 09:57:58.5 | Steady streaming: ~25 read completions with data per 100 ms in the last 1.5 s, no slowdown; 63-64 reads waiting all along | trace |
| **09:57:58.526** | **Last data** (a 12 288-byte read, slot 1, FT_OK) | trace |
| 09:57:58.5-09:58:00.5 | 785 reads ended FT_TIMEOUT with 0 bytes, each resubmitted at once: **the PC kept asking**, 63-64 reads waiting the whole time | trace |
| 09:57:59.533 | The trace's automatic "no data for 1 s" dump (`stress-2-trace-at-stall.txt.gz`) | trace |
| 09:58:00.5 | App's 2 s watchdog; STOP, then STATUS, no answer | app log |
| 09:58:08 | App logs "THE TDC DEVICE FAILED ... nothing at all arrived from the board" | app log |
| 10:12:58 | App closed by the user (trace dump at close) | app log, trace |
| 10:13:20 | `stall-probe`: step 1 (reopen, listen 3 s): 0 bytes, **STATUS: no answer** | `stress-2-probe.txt` |
| 10:13:27.3 | Step 2: FT_AbortPipe(0x82): FT_OK; listen 0 bytes; **STATUS answered**: recovered at step 2 | probe |
| 10:13:30 | Stall record: **12 stalls; the last lasted 929 s and then ended** | probe |

The FPGA's 929 s runs from the last data (09:57:58.5) to the probe's
FT_AbortPipe (10:13:27.3): 928.8 s. The two clocks agree.

## Measured read pattern

From the trace's statistics at close (`stress-2-trace-close-header.txt`):

| Run | Mode | Streamed | Part-filled endings/s | Empty endings/s | Rate | Froze? |
|---|---|---|---|---|---|---|
| 12-15 | default | 1009.5 s | 33.1 | 44.8 | ~3.9 MB/s | yes, at 1009.5 s |
| 12-16 run 1 | stress | 1962 s | 276.7 | 508.5 | 3.98 MB/s | **no** (user stopped it) |
| 12-16 run 2 | stress | 1065 s | 278.0 | 506.9 | 3.97 MB/s | **yes, at 1065.3 s** |

Stress has streamed 3027 s in all with one freeze. Default mode froze after
~300, ~777 and 1009.5 s (those are the times known; the overnight time is from
its frame count, 753 743 frames at ~970 frames/s). Two stress runs cannot show a
small difference in the rate, but **an 8-11x change in read endings did not make
the freeze 8-11x more frequent**, as a per-ending trigger would.

## What this rules out, and what it points to

1. **Read endings are not the trigger** (part-filled or empty). Run 1 already
   said so; run 2 shows stress freezes on about the same timescale as default.
2. **An empty queue is not the trigger.** At the last data the PC had 64 reads
   waiting (63 a moment later, as one completed and was resubmitted). It kept
   63-64 waiting through the next 2 s. Run 1's clean 33 min was chance.
3. **It is not the app's process or its D3XX session.** The probe's step 1 is a
   new process with a new handle and new reads, and it got nothing (STATUS
   unanswered). Only FT_AbortPipe on endpoint 0x82 brought data back.
   Dantagger's own comment on FT_AbortPipe calls it "also the FT601's session
   abort", so the stuck state that survives a reopen is most likely in the
   FT601's IN pipe. **The probe's VERDICT text for step 2 ("FTDI's library or
   the PC's USB stack ... the FT601 was able to send") does not fit a recovery
   where step 1's fresh session failed; it should be reworded.**
4. **A new sign before this freeze.** The FPGA's "longest earlier wait for the
   FT601 that ended by itself" is now **8.03 ms**. Until stress run 1 ended it
   was 2.36 µs in every record. So during run 2, before the freeze, the FT601
   once refused data for 8 ms and then recovered by itself. It is the first
   near-miss recorded. Whether one happens before every freeze is open; the
   firmware does not say when it happened.
5. Cost of the freeze: the FPGA dropped 48 850 events and filled its FIFO
   (FIFO max 16 385). The STOP sent during the stall discarded 2 DATA frames
   and 16 387 records.

## Suggestions (not acted on)

- The trigger is not the PC's read pattern. Look again at the FT601 / firmware
  side, with what the FPGA sees before a freeze (the 8 ms near-miss suggests a
  bus recorder could catch a lead-up).
- **Recovery is known and quick:** FT_AbortPipe(0x82) after ~2 s of silence
  would end a freeze in seconds instead of failing the run. The user decided on
  12-15 against automatic recovery for now; this is the data for when that is
  reconsidered.
- nocancel mode still needs its fix (see `NOTES.md`) before it can be tried,
  but with endings ruled out it is less likely to matter.

## Files (this folder)

| File | What |
|---|---|
| `STRESS-2-REPORT.md` | this report |
| `stress-2-probe.txt` | the probe, full status and stall record |
| `stress-2-app.txt` | the app log for this run |
| `stress-2-trace-at-stall.txt.gz` | the app trace's automatic dump 1 s after the data stopped (last 20 000 calls, 09:57:46.8-09:57:59.5) |
| `stress-2-trace-close-header.txt` | the header of the trace at close, with the read statistics |

The full traces (1.4 MB each) stay on the lab PC in `~/readmode/stress-2/`.
