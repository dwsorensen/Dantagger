# Dantagger: agent change log

Chronological record of the work in this repository; the instructions and
current state are in `../AGENTS.md`.

- 2026-10-22: Survey and plan; user answers. Repository created; both
  projects copied (hashes), FakeFpga merged, core ported to both releases,
  decoder budget, settings policy, no-reset-on-open, window-gap fix (with
  test), file backend + recorder (with tests), measurement diagnostics, the
  new app (docking, six panel types, setup pages, shared persistent channel
  settings, saved streams, self-test), docs. All tests pass. First commit.
- 2026-10-22: App icon from `icon.png` (embedded by build.py; all windows).
  Y axes with a 5 % margin around the data; calibration plot no longer capped.
- 2026-10-22: Receive / decode / engine threads (board: 23.35 M tags/s, 0
  dropped); `Session::stream_batches`; thread names; TSan clean.
- 2026-10-22: Release 2 calibrated at 250 MHz DDR on the board (user's app
  session, 12:50). FPGA overflows under a saturated PC: more USB transfers in
  flight and a larger library queue; `tools/usb_bench.cpp`.
- 2026-10-22: Release 2 default frame 24 + 18 (user); setup follows the last
  calibration's divider and SDR/DDR; one state file per release; app manual
  GPX2 inputs default to 24 + 18; tests (policy cases, 6-bit override cases,
  fallback survives power cycles and a release-1 session); the tdcctl part
  of the procedure rehearsed on the simulated FPGA; `docs/HARDWARE_TEST_R2.md`.
- 2026-10-22: Release 3 host support: compact records (protocol, session
  expansion, FakeFpga packer, decoder margin, sidecar keys, backend policy,
  tdcctl `--compact`, usb_bench `--format`, app records line, rtl_frames,
  tests); release 3 shares release 2's state file.
- 2026-10-22: 2D histogram zoom (drag a rectangle: bin widths and STOP
  delays, same bin counts; Back / Reset zoom); self-test step with a
  simulated drag.
- 2026-10-23: Release 3 verified and packaged in TDC_Firmware (build, full
  bench, rtl_frames cross-check, mutation 67/67; `releases/release-3/`);
  hardware procedure TDC_Firmware `project_1/README_HW_TEST_R3.md`.
- 2026-10-26: `artifacts/`: an interactive explainer of the firmware and
  host (index, fpga, host, formats pages + shared.css/js; Intuition /
  Mechanism / Exact detail levels; published as one claude.ai artifact).
  User asked for it after an FPGA-side measurement feasibility sweep
  (verdict: feasible except full-resolution 2D histograms; not pursued).
- 2026-11-05: SDE venv switch now points here; `SDE/Dantagger` removed
  (trashed), user request.
- 2026-11-06: SDE venv switch uninstalled (Swabian is the default again),
  user request.
- 2026-11-16: GitHub remote added (dwsorensen/Dantagger), branch renamed
  to `main`, first push (user request). `artifacts/.check/` (browser
  profile from the page checks) is ignored.
- 2026-11-16: Coincidences: `Coincidence` / `Coincidences` virtual channels
  in the core, Python (Swabian API, oracle-checked) and the app's Countrate
  panel ("Add coincidence countrate", accidental estimate, right-hand axis,
  CSV, session); `Panel::make(dt::Tagger&)`; tests (C++, Python reference
  and oracle, self-test steps); benchmark line. README stale switch note fixed.
- 2026-12-03: Pulse-width mode (GPX2 CHANNEL_COMBINE 2; no firmware change):
  core (naming helpers, decoder hold and late count, backends, Tagger,
  PulseWidth, recorder/file sidecar keys), FakeFpga hold model, Python
  (`setPulseWidthMode`, channels -1/-2, `PulseWidth`, "late" banner), app
  (TDC page switch, manual "Pulse width", channel labels, Pulse width panel,
  simulated pulses, self-test steps), tests (C++, `tests/test_pulse_width.py`),
  README, provenance. Falling-edge banner renamed ("NEED PULSE-WIDTH MODE").
- 2026-12-03: Closing a measurement forgets it (session written at once,
  window layout cleared, number reused with a fresh internal key, stale
  panel layouts purged at startup); hysteresis is a slider in mV (log scale
  in Ω, rheostat steps, applied on release) in the channel table and the
  scan page. Self-test steps 31-32 (33 steps PASS).
