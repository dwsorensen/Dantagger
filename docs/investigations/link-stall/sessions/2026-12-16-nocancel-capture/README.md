# 2026-12-16/17: nocancel runs under a usbmon capture (0.3.6): no freeze in ~20 h

Lab PC (bellamd2), Release 6 at 50 MHz, USB 3. Dantagger-App 0.3.0 on
library 0.3.6, `DANTAGGER_READ_MODE=nocancel DANTAGGER_NO_AUTO_USB_RESET=1
DANTAGGER_USB_TRACE=~/nocancel-O3Tgdd/run-capture`, one app process
(pid 600565) from 12-16 12:30:05 to 12-17 09:05:42. Capture: `sudo python3
tools/usb_capture.py --out ~/nocancel-capture` (tcpdump, snaplen 96, ring of
20 x 100 MB), started 12-16 12:29:42. Notes written 12-16 13:08 (run in
progress) and 12-17 09:10 (after the user closed the app). The user: counts
were at 0 for much of the night and morning, a real experimental effect.

## Result

**No freeze in any nocancel run: ~69.7 M reads, ~285 GB, ~20 h of
streaming.** In the default read mode the board froze after 5-18 min
(0.3-1 M frames), every time it was run long enough. The cost: **15 DATA
frames lost at the host**, one per ~4.6 M reads (one every ~1.5 h), each
24-57 records. 0.3.6 marked each as an overflow and the run went on.

| Run | Time | Reads (full) | Data | Lost frames (= reads ended `FT_OK` with 0 bytes) | End |
|---|---|---|---|---|---|
| 1 | 12-16 ~12:30 - 14:07:16 (~97 min) | 5 668 000 | 23.2 GB | 3 (12:41:55, 13:10:55, 13:32:33; 55, 57, 54 records); 15 events dropped until the time context came back | stopped by the user |
| short runs | 14:07 - ~14:41 | 14 runs, 1.4k - 437k reads each (802 858 in all) | 3.3 GB | 0 | 13 stopped normally; one ended by a USB disconnect, see below |
| 2 | 12-16 ~14:41 - 12-17 09:05:41 (66 250 s, 18.4 h) | 63 211 589 | 258.9 GB | 12 (17:45 - 06:47, at irregular intervals of 5 min to 3 h; 24-30 records each); 2 events dropped | stopped by the user |

Every lost frame matched one read that ended `FT_OK` with 0 bytes (trace
notes: 3 and 12 "ended empty"; lived ~4.1 ms, a normal lifetime), and no
read ended part-filled or with an error. The banners all read "N EVENTS
WERE LOST (the FPGA event FIFO overflowed...)": that is the generic
overflow text; the run-end log lines (`lost_frames`) say they were frames
lost at the host.

Reads per second were the same overnight (~954/s in run 2, ~977/s in run 1,
~4 MB/s): with no counts the FPGA still sends a frame per ~1 ms of markers,
so the idle night exercised the link as hard as the day.

## The lost frames: on the wire they arrived

The first loss (12:41:55) fell in `usbmon.pcap02` (12:39:21-12:43:57, saved
to `~/nocancel-loss-1241/` before the ring overwrote it; the ring now holds
only 12-17 07:35-09:06, after the last loss):

- 268 820 IN (0x82) completions, **all full 4096 bytes, status 0**: no empty
  or short completion in the file.
- DATA frame sequence numbers are contiguous around 12:41:55
  (`window-124150-124202.txt`), apart from the capture's own holes.
- The capture drops records itself (9 holes of 1-36 frames, up to ~35 ms).
  At each hole the session-command counter skips by exactly as many as the
  sequence numbers (`scan-pcap02.txt`), and the counter-minus-sequence
  offset stays at 18 through the whole file (`offset-pcap02.txt`): one
  session command per frame on the wire, no read that got no frame.

So the frame crossed the cable and reached the PC's USB controller, and the
read that should have returned it ended with 0 bytes: **the frame is lost
inside the host software, most likely in D3XX** (the library's read loop
copies what `FT_GetOverlappedResult` reports). The FPGA side agrees with the
12-16 lost frame (FPGA count, dropped 0, no stall). The other 14 losses had
no capture; they had the same signature in the trace counts.

## 14:07 - 14:41: reconnects, a RESET_USB, a USB disconnect

From the app log, the traces and the kernel log (not yet explained by the
user):

- 14:24:45 and 14:27:55: the app reconnected (same process); short runs in
  between were clean.
- 14:30:44: RESET_USB on request (app "Reset USB link"); the FT601
  re-enumerated as device 24 (kernel log).
- 14:30:50 - 14:31:29: a run, 49 786 full reads. **The trace then holds
  nothing for 10 s**: the last completion is at 14:31:29.078 and the next
  event is at 14:31:39.574, when the kernel logged "USB disconnect, device
  number 24" and the four waiting reads ended `FT_DEVICE_NOT_CONNECTED`. In
  those 10 s no read gave up waiting (no `W` event, no 1 s gap dump) and the
  2 s watchdog did not fire, so the receive thread did not get back to the
  read loop. Why is open (a blocked call in D3XX, or the receive thread
  blocked elsewhere).
