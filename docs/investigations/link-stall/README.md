# The link stall ("the board freezes"): investigation record

**Start here.** This folder holds everything known about the TDC board's
link stall: the facts, every freeze on record, what is ruled out, what is
open, and the evidence behind each claim. An agent working on the stall
needs nothing else, apart from the code in this repository. The firmware
lives in `../FPGA/TDC_Firmware`, a repository with no remote. It is not on
the lab PC, so the parts that matter are copied into `firmware/`.

Last updated: 2026-12-17. **Keep this file current.** When a session adds
evidence:

1. put it in a new `sessions/<date>-<what>/` folder with a `README.md`;
2. add a row to "Every freeze and test on record";
3. update "Established", "Ruled out" and "Open";
4. commit and push.

**Lab default from library 0.3.7 (December 17).** The user accepted the
observed rare losses for now and requested the overnight configuration
for normal use. Launch `dantagger` normally. Look for `read mode nocancel`
in the connection log. Python and tdcctl use the same default. Unset,
empty, `default` and `nocancel` all select four polled 4096-byte reads
without expiry and STATUS teardown. The old default in historical notes
and runbooks is now **`legacy`**. Use `DANTAGGER_READ_MODE=legacy dantagger`
to reproduce it or `DANTAGGER_READ_MODE=stress dantagger` to stress it.
Both diagnostics still fail on missing DATA. No race fix, additional abort,
automatic recovery, configuration or firmware change. High-rate performance
and a hardware repeat on 0.3.7 remain open.

**[Offline review, 12-17](sessions/2026-12-17-offline-review/README.md).**
The December 15 capture confirms continued reads and returning bytes after
abort. D3XX publishes success before the byte count. Check empty results
again before slot reuse in the next trial. Investigate the race separately from the lab default.

**Latest hardware trial (12-17, [session](sessions/2026-12-16-nocancel-capture/README.md)):**
**the nocancel read mode (0.3.6) streamed for ~20 h without a freeze**: one
18.4 h run, one 97 min run and 14 short runs, ~69.7 M reads, ~285 GB, at the
same ~4 MB/s that froze the previous default in 5-18 min. The freeze is tied to
how the host reads. The cost is a **lost DATA frame about every 1.5 h**
(15 in all, 24-57 records each, marked as an overflow; the run goes on).
The two long runs had as many empty reads as missing frames. The saved
usbmon scan supports delivery to the host around the first warning. The
individual completion statuses are unavailable for these losses.
**Next** verify the polling race and isolate the effect of read expiry.
The FPGA after the overnight run:
all 63.2 M frames sent, dropped 0, no stall, but one FT601 refusal of
**55 ms** that ended by itself (the longest on record).

## Layout

| Path | What |
|---|---|
| `README.md` | This file: the living summary |
| [astra_report.md](astra_report.md) | Offline D3XX slot test, trace and routed timing analysis, ranked causes and a comparison of one-frame reads with and without stream mode (2026-12-16) |
| `sessions/<date>-<what>/` | One folder per hardware session. Its `README.md` says what was run, the result and the files; the raw files sit next to it |
| `runbooks/` | Step-by-step procedures written for the lab PC's agent: `STALL_DIAGNOSIS.md` (12-15 run), `READ_MODE_TEST.md` (12-16 run), [NOCANCEL.md](runbooks/NOCANCEL.md) (0.3.3 trial) |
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
   - 12-15 usbmon shows 6–8 reads outstanding in the last two seconds
     before the last nonempty completion and 160 more submitted in the
     next two seconds (`sessions/2026-12-15-diagnosis/`).
   - 12-16 stress rotated 64 application slots. The bundled D3XX 1.1.8
     assigns **eight** IN slots with these settings in an offline test.
     The lab trace shows batches of eight. See [Astra](astra_report.md)
     before interpreting the original stress report or rerunning nocancel.
4. **Recovery points to the FT601's IN (FT601→PC) read session, and the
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
5. **The 12-15 capture accounts for every complete frame.** The PC
   received 960 994 frames worth of bytes, matching 960 983 DATA frames
   plus 11 replies. Empty bridge buffers at onset and the internal session
   state are inferences. See the offline review above.
6. **Freezes are common, and only seen on the lab PC.**
   - The FPGA counted 12 stalls between configuration (~12-14) and 12-16.
     Four of them came overnight 12-15/16, cleared silently by the app's
     automatic RESET_USB on reconnect.
   - No freeze has been seen on the development PC. It has also never
     streamed there for more than a few minutes at a time.

7. **Freeze incidence depends strongly on the read pattern.** In nocancel mode (four
   4 KiB reads, no read expiry, polled, no abort while running) the same
   board, PC and cable streamed ~20 h without a freeze (12-16/17); the
   old default repeatedly froze in 5-18 min. Not yet isolated which of
   those changes matters.