- 2026-12-07: Pulse-width mode, closing forgets and the hysteresis slider
  committed on `pulse-width-mode`, merged into `main` and pushed (user request).
- 2026-12-08: Countrate tiles show the rate over the last second (user
  request); committed on `countrate-last-second`, merged into `main` and pushed.
- 2026-12-08: Event log to a file and the saved comparator applied at a
  measurement's start (user requests); committed on `event-log-comparator`,
  merged into `main` and pushed.
- 2026-12-08: Countrate tiles show only the current rate (no total counts,
  avg or spread; user request); branch `countrate-tiles-rate-only`, merged
  into `main` and pushed.
- 2026-12-08: Better error reporting (user request, after a board hang that
  only a Ft+ USB replug cured): timeout messages say what arrived while
  waiting, a failed run keeps its own failure, connect notes. Host tests 177
  PASS, core 4,494,003 checks PASS (new ~10 s failure-report case), app
  self-test 34 steps PASS, Python `test_fpga_sim.py` PASS. Not committed.
- 2026-12-08: TDC firmware release 4 (link-stall record) support: host tests
  182 PASS, core 4,494,015 checks PASS (one run under XSim load failed the
  load-sensitive "recorder joined mid-run" check, 588 < 4727/4; PASS on an
  idle CPU), app self-test 34 steps PASS (step 0 now expects "Release 4"
  for the simulated FPGA), Python `test_fpga_sim.py` 5 PASS. Not committed.
- 2026-12-09: Library split (user request; branch `library-split` from
  `main`): `libdantagger.so` with soname by minor version, `build.py
  --install/--uninstall` (headers, `dantagger.pc`, tdcctl), `core/version.*`,
  pip packaging of `python/` against the installed library (no Python
  installed by default), `RateMonitor` and the simulated signals moved into
  the core, `TdcBackend::list_serials()`, tests on an installed package. The
  app, `icon.png` and the GUI third-party code moved to Dantagger-App with
  their history (pushed). README, provenance, the release-2 procedure note.
- 2026-12-09: `library-split` merged into `main` and pushed (user request).
- 2026-12-10: TDC firmware release 5 support (STOP through a stall,
  RESET_USB, fields 118-124), backwards compatible with releases 1-4;
  automatic RESET_USB when the board is silent on open; `tdcctl reset-usb`;
  library 0.2.0. Tests above. `rtl_frames` expects release 5 frames.
- 2026-12-11: TDC firmware release 6 support (FT601 bus at 50 MHz): design
  0x54440006, 20 ns FT cycles, FT601 at 66.67 or 50 MHz accepted and shown,
  clock pairing named in silent-board errors; release-5/6 stall wording
  fixed; library 0.3.0. `rtl_frames` expects release 6 frames.
- 2026-12-14: `ftcfg` (FT601 configuration tool, from Test_project) with
  50 MHz for TDC firmware release 6; its tests; installed with `tdcctl`; the
  clock note names it. FT601 on the board set to 50 MHz with it.
- 2026-12-14: 0.3.1, link-stall diagnosis:
  - `tdcctl stall-probe`;
  - the `DANTAGGER_USB_TRACE` transfer trace;
  - `DANTAGGER_NO_AUTO_USB_RESET`;
  - `tools/usb_capture.py` and `tools/usb_capture_summary.py`;
  - the lab PC runbook `docs/STALL_DIAGNOSIS.md`.

  Tests: host 239 checks (stall-probe ladder and rehearsal against a fake
  link, trace ring and gap dumps); `tests/test_usb_capture.py` 8 (synthetic
  pcap 64/48-byte headers and text captures, the PC kept asking or stopped
  asking, EPIPE, idle gap against stall gap, `--at`, trace merge, capture
  dry runs). Not yet run on the board.
- 2026-12-15: 0.3.2, read-mode test of the stall trigger:
  - `DANTAGGER_READ_MODE` with `stress` / `nocancel`;
  - `tdcctl read-test`;
  - `ReadStats`;
  - the probe asks STATUS after each step;
  - summary fixes, checked against the real lab capture: stall dated
    12:51:59.593 for 228.2 s, no false gaps, control-endpoint EPIPEs at open
    no longer reported as errors;
  - the capture's `trace/` is user-owned;
  - `docs/READ_MODE_TEST.md`.
