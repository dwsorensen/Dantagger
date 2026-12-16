# The link stall ("the board freezes"): investigation record

**Start here.** This folder holds everything known about the TDC board's
link stall: the facts, every freeze on record, what is ruled out, what is
open, and the evidence behind each claim. An agent working on the stall
needs nothing else, apart from the code in this repository. The firmware
lives in `../FPGA/TDC_Firmware`, a repository with no remote. It is not on
the lab PC, so the parts that matter are copied into `firmware/`.

Last updated: 2026-12-16. **Keep this file current.** When a session adds
evidence:

1. put it in a new `sessions/<date>-<what>/` folder with a `README.md`;
2. add a row to "Every freeze and test on record";
3. update "Established", "Ruled out" and "Open";
4. commit and push.

## Layout

| Path | What |
|---|---|
| `README.md` | This file: the living summary |
| `sessions/<date>-<what>/` | One folder per hardware session. Its `README.md` says what was run, the result and the files; the raw files sit next to it |
| `runbooks/` | Step-by-step procedures written for the lab PC's agent: `STALL_DIAGNOSIS.md` (12-15 run), `READ_MODE_TEST.md` (12-16 run) |
| `firmware/` | Release 6 firmware reference, copied from TDC_Firmware (`firmware/README.md` gives the sources): protocol (stall-record fields, LEDs), the FT601 bus engine RTL, FT601 constraints, the Release 6 hardware procedure, the FT600/FT601 datasheet |

## The problem

The board streams time tags to the PC over an FTDI FT601 USB 3 bridge, in
4096-byte DATA frames from an Alchitry Au (Artix-7) FPGA. After some minutes
of streaming (usually 5-18 min at ~4 MB/s) data stops for good:

- the app reports "no frames for 2000 ms" and then that the board answers
  nothing;
- the board's LEDs show the stall display (LED0 and LED7 blinking opposite).

Before Release 5 only an Ft+ cable replug cleared it.

User's goal (2026-12-11): **eliminate the stalls (root cause)**.
Automatic recovery was deferred on 2026-12-15 ("I don't want to implement
auto-recovery yet").

## Established (with evidence)

1. **The FT601 stops taking data from the FPGA.** It holds TXE_N high, and
   the FPGA waits with a DATA frame ready.
   - Every stall record says "a DATA frame was waiting, none of it sent
     yet": the freeze always starts **at a frame boundary**.
   - The FT601's clock keeps running (LED1 on).
   - Sources: the FPGA's stall record (fields 113-124 in
     `firmware/PROTOCOL-release6.md` §4, read with `tdcctl status`), and
     `sessions/2026-12-09-release4-first-stall/`.
2. **The PC→FPGA direction keeps working.** Commands reach the FPGA during
   a stall: Release 5/6 read them, and RESET_USB gets through
   (`sessions/2026-12-10-release5/`). On 12-15 the usbmon capture shows OUT
   transfers accepted during the stall.
3. **The PC keeps asking for data, and the FT601 sends none.**
   - 12-15 usbmon: 7-8 reads waiting, no USB errors on the bulk endpoints
     (`sessions/2026-12-15-diagnosis/`).
   - 12-16 app trace: 63-64 reads waiting
     (`sessions/2026-12-16-readmode/STRESS-2-REPORT.md`).
4. **The stuck state is in the FT601's IN (FT601→PC) read session, and the
   PC can clear it.**
   - `FT_AbortPipe(0x82)` ended the stall both times it was tried (12-15,
     12-16). On the wire, D3XX sends the FT601 session command 0 (abort) on
     endpoint 0x01.
   - A fresh process opening the device and posting new reads did not
     (12-16, probe step 1). D3XX's open-time session command 3 did not
     (12-15).
   - RESET_USB (the FPGA pulses FT_RESET_N) clears it (12-11, overnight
     12-15/16), and so does a replug.
   - A software USB port reset did not (12-08).
5. **Freezes are common, and only seen on the lab PC.**
   - The FPGA counted 12 stalls between configuration (~12-14) and 12-16.
     Four of them came overnight 12-15/16, cleared silently by the app's
     automatic RESET_USB on reconnect.
   - No freeze has been seen on the development PC. It has also never
     streamed there for more than a few minutes at a time.

## Ruled out