8. **Nocancel lost one DATA frame per 4.6 M full reads on average.**
   The 0.3.5 trace shows FT_OK with zero bytes. The 0.3.6 totals and scan
   support a host-side loss. The exact cause remains open.

## Candidates tested or weakened

| Candidate | How | Evidence |
|---|---|---|
| FPGA→FT601 output timing | Release 6 runs the FT601 bus at 50 MHz, with output margins of +3 ns instead of +0.03 ns; still freezes | `sessions/2026-12-14-release6-50mhz/`, 12-15, 12-16 |
| USB speed | Freezes at USB 2 (480 Mb/s, 12-09/12-11) and USB 3 (5000 Mb/s, 12-15/12-16) | sessions |
| FT601 FIFO clock | Freezes at 66.67 MHz (Releases 3-5) and 50 MHz (Release 6) | sessions |
| A USB hub or extender | Plugged directly into the back of the lab PC since 12-09 | `sessions/2026-12-09-release4-first-stall/notes.md` |
| Overflow of D3XX's requested-bytes total | Passed 1, 2 and 3 x 2^32 without a freeze | `sessions/2026-12-15-diagnosis/ANALYSIS.md` |
| Simple per-timeout trigger | Stress increased part-filled and empty endings 8.4× and 11× with one freeze in 3027 s. Nocancel tested zero timeout alongside other changes | 12-16/17 sessions |
| Sustained absence of PC reads in the 12-15 freeze | usbmon shows pending IN transfers across the stop. The effect of greater USB depth remains open | [Astra](astra_report.md) |
| The app's process or D3XX session | A new process (probe step 1) could not get data | 12-16 probe |

One stress failure on the usual timescale weakens a simple per-timeout
trigger. No freeze was observed with expiry disabled.
The [four-read trial](runbooks/NOCANCEL.md) also changes read size and
depth, so a clean run alone cannot isolate the effect of timeout zero.

## Every freeze and test on record

App failure times include the two-second silence watchdog. On 12-15
usbmon gives 1007.465 s from START submission to last nonempty completion.
Stress depth below is the requested application depth.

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
| 12-16 | lab | Release 6 | 3 | app on 0.3.5, **nocancel** (4 x 4 KiB, no expiry), 60 s | clean; 58 807 full reads, none ended early | stopped by the user | `2026-12-16-nocancel-run` |
| 12-16 | lab | Release 6 | 3 | app on 0.3.5, **nocancel** | **no freeze; one DATA frame lost at 277.2 s** (269 570 frames in). One read ended `FT_OK` with 0 bytes at that moment. FPGA: frame accepted by the FT601, dropped 0, stall count unchanged (12) | run failed ("DATA frame out of order"), link kept working | `2026-12-16-nocancel-run` |
| 12-16/17 | lab | Release 6 | 3 | app on 0.3.6, **nocancel**, usbmon capture | **no freeze in ~20 h** (97 min + 18.4 h + 14 short runs; ~69.7 M reads, ~285 GB). **15 DATA frames lost at the host** (one per ~4.6 M reads), 15 empty reads in aggregate, stored scan supports host loss | stopped by the user | `2026-12-16-nocancel-capture` |
| 12-16 | lab | Release 6 | 3 | `tdcctl read-test` on 0.3.3 / 0.3.4 / 0.3.5, **nocancel**, idle | no stall (idle). 0.3.3 hung in the cleanup; on 0.3.4 two `FT_AbortPipe` calls ended 1 of 4 zero-timeout reads, and STATUS then got no answer; **0.3.5 PASS** (4 reads filled by STATUS replies) | process exit; board healthy after | `2026-12-16-nocancel-idle` |

The FPGA's "longest earlier wait for the FT601 that ended by itself"
(field 118) is the only sign that might come before a freeze:

| When read | Value |
|---|---|
| 12-11 (Release 5) | 0.544 ms |
| 12-15 and 12-16 until after run 1 | 2.36 us |
| after 12-16 run 2 | **8.03 ms** |
| after the 12-16/17 nocancel overnight run (FPGA reconfigured 12-16 14:31) | **55.465 ms**, no stall |

The record does not say when in run 2 that wait happened: it may have been
at app start-up. The app trace shows no data gap over 11 ms in the last
12 s before the freeze.

## Open: what triggers it

**12-17:** the nocancel run narrows it to the host's read pattern
(Established 7). Isolate it next: legacy mode with pipe timeout 0
only, or nocancel's 4 KiB reads with an expiry. The causes below remain
possible only as what the read pattern sets off.

