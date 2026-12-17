# 2026-12-16: nocancel streaming runs (0.3.5)

Lab PC (bellamd2), Release 6 at 50 MHz, USB 3 (5000 Mb/s), the user's usual
signals and measurement in Dantagger-App 0.3.0 on library 0.3.5, started with
`DANTAGGER_READ_MODE=nocancel DANTAGGER_NO_AUTO_USB_RESET=1
DANTAGGER_USB_TRACE=...` (runbook `runbooks/NOCANCEL.md`, step 4). Four 4 KiB
reads in flight, pipe timeout 0 (reads never expire), polled. Idle check
before: `sessions/2026-12-16-nocancel-idle/` (PASS).

## Result

**No freeze, but a new failure: one DATA frame lost at the host after
277 s, at the moment a read ended with 0 bytes.** The run was too short to
say anything about the freeze; the past freezes came 13-18 min in.

1. **60 s run** (11:42-11:43, `trace-60s-run-close.txt.gz`): clean. 58 807
   reads during the run, all full; 0 part-filled, empty or errors; 240.9 MB
   (~4 MB/s). At the stop the four waiting reads were filled by four STATUS
   replies (`Q 0 FT_OK 4 4`, "4 ended at the teardown by frames asked for").
2. **Long run** (started 11:44:40; `app-log.txt`, `trace-long-run-close.txt.gz`,
   excerpt `trace-long-run-at-failure.txt`): at **11:49:20** the app failed:
   "DATA frame out of order: ... sequence 269571 (expected 269570) records
   before 14531997 (expected 14531943)", 277.2 s and 269 570 frames in.
   Exactly one frame (54 records) is missing. The STOP after the failure was
   answered, and every later command worked until the app was closed at
   12:17. **The link did not freeze.**
3. **The trace at the failure:** full reads every ~1 ms on slots 0-3, then
   `11:49:20.499389 C 3 FT_OK 0 4096`, a read that ended **with 0 bytes**
   (lived 4.1 ms). It is the only one in the run: "reads: 269576 full, 0
   ended part-filled, 1 ended empty, 0 errors; 1104.2 MB". With pipe timeout
   0 a read should never end empty. The next reads (slots 0-3 at .5004-.5048)
   were full, and the session found sequence 269571 where 269570 belonged.
4. **The FPGA's view** (`status-after.txt`, 12:2x, app closed): last run
   269 578 DATA frames, 14 532 303 records, **dropped 0, FIFO max 180**;
   **stall count still 12**, longest self-ending wait still 8.03 ms. The
   FPGA counts a frame as sent only after the FT601 has accepted all of its
   1024 words (`tdc_engine.sv` `S_TX_DONE`). So **the FT601 accepted frame
   269570 and the host never received it.** There was no back-pressure.

## What it means

- The loss is on the FT601 → USB → D3XX side, and it coincides with the
  only empty read completion. Either the FT601 ended a 4 KiB read session
  without data (a zero-length packet) and the frame's data went nowhere, or
  D3XX/libusb completed a transfer that carried the frame as 0 bytes. Which
  one needs a usbmon capture (sudo; the user starts it) of a run like this.
- In every earlier run (default and stress), the host's frame count matched
  the FPGA's exactly, including the two freezes (`astra_report.md`). Those
  modes end reads by timeout all the time, and no frame was ever lost. With
  reads that never expire, one frame was lost in 4.6 min. So the change of
  read pattern (one 4 KiB session per read, four queued, no expiry) produced
  it or exposed it.
- **Link to the freeze (hypothesis, not shown):** both events happen at a
  frame boundary in the FT601's IN session handling. Each D3XX read sends the
  FT601 a session start for its length (12-15 usbmon: one per read). The
  freeze would be the FT601 losing permission to send the next frame; this
  loss would be the FT601 (or D3XX) closing a session without its frame.
- The trial's question, whether the freeze happens without read expiries,
  is still open. Nocancel cannot run long enough to answer it until a lost
  frame no longer ends the run.

## Files

| File | What |
|---|---|
| `app-log.txt` | Dantagger-App event log, 11:42-12:17 (both runs) |
| `trace-60s-run-close.txt.gz` | USB trace of the 60 s run (last 20 000 events, at close) |
| `trace-long-run-close.txt.gz` | USB trace of the long run, at close (holds 11:49:10-12:17) |
| `trace-long-run-at-failure.txt` | Its header and the events from 11:49:20.490 on |
| `status-after.txt` | `tdcctl status` after the app was closed |