- 14:31:41: device 25 enumerated; the board came back **not set up** with
  power-up comparator values (-0.1004 V, 2575 ohm), so the FPGA had been
  reconfigured (reset or power cycle). The app set it up and the run went
  on; at 14:40:20 another reconnect, and run 2 started at ~14:41.
- After the reconfiguration the FPGA's stall count restarted at 0 (no stall
  warning on the 14:40 connect). A `tdcctl status` after run 2 would say
  whether the FPGA saw any stall (or a long FT601 wait, field 118) during
  it: see below. The user confirmed (12-17) that they unplugged / reset the
  board around 14:31; the 10 s silence is that, not a host fault.

## The FPGA after run 2 (`status-after.txt`, 12-17 ~09:20)

- `run: stopped, records 1688773111 in 63211595 frames, events 111252660,
  dropped 0, FIFO max 1013`: the FPGA sent every frame of the 18.4 h run
  (63 211 595 DATA frames; the host's reads account for all but the 12
  lost), dropped no event, and its event FIFO never got past 1013 of 8192.
- `link stalls: none since the FPGA was configured (longest TXE wait
  55.465 ms)`: no stall since the 14:31 reconfiguration, but **the FT601
  once refused data for 55 ms** and then took it again. That is the longest
  self-ending wait on record (12-11: 0.544 ms; 12-15/16: 2.36 us; after the
  12-16 stress freeze: 8.03 ms). When it happened is not recorded. It ties
  in with FIFO max 1013 (55 ms of events at the day's rates), and it ended
  by itself: in nocancel mode the FT601's hold-ups recover.
- Comparators, GPX2 and LVDS as the user left them; GPX2 readback verified.

## What it means

- **The freeze is tied to how the host reads, not to the FPGA, the cable or
  the FT601 alone.** Same board, firmware, PC, cable and data rate; only the
  read pattern changed, and ~80 freezes' worth of streaming (at the default
  mode's 5-18 min) passed with none. The probability of that with an
  unchanged freeze rate is negligible.
- What the nocancel mode changes at once: no read expiry (pipe timeout 0,
  so D3XX never ends a read by timeout), 4 x 4 KiB reads instead of 8 x
  256 KiB, polling instead of a blocking wait, and no abort while running.
  Which of these matters is not isolated. The 12-16 stress result (8x the
  read expiries, one freeze in 3027 s) argued against a simple per-expiry
  trigger, but a read ending by timeout part-way through a frame, or the
  read size, remain candidates.
- **The lost frame is a separate, rarer D3XX defect** in this read mode:
  ~1 in 4.6 M reads, ~50 events each time at the day's rate. Data is
  marked, not silently wrong (every delivered event matched in the
  simulated test).
- Practical: nocancel with 0.3.6's gap handling streams for a day, with a
  marked loss of a few dozen events every hour or two, against a freeze
  that ended the run in 5-18 min.

## Method notes

- One D3XX read in nocancel = one URB on 0x82 (4096 bytes) and one 20-byte
  session command on 0x01: `<counter u32> 0x82 0x01 ... length 0x1000`.
  The counter increases by one per read.
- Bytes 24-31 of a frame are its sequence number (frame header,
  `host/src/protocol.cpp`), inside the 32 data bytes the capture keeps.
- `tools/loss_scan.py PCAP DEV` (sequence gaps, short completions, context),
  `tools/window.py PCAP DEV HH:MM:SS HH:MM:SS`, `tools/offset.py PCAP DEV`.
  Pure Python, run with `python3 -I`. Each takes about a minute per 100 MB
  file.
- About 22 MB/min of capture at ~4 MB/s of data, so the 2 GB ring holds
  about 90 min. Next time: a bigger kernel buffer for tcpdump (`-B`) to
  reduce its own drops.

## Files

| File | What |
|---|---|
| `app-log.txt` | App event log, 12-16 12:30 to 12-17 09:05 (the app's whole process) |
| `traces/` | Every USB trace the process wrote (`close` = at a disconnect or at the app's exit: the read totals of each run in its `note:` lines, then the last 20 000 events), gzipped |
| `status-after.txt` | `tdcctl status` after run 2 |
| `capture-meta.json`, `capture-log.txt` | Capture settings and log (still capturing when copied) |
| `scan-pcap02.txt` | `loss_scan.py` on `usbmon.pcap02`: every gap, with context |
| `offset-pcap02.txt` | Session-counter / sequence offset changes |
| `window-124150-124202.txt` | Anything odd from 12:41:50 to 12:42:02 |
| `tools/` | The three scripts |

The pcap files themselves (100 MB each) stay out of the repository:
`~/nocancel-capture/` (ring, root-owned until the capture stops) and
`~/nocancel-loss-1241/usbmon.pcap02`.