[Astra's independent review](astra_report.md) agrees that session handling
is the first area to test. Matching frame totals establish zero missing
complete DATA frames at the host in both traced runs. Internal buffer
occupancy and the precise session state at onset are inferred. Compare
four one-frame reads with and without fixed stream mode, keeping the
pre-run abort policy constant. A separate trial can isolate that policy.
The earlier stress result does not establish 64 concurrent USB reads.

Read sessions left in a bad state after timeouts remain the leading
hypothesis. The nocancel trial disabled expiry without adding an abort.
Other possible causes include the following.

1. **The FPGA's FT601 bus behaviour at the end of a frame.** The freeze
   records show a DATA frame waiting between bursts at detection.
   Release 6's +0.051 ns hold margin is on ft_be[1]. The worst listed
   ft_txe hold margin is +0.499 ns, and +1.143 ns to txe_q. A physical
   bus error remains possible. See [the routed results](astra_report.md).
   - Test: a firmware bus recorder that keeps the last N FT-bus cycles
     before a stall and reads them out (a "Release 7").
   - Firmware work is done in TDC_Firmware on the development PC, not here.
   - See `firmware/tdc_engine.sv` (TXE gate, burst, `tx_blocked`,
     `rec_*`), `firmware/top_tdc.sv`, `firmware/ft601_50mhz.xdc`.
2. **The FT601 chip itself: its firmware revision, or a known erratum.**
   Test_project recorded Rev B. The [TN_168 review](astra_report.md)
   found no definitive match. Test_project's September 21 inspection
   (`results/2026-09-21-ft601-readonly/inspect.txt`) reported firmware
   0.0.265 (0x0109). Confirm the same module is still in use.
   D3XX's README (in `third_party/ftd3xx/1.1.8/`,
   "Data loss" row) describes a host hang that needs an abort to recover.
3. **The lab PC's USB host controller, or link power management** (U1/U2
   on USB 3, LPM L1 on USB 2). It has only been seen on the lab PC.
   - Test: stream on another PC (the development PC) for an hour or more;
     check the lab PC's xHCI and LPM settings.

**Deferred by the user.** Automatic recovery remains untested during a run.
Dantagger would call FT_AbortPipe(0x82) after about 1-2 s with no data
while reads wait, then re-arm the reads. Abort restored data in two probe
sessions, once inferred and once verified by STATUS. The probes did not
test resuming an acquisition or measure how much data that would lose.

## Open: tool problems (Dantagger)

- `tdcctl stall-probe`'s step-2 verdict blames "FTDI's library or the PC's
  USB stack" (`host/src/stall_probe.cpp`). The evidence (item 4 above) says
  the FT601's IN session. Reword it.
- In 0.3.2, `nocancel` tried to submit 64 reads before START and blocked
  in `acquire_pipe_slot` with no data and no timeout to free a slot
  (`sessions/2026-12-16-readmode/gdb-nocancel.txt`). **0.3.3 then hung in
  the cleanup instead** (blocking wait on aborted reads that never end);
  0.3.4 polls with deadlines and reports reads that never end
  (`sessions/2026-12-16-nocancel-idle/`). D3XX 1.1.8's `FT_AbortPipe`
  only cancels transfers whose libusb status is left set from an earlier
  use (disassembly), so with zero-timeout reads it ended 1 of 4. **Fixed in
  0.3.5:** the teardown asks for one STATUS reply per waiting read
  (`Transport::finish_pipelined_reads`, `Session::request_status_frames`)
  and never aborts. That also removes the old risk of the cleanup abort
  clearing a freeze before the probe. On a freeze the reads stay pending
  until close. Version 0.3.3 introduced four one-frame reads and reports
  setup failures. The two-second watchdog stays active. No pre-run abort or
  fixed stream mode.
- The ~81 ms stress statistic includes waiting for a slot and reaping.
  Eight submissions take ~10.15 ms. Verify actual URB lifetimes before
  concluding that the 10 ms timeout was ignored. See [Astra](astra_report.md).
- Fixed in 0.3.7. The live log identifies host gaps by sequence and record
  count. Overflow markers remain compatible with recordings and measurements.
  Their counts mix FPGA events and missing host records, capped at 4095 per
  marker. Use the run summary for exact missing frame and record totals.
- `docs/PROTOCOL.md` in this repository is the Release 2 contract (stale);
  use `firmware/PROTOCOL-release6.md`.

## Tools (all in this repository)

| Tool | What it does |
|---|---|
| `tdcctl status` | FPGA status, including the stall record: count, length of the last stall, where it started, field 118/119 |
| `tdcctl stall-probe` | Run during a freeze, app closed. Recovery ladder: reopen; FT_AbortPipe; FT_FlushPipe; USB port reset; RESET_USB. STATUS after each step |
| `tdcctl read-test [S]` | How D3XX ends reads in the current read mode, board idle |
| `tdcctl reset-usb` | RESET_USB: the FPGA pulses FT_RESET_N |
| `DANTAGGER_USB_TRACE=DIR` | The library's FTDI calls. Dumps after 1 s without data and at close (`Q` = nocancel teardown asked for frames) |
| `DANTAGGER_NO_AUTO_USB_RESET=1` | Stops the app's reconnect from sending RESET_USB, which would clear a freeze before it can be probed |
| `DANTAGGER_READ_MODE=default\|legacy\|stress\|nocancel` | Read pattern experiments (`host/src/read_mode.*`) |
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