- 2026-12-16: link-stall record restructured into
  `docs/investigations/link-stall/`:
  - `README.md`, the living summary;
  - `sessions/` with the 12-09 .. 12-16 evidence, including the TDC_Firmware
    results and the lab PC's reports from `docs/lab/`;
  - `runbooks/` (moved from `docs/`);
  - `firmware/` (Release 6 protocol, RTL, constraints and the FT601
    datasheet, copied from TDC_Firmware `be41b80`).

  This change log moved here from AGENTS.md. Message paths in `tdcctl` and
  the backend point at the new folder.

- 2026-12-16: Added `docs/investigations/link-stall/astra_report.md` and
  updated the investigation summary. Replayed the archived capture, tested
  D3XX pipe limits offline and checked the routed TXE paths. Proposed a
  Release 6 host comparison. No hardware session.

- 2026-12-16: Dantagger 0.3.3 adds the four-read nocancel trial, checks
  startup and idle reads, and saves a trace before the cleanup abort.
  Added a simulated D3XX transport test and the lab PC procedure in
  `docs/investigations/link-stall/runbooks/NOCANCEL.md`. Hardware pending.
- 2026-12-16: 0.3.4: the nocancel cleanup no longer waits without a limit
  (polls 300 ms, then up to two FT_AbortPipe calls with 1 s each; reads that
  never end are reported and kept until close). `nocancel_tests` covers an
  abort that never ends the reads and one where only the second does. Lab
  PC idle test: 1 of 4 zero-timeout reads ended after two aborts
  (`docs/investigations/link-stall/sessions/2026-12-16-nocancel-idle/`).
- 2026-12-16: 0.3.5: nocancel teardown by asking for frames instead of
  aborting. D3XX 1.1.8's FT_AbortPipe only cancels transfers whose libusb
  status is set from an earlier use, so it does not end zero-timeout reads.
  `Transport::finish_pipelined_reads(ask)` (virtual appended at the end of
  the class; the app neither subclasses nor calls it, so it keeps the 0.3
  soname), `Session::request_status_frames`, the run's leftover drops those
  replies, `tdcctl read-test` fills its reads the same way, trace kind `Q`,
  `ReadStats::filled_at_end` / `stuck_at_end` (the abort count is gone).
  Tests: host 263 (new: a FakeFpga wrapper ends a run with three STATUS
  fills), `nocancel_tests` rewritten (never aborts, never blocks, silent
  board, half the replies, a throwing ask, release of only ended reads),
  ftcfg, core 4,494,044 (the "joined mid-run" flake failed twice, 588 of
  4727, then passed). Lab PC idle test PASS twice.
- 2026-12-16: 0.3.6: in nocancel mode a lost DATA frame no longer ends the
  run (lab PC: one frame lost after 277 s). The session marks the gap with
  an OVERFLOW marker at the last marker's coarse time, drops compact events
  until an EPOCH word and a marker restore the time context, and counts
  `lost_frames` / `lost_records` / `resync_dropped` (new `StreamResult`
  fields; the app does not use the struct). The backend logs "lost_frames"
  after the run. Tests: host 267 (a transport that loses frame 6: compact
  and 64-bit runs go on with every delivered event bit-exact against the
  FPGA's records; without nocancel they fail as before), nocancel_tests,
  ftcfg, core 4,494,044.
- 2026-12-17: link stall: the nocancel capture run's results (no freeze in
  ~20 h, 15 frames lost at the host, the captured one complete on the
  wire); `sessions/2026-12-16-nocancel-capture/` completed (app log, all
  USB traces), investigation README (Latest, Established 6-7, table row,
  open tool item: banner wording; the 12-16 14:31 silence was the user
  unplugging the board); `tdcctl status` after the run (all frames sent,
  dropped 0, no stall, one 55 ms FT601 wait). Committed and pushed with 0.3.6.
- 2026-12-17: Offline stall review. Recounted December 15 usbmon records
  and December 16–17 traces. Verified a possible D3XX completion race
  with synthetic states and qualified the investigation summary.
- 2026-12-17: 0.3.7 makes the overnight four-read nocancel configuration
  the default and exposes the previous mode as legacy. Log mode on open
  and host frame gaps immediately with sequence and record counts. App
  0.3.1 requires 0.3.7. Offline checks passed (279 host, nocancel mock,
  ftcfg, 4,494,044 core, 19 Python FPGA, script and pulse-width tests).
  The recorder mid-run join timing check failed once (484/4789 matched)
  and passed unchanged on rerun (1426/4727). No hardware test this release.