| Candidate | How | Evidence |
|---|---|---|
| FPGA→FT601 output timing | Release 6 runs the FT601 bus at 50 MHz, with output margins of +3 ns instead of +0.03 ns; still freezes | `sessions/2026-12-14-release6-50mhz/`, 12-15, 12-16 |
| USB speed | Freezes at USB 2 (480 Mb/s, 12-09/12-11) and USB 3 (5000 Mb/s, 12-15/12-16) | sessions |
| FT601 FIFO clock | Freezes at 66.67 MHz (Releases 3-5) and 50 MHz (Release 6) | sessions |
| A USB hub or extender | Plugged directly into the back of the lab PC since 12-09 | `sessions/2026-12-09-release4-first-stall/notes.md` |
| Overflow of D3XX's requested-bytes total | Passed 1, 2 and 3 x 2^32 without a freeze | `sessions/2026-12-15-diagnosis/ANALYSIS.md` |
| **D3XX ending reads early ("part-filled" read cancellations)** | Stress mode gave 8.4x the part-filled and 11x the empty endings, and froze on the usual timescale (1 freeze in 3027 s) | `sessions/2026-12-16-readmode/` |
| **The PC's read queue running dry / its depth** | Froze with 63-64 of 64 reads of 256 KiB waiting | `sessions/2026-12-16-readmode/STRESS-2-REPORT.md` |
| The app's process or D3XX session | A new process (probe step 1) could not get data | 12-16 probe |

So the PC's read pattern does not trigger it. The trigger is unknown.

## Every freeze and test on record

Time to freeze = from the run's START to the last data.

| Date | PC | Firmware (FT clock) | USB | Host and read mode | Result | How it ended | Session |
|---|---|---|---|---|---|---|---|
| ~12-08 | lab? | Release 3 (66.67) | ? | app | "after a few minutes" | only a replug (not app restart, not the FPGA reset button, not a USB port reset) | TDC_Firmware AGENTS.md (user report) |
| 12-09 | lab | Release 4 (66.67) | 2 | app, default reads | froze at 1013.9 s (974 335 frames) | replug | `2026-12-09-release4-first-stall` |
| 12-10 | lab | Release 4 | 2 | a run of unknown origin | stall 252 frames in, lasted 4.6 h | replug; the first stall record read | `2026-12-09-release4-first-stall` |
| 12-11 | lab | Release 5 (66.67) | 2 | app | stall 136 frames in; STOP did not help | **RESET_USB** (app "Reset USB link") | `2026-12-10-release5` |
| 12-11 | lab | Release 5 | 3 (extender removed) | app | stalled again | not recorded (`FT_BUSY`) | `2026-12-10-release5` |
| 12-14 | lab | Release 6 (50) | ? | app 0.3.0 | froze ~5 min in | not recorded | `2026-12-14-release6-50mhz` |
| 12-15 | lab | Release 6 | 3 | app 0.3.0 on library 0.3.1, default (8 x 256 KiB) | froze at 1009.5 s (960 983 frames, ~3.9 MB/s) | **FT_AbortPipe** (probe step 2; it misreported step 5) | `2026-12-15-diagnosis` (usbmon capture) |
| 12-15/16 night | lab | Release 6 | 3 | app, default | 4 stalls; the last 753 743 frames in (~777 s) | the app's automatic RESET_USB on reconnect | `2026-12-16-readmode/NOTES.md` |
| 12-16 run 1 | lab | Release 6 | 3 | app on 0.3.2, **stress** (64 x 256 KiB, staggered) | **no freeze in 1962 s** (3.98 MB/s) | stopped by the user | `2026-12-16-readmode` |
| 12-16 run 2 | lab | Release 6 | 3 | app on 0.3.2, **stress** | froze at 1065.3 s (1 032 686 frames) | **FT_AbortPipe** (probe step 2; step 1 reopen failed) | `2026-12-16-readmode` |

The FPGA's "longest earlier wait for the FT601 that ended by itself"
(field 118) is the only sign that might come before a freeze:

| When read | Value |
|---|---|
| 12-11 (Release 5) | 0.544 ms |
| 12-15 and 12-16 until after run 1 | 2.36 us |
| after 12-16 run 2 | **8.03 ms** |

The record does not say when in run 2 that wait happened: it may have been
at app start-up. The app trace shows no data gap over 11 ms in the last
12 s before the freeze.

## Open: what triggers it

The candidates, none tested yet:

1. **The FPGA's FT601 bus behaviour at the end of a frame.** The freeze
   always starts at a frame boundary. The FT601→FPGA input hold margin is
   only +0.051 ns (TXE_N/RXF_N and data sampled by the FPGA, unchanged by
   Release 6). A misread TXE_N could make the FPGA write when the FT601
   cannot take data. That is a bus-protocol violation that could wedge the
   FT601's IN engine.
   - Test: a firmware bus recorder that keeps the last N FT-bus cycles
     before a stall and reads them out (a "Release 7").
   - Firmware work is done in TDC_Firmware on the development PC, not here.
   - See `firmware/tdc_engine.sv` (TXE gate, burst, `tx_blocked`,
     `rec_*`), `firmware/top_tdc.sv`, `firmware/ft601_50mhz.xdc`.
