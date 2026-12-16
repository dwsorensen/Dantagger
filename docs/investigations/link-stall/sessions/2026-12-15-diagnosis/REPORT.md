# Link-stall diagnosis: 2026-12-15, lab PC

Run per `docs/STALL_DIAGNOSIS.md` (Dantagger 0.3.1, app 0.3.0, firmware
Release 6, design 0x54440006, FT601 FIFO clock 50 MHz). Folder:
`~/stall-20261215-1233`.

## Short version

> Froze at **12:51:59.593** after **~16.8 min** (1009.5 s after START,
> 960 983 DATA frames) at a steady **~3.9 MB/s** over USB.
> Probe: **recovered at step 5 (RESET_USB)**; steps 1-4 (reopen, FT_AbortPipe,
> FT_FlushPipe, USB port reset) brought nothing back.
> Capture + app trace: **the PC kept asking** (8 reads pipelined, timing out
> every 100 ms, until the app's 2 s watchdog gave up); the FT601 answered none
> with data. Its OUT direction kept working. No USB errors linked to the stall
> (the only EPIPEs are the same open-time ones a healthy board shows).
> **Verdict: the stuck state is inside the FT601, most likely its FIFO
> (FPGA-facing) side.** The probe, the capture, the app trace and the FPGA's
> stall record all agree.

## Timeline

| Time | Event | Source |
|---|---|---|
| 12:33:33 | usbmon capture started (tcpdump, bus 2, FT601 device 18, 5000 Mb/s) | capture.log |
| 12:35:04 | App started with `DANTAGGER_USB_TRACE` and `DANTAGGER_NO_AUTO_USB_RESET=1`; connected, Release 6, 50 MHz. Stall record at connect: 6 earlier stalls | app.txt |
| ~12:35:12 | START (1009.5 s before the failure) | app.txt |
| 12:51:29-12:51:58 | Steady ~3.91 MB/s per second, no slowdown | capture |
| **12:51:59.593** | **Last data from the FT601** (253 952 bytes, slot 0); the capture and the app trace agree to the microsecond | capture, Trace/ |
| 12:51:59.6-12:52:01.7 | App keeps 8 reads in flight; every one ends FT_TIMEOUT (100 ms) with 0 bytes | Trace/ |
| 12:52:01.730 | App's watchdog: no frames for 2 s, reads ended; STOP sent (OUT transfer completed OK on USB) | Trace/, capture |
| 12:52:06.744 | STATUS sent (OUT OK); no answer within 3 s | Trace/, app.txt |
| 12:52:09 | App logs "THE TDC DEVICE FAILED ... nothing at all arrived from the board" | app.txt |
| ~12:54 | LEDs: **1 and 4 on, 0 and 7 blinking out of phase** (stall display), all others off | user |
| 12:54:47-12:54:50 | App closed (one OUT command OK, 110 single reads all FT_TIMEOUT); trace written on close | Trace/ |
| 12:55:44 | `tdcctl stall-probe` started | probe.txt |
| 12:55:44-12:55:57 | Steps 1-4: 3 s listen each, 0 bytes | probe.txt |
| 12:55:58.13 | Step 5 RESET_USB: FT601 leaves USB, back at 12:55:58.53 as device 19 | probe.txt, devices.log |
| 12:56:01.764 | STATUS answered: **recovered at step 5**. Stall record: 7th stall, **228 s**, ended | probe.txt |
| 12:56:24 | Capture stopped (Ctrl-C), 323 506 packets, 0 dropped | capture.log |

The FPGA's stall length (228 s) matches the capture's gap from the last data
to RESET_USB (12:51:59.593 to 12:55:47.8/12:55:58: 228.2 s).

## The probe (A)

`probe.txt`: `RECOVERED at step 5: RESET_USB` with the verdict "Only resetting
the FT601 chip (RESET_USB) brought data back: no PC-side or USB-level remedy
did. The stuck state is inside the FT601 beyond what USB can reset, most
likely on its FIFO (FPGA-facing) side."

The runbook's next step for this row: **firmware, a bus recorder in the FPGA
(Release 7) to catch the last FT601 bus cycles before the stall.**

## The capture and the app trace (B)

- **The PC never stopped asking until it gave up.** From the last data to the
  app's watchdog (2.1 s) the app had 8 reads of 256 KiB pipelined, each
  re-submitted after its 100 ms timeout. 241 reads were submitted on 0x82 in
  the first 10 s of the gap. After the watchdog the app stopped streaming, as
  designed.
- **The FT601's OUT direction kept working.** Every PC-to-FPGA command in the
  gap completed OK on USB (12:52:01.73, 12:52:06.74, 12:54:47.86), and the
  FPGA's record says it read commands during the stall. Nothing came back
  IN.
- **The USB link itself stayed up.** The device stayed bus 2 device 18 at
  5000 Mb/s throughout (`devices.log`, every 30 s) until RESET_USB took it off
  the bus. The probe's USB port reset (step 4) re-enumerated it cleanly, and it
  still sent nothing.
- **USB errors: none linked to the stall.** 30 EPIPE on ep 0x80 (control),
  all in bursts of 6 at device opens: 12:35:04 (app), 12:55:44, 12:55:54 and
  12:55:58 (probe). The healthy rehearsal shows the same burst at open
  (`rehearsal/`), so this is FTDI's library at open time, not the stall.
- **The stall was sudden.** No drop in rate in the 30 s before; the FPGA's
  longest earlier wait for the FT601 that ended by itself was 2.36 µs.

## Stall record (FPGA)

Before (`status-before.txt`, 12:2x): 6 stalls, the last 30.2 s and never
ended; RESET_USB requested 10 times.

After (`probe.txt`): **7 stalls; the last lasted 228 s and then ended (data
moved again); a DATA frame was waiting, none of it sent yet; 960 983 DATA
frames into the run; the PC sent data during it.** RESET_USB requested 12
times. Run counters: events 2 402 719, dropped 939, FIFO max 16 385 (the FPGA
filled its FIFO while it could not send).

## Things that did not match the runbook or need a fix

1. **`usb_capture_summary.py` misdates the stall and reports false gaps.** It
   counts as data only 0x82 reads that complete `ok`. On this link almost all
   data arrives in reads that end ENOENT (cancelled by FTDI's library) with
   bytes in them: 79 159 cancelled vs 1 629 ok, 3.9 GB in all. So
   `summary.txt` puts the last data at 12:51:58.891 (true: 12:51:59.593),
   says the PC was asking "12 %" of a 242.9 s gap, and lists gaps of 4.7-8.7 s
   during the run that were not gaps (counting every completion with bytes,
   no gap over 1.51 s exists before the stall, and the 1.5 s ones are at
   12:35:04-12:35:12, before START). The numbers in this report are from all
   completions with bytes. The summary's code should count `e.length > 0`
   regardless of status.
2. **4 KiB on USB during probe step 2 that the probe reported as 0 bytes.**
   At 12:55:47.822, just after FT_AbortPipe, a cancelled 64 KiB read
   completed with 4096 bytes on the wire, but the probe printed "listened
   3.0 s: 0 bytes". Nothing else arrived until RESET_USB. Probably a leftover
   buffer flushed by the abort, which D3XX did not hand to the reader. It does
   not change the verdict (no data flowed after it), but the probe should
   count it, or say why not.
3. **The trace folder.** `usb_capture.py` creates the folder as root, so the
   app (running as the user) could not create its trace folder inside it, and
   its automatic "no data for 1 s" dump at the stall was lost. Fixed during the
   run with `sudo chown -R qittlab: <folder>` before closing the app, and the
   close dump (`Trace/usbtrace-...-close.txt`, last 20 000 calls,
   12:49:57-12:54:50) was saved. The runbook should have the capture chown
   the folder to the invoking user (`SUDO_UID`), or create `trace/` writable.
   (`trace/`, lower case, empty and root-owned, is unused: the app was started
   with `.../Trace`.)
4. **sudo needs a password on this PC** (`sudo -n` fails, and `! sudo -v` in
   Claude Code has no terminal). The capture was run by the user in their own
   terminal, as the runbook allows.
5. **USB 3, not USB 2.** The FT601 enumerated at **5000 Mb/s** throughout;
   the runbook expects 480 Mb/s on this PC. It still stalls at USB 3.
6. **Paths.** The repositories are `~/git/Dantagger` and
   `~/git/Dantagger_App` here, not `~/dws/...`.
7. **GPX2 PARITY "DIFFERS"** (PARITY pin 1, readback parity 0) in every status
   today, before and after. The configuration read back correctly; probably
   unrelated.
8. **Board state now:** recovered (STATUS OK), run stopped, but **LCLKIN left
   at 250 MHz** (the app's teardown could not switch it off during the stall).
   The next connect or measurement sets it again.

## Files (all in `~/stall-20261215-1233/`)

| File | What |
|---|---|
| `REPORT.md` | this report |
| `probe.txt` | the whole probe output, VERDICT and full status |
| `summary.txt` | `usb_capture_summary.py --trace Trace --at 12:52:07` (see note 1) |
| `app.txt` | the app's log for this run |
| `status-before.txt` | `tdcctl status` before the run (step 1) |
| `Trace/usbtrace-20261215-125450-pid327349-2-close.txt` | Dantagger's transfer trace (20 000 calls, written at close) |
| `devices.log`, `capture.log`, `meta.json` | the capture's metadata |
| `rehearsal/` | step 2: rehearsal probe (PASS) and the 30 s test capture |
| `usbmon.pcap00` | raw capture, 27 MB (keep until told otherwise) |