2. **The FT601 chip itself: its firmware revision, or a known erratum.**
   Neither has been checked. D3XX's README (in `third_party/ftd3xx/1.1.8/`,
   "Data loss" row) describes a host hang that needs an abort to recover.
3. **The lab PC's USB host controller, or link power management** (U1/U2
   on USB 3, LPM L1 on USB 2). It has only been seen on the lab PC.
   - Test: stream on another PC (the development PC) for an hour or more;
     check the lab PC's xHCI and LPM settings.

**Practical option, not yet chosen by the user:** automatic recovery.
Dantagger would call FT_AbortPipe(0x82) after about 1-2 s with no data
while reads wait, then re-arm the reads. It worked 2/2 times. A freeze would
then cost about a second of data (reported by the FPGA's OVERFLOW markers)
instead of the run.

## Open: tool problems (Dantagger)

- `tdcctl stall-probe`'s step-2 verdict blames "FTDI's library or the PC's
  USB stack" (`host/src/stall_probe.cpp`). The evidence (item 4 above) says
  the FT601's IN session. Reword it.
- `DANTAGGER_READ_MODE=nocancel` hangs before streaming. D3XX holds fewer
  async read slots per pipe than 64, and with pipe timeout 0 on an idle
  board none ever frees: `FT_ReadPipeAsync` blocks in `acquire_pipe_slot`
  (`sessions/2026-12-16-readmode/gdb-nocancel.txt`). It is moot now that
  read endings are ruled out. Fix it or remove the mode.
- D3XX ignores FT_SetPipeTimeout for async reads: 10 ms gave ~81 ms
  (12-16 `read-test`). On 2026-09-23 it also ignored 500 ms.
- `docs/PROTOCOL.md` in this repository is the Release 2 contract (stale);
  use `firmware/PROTOCOL-release6.md`.

## Tools (all in this repository)

| Tool | What it does |
|---|---|
| `tdcctl status` | FPGA status, including the stall record: count, length of the last stall, where it started, field 118/119 |
| `tdcctl stall-probe` | Run during a freeze, app closed. Recovery ladder: reopen; FT_AbortPipe; FT_FlushPipe; USB port reset; RESET_USB. STATUS after each step |
| `tdcctl read-test [S]` | How D3XX ends reads in the current read mode, board idle |
| `tdcctl reset-usb` | RESET_USB: the FPGA pulses FT_RESET_N |
| `DANTAGGER_USB_TRACE=DIR` | The library's FTDI calls. Dumps automatically after 1 s without data, and at close |
| `DANTAGGER_NO_AUTO_USB_RESET=1` | Stops the app's reconnect from sending RESET_USB, which would clear a freeze before it can be probed |
| `DANTAGGER_READ_MODE=default\|stress\|nocancel` | Read pattern experiments (`host/src/read_mode.*`) |
| `tools/usb_capture.py` | usbmon capture of the FT601's transfers. Needs sudo, which asks for a password on the lab PC, so the user starts it |
| `tools/usb_capture_summary.py` | Dates the stall in a capture and reports whether the PC kept asking, the read endings and USB errors |

The library code involved is `host/src/d3xx_transport.cpp` (pipelined
reads), `host/src/stall_probe.cpp`, `host/src/usb_trace.cpp` and
`core/tdc_backend.cpp` (watchdog, automatic RESET_USB).

## Rules for working on this

- **Never program or flash the FPGA, and never run `alchitry load`.**
  Loading images is the user's job.
- **Never write the FT601's configuration** unless asked. Release 6 needs
  its FIFO clock at **50 MHz**; Releases 1-5 need 66.67 MHz. A mismatch is
  safe but silent.
- **Run board commands only when the user asks.** The board is on the
  **lab PC**.
- **USB 2 is a supported operating condition**, not a fault.
- **When the board freezes, run `tdcctl stall-probe` before any reset,
  reconnect or replug.** Otherwise the evidence is gone.
- Lab PC:
  - the repositories are in `~/git/Dantagger` and `~/git/Dantagger_App`;
  - build with `python3.10 build.py --install`;
  - `sudo` asks for a password, so the user runs sudo commands.
- The user prefers light procedures (12-16: "We don't need 6GB logs"). Ask
  before planning long captures.
- TDC_Firmware has no git remote. Results from the lab PC land here, in
  `sessions/`.
