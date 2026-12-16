# Dantagger (library): agent instructions and project record

Last updated: 2026-12-16

Read this whole file before working here, and keep it current in the same
change as the work (user instructions, decisions, status, blockers).

## What this is

The library for the TDC board (Alchitry Au V2 + Ft+ FT601 + comparator board +
TDC-GPX2 daughterboard; firmware in `../FPGA/TDC_Firmware`): a C++ library
(`libdantagger.so`: board backend, decoder, measurements; installed with
headers and `dantagger.pc` by `build.py --install`) and a thin Python
wrapper (`python/`, pip installed into a venv of the user's choice). It
unified, on 2026-10-22:

- `../FPGA/TDC_Firmware/host`: the C++ board library (`tdcctl`, `au2ft601`)
  and the ImGui "TDC Control" app;
- `../SDE/Dantagger`: the Swabian-compatible Python library over a fast C++
  measurement core.

**Since 2026-12-09 the app is its own repository, Dantagger-App**
(`../Dantagger-App`, `github.com/dwsorensen/Dantagger-App`), built against
the installed library; its AGENTS.md carries the app's instructions and
decisions. The app-related entries below are kept as this repository's
record; for app work read Dantagger-App's AGENTS.md.

## User instructions

- 2026-12-16 (lab PC): **the user overrode `docs/READ_MODE_TEST.md`**: "I
  just want to try running it in stress and nocancel mode and see visually if
  there's a difference. We don't need 6GB logs." So no usbmon capture and no
  30 / 60 min schedule; kept: `read-test`, `DANTAGGER_NO_AUTO_USB_RESET=1`,
  the app trace, the probe on each freeze, status before/after. Found:
  **nocancel hangs in `begin_pipelined_reads`** (`FT_ReadPipeAsync` blocked
  in D3XX's `acquire_pipe_slot`: fewer D3XX slots than 64 reads, none freed
  with timeout 0 on an idle board), so it needs a fix before its run; D3XX
  ignored stress's 10 ms timeout (~81 ms). **Stress run 1: no stall in ~33
  min** at the 12-15 rate (3.98 MB/s) with 8.4x the part-filled endings
  (276.7/s) and 11x the empty ones: **read endings are not the trigger.**
  **Stress run 2 froze at 1065.3 s** (as default does) with 63-64 of 64
  reads waiting, so queue depth is not it either: **the PC's read pattern is
  not the trigger.** The probe recovered at step 2 (FT_AbortPipe; a fresh
  reopen at step 1 did not). First FPGA near-miss on record: an 8.03 ms
  self-ending wait for the FT601 during run 2 (2.36 µs before). Report:
  `docs/lab/2026-12-16-readmode/STRESS-2-REPORT.md`.
  Notes and files:
  **`docs/lab/2026-12-16-readmode/`**; the 12-15 diagnosis report:
  `docs/lab/2026-12-15-stall-diagnosis/`. The user will continue (push,
  debug) on another computer.
- 2026-12-15 (TDC_Firmware): after the lab PC diagnosis (stall = the FT601's
  IN read session stuck, cleared by FT_AbortPipe), "update dantagger to just
  do the stress test and the no-cancel run to see if that is it. I don't
  want to implement auto-recovery yet ... Write agent instructions just like
  last time ... Push when done." Done in 0.3.2:
  - `DANTAGGER_READ_MODE=default|stress|nocancel` (`host/src/read_mode.*`,
    applied in `D3xxTransport::begin_pipelined_reads`; default unchanged);
  - `tdcctl read-test`;
  - read statistics in `count`/`stream` and the trace;
  - the probe asks STATUS after each step;
  - the summary counts early-ended reads with bytes as data and reports
    read endings;
  - the capture makes a user-owned `trace/`;
  - the runbook **`docs/READ_MODE_TEST.md`**.

  **No automatic recovery** (user's decision): a stall still fails the run
  as before. **An agent on the lab PC asked to run the read-mode test: read
  `docs/READ_MODE_TEST.md` and follow it.** Not yet run on the board; the
  D3XX behaviour of the modes (pipe timeout honoured or not, polling) is
  measured by its step 2.
- 2026-12-14 (TDC_Firmware): release 6 "DOES NOT STOP THE FREEZING" (lab
  PC, ~5 min into streaming). Plan A+B approved: "Yes, the lab PC has sudo.
  Write instruction for the lab PC's agent. Get to it! Push! I should be able
  to pull this on the lab computer and have an agent run it and know what is
  happening." Done in 0.3.1:
  - `tdcctl stall-probe` (`host/src/stall_probe.cpp`, ladder: reopen /
    `FT_AbortPipe` / `FT_FlushPipe` / USB port reset / RESET_USB;
    `--rehearse`);
  - `DANTAGGER_USB_TRACE` (`host/src/usb_trace.cpp`, hooks in
    `d3xx_transport.cpp`);
  - `DANTAGGER_NO_AUTO_USB_RESET`;
  - `tools/usb_capture.py` (usbmon, needs sudo) and
    `tools/usb_capture_summary.py` (tests `tests/test_usb_capture.py`);
  - the runbook **`docs/STALL_DIAGNOSIS.md`**.

  **An agent on the lab PC asked to run the stall diagnosis: read
  `docs/STALL_DIAGNOSIS.md` and follow it.** Nothing here has run on the
  board or under sudo yet: the board is on the lab PC, and this machine has
  no passwordless sudo.
- 2026-12-14 (TDC_Firmware): "Please copy the ftcfg into Dantagger and update
  it to support 50 MHz. Please make the change, config the chip, confirm it,
  then report back". Done: `host/src/ftcfg_main.cpp` from Test_project
  (`d9b5349`) with `--fifo-clock 50`; `make_clock_change` allows 50 MHz
  (40 MHz refused); `build/ftcfg`, installed as `bin/ftcfg`; tests
  `host/tests/ftcfg_tests.cpp` (Test_project's configuration tests + 50 MHz,
  run by `build.py --tests`); the "board answers nothing" clock note names
  `ftcfg`. The board's FT601 was set 66.67 -> 50 MHz with it (TDC_Firmware
  `project_1/results/2026-12-14-release6-hw/`).
- 2026-12-11 (TDC_Firmware): **release 6 = release 5 with the FT601 bus at
  50 MHz** (timing experiment on the link stall); only the clock changes;
  the FT601's FIFO clock is set with FTDI's tool (no Dantagger command
  writes it); "two-step switch is OK. Make sure you note this so it doesn't
  confuse me going forward" (releases 1-5 need 66.67 MHz, release 6 50 MHz);
  commit and push, releases 1-5 kept working. Done here: design 0x54440006
  (same 125 fields; FT-cycle fields in 20 ns, `LinkTiming::ft_50mhz()` /
  `ft_cycle_seconds()`, `StallRecord::cycle_seconds`), the transport accepts
  66.67 or 50 MHz (`allowed_fifo_clocks`, `fifo_clock()`), the connect line /
  app link text show the FT601's FIFO clock, `ft601_clock_note` in every
  "board answers nothing" error, FakeFpga release 6 by default
  (`release5()`), release-5/6 stall text no longer says the FPGA "could not
  read" the PC's data. Library 0.3.0.
- 2026-12-10: "change the library to include a usb reset function, rebuild
  commit and push". Done: Python `tagger.resetUsb()` (binding `reset_usb`:
  `Tagger::exclusive`, refused while a measurement runs, then
  `TdcBackend::reset_usb`) and `tagger.isUsable()`; after a successful reset
  the engine's failure is cleared (`Engine::clear_error`, unused until now), so
  a run lost to the wedged link does not block the next one. Test helpers
  `sim_fpga_wedge`, `sim_fpga_release4`, `usb_resets_done` / `wedged` in
  `sim_fpga_state`. Library 0.2.1 (patch: same soname, no app rebuild). Found
  on the way: `waitUntilFinished` returns while the run's teardown (STOP,
  LCLKIN off) may still be under way; a link that wedges then fails the
  teardown and leaves the engine failed (cleared by `resetUsb`). The app's
  "Reset USB link" (`Device::reset_usb`) does not clear the engine error:
  not checked whether the app recovers otherwise.
- 2026-12-10 (TDC_Firmware): "get going on release 5 which implements those
  changes [STOP through a stall, RESET_USB, a usable longest-wait field], and
  update Dantagger to support release 5 ... backwards compatible with release
  4 ... Make the necessary changes to ~/dws/Dantagger-App ... Commit and push
  everything." Done here: design 0x54440005 (125 fields, 500 bytes; releases
  1-4 still decode), `StallRecord` fields 119-124, `describe_stall_recovery`,
  `encode_reset_usb`, `Session::reset_usb` / `drain_pending` (sync reads what
  is waiting before its STOP), `SessionError::silent()`, `TdcBackend::reset_usb`
  and the automatic RESET_USB on a silent open (`reset_usb_if_silent`),
  `tdcctl reset-usb`, a run ended by a STOP in a stall reported as a failure
  with what was discarded, FakeFpga release 5 (default; `release4()`,
  `recovery_fields`, `stop_in_stall`, RESET_USB ends `wedged`). Library 0.2.0
  (struct layouts changed: new soname).
- 2026-12-10 (TDC_Firmware): **USB 2.0 must be supported.** USB 3 does not
  work on the lab PC; the FT601 runs at 480 Mb/s there. Host code, tests and
  advice must work at USB 2 as well as USB 3 (D3XX URB size 512 at 480 Mb/s
  already), and USB 2 is not to be reported as a fault.
- 2026-12-09: **Library split.** "turn Dantagger into just a library for
  talking to the board and doing measurements ... a C++ library ... a python
  library, which will be a thin-as-possible wrapper around the C++ library
  ... move the app into a separate repo, Dantagger_App ... a light-as-possible
  wrapper for the library - I install the Dantagger library, then
  Dantagger_App". Answers: (1) **`tagger-server` is not the future**: start
  from `main` (the branch stays on the remote, unmerged); (2) an install step
  for the C++ library (shared library, headers, `dantagger.pc`, default
  prefix `~/.local`), but **the Python package is not installed into the SDE
  venv by default**: it goes into whatever venv is chosen at install time,
  and **the app must not need Python**; (3) version checks between app and
  library; (4) the app repository is **public** (`dwsorensen/Dantagger-App`,
  created by the user), (5) with the app's git history. Done on branch
  `library-split` (see Decisions, "Library split"), merged into `main` and
  pushed (user request); Dantagger-App pushed.
- 2026-12-08: Countrate: "I only want the channels to show the largest text
  which is the current countrate. Remove the cumulative count total and also
  the avg / spread metrics. Push to remote and rebuild". Done: a tile shows
  its title and the last-second rate (coincidence tiles keep the window and
  the accidental estimate); the metrics and CSV are unchanged. Merged into
  `main`, pushed, rebuilt (lab PC: build with `/usr/bin/python3.10`; the
  SDE venv path in README does not exist here). Self-test 34 steps PASS.
- 2026-12-08: "add better error reporting to Dantagger" (pull first). Context:
  the board stopped answering a few minutes into a measurement at a low count
  rate ("no response from the FPGA within 3000 ms"); Au LEDs 0 blinking, 1-6
  on, 7 off (FT link up, run still active, no FT clock loss); disconnecting
  the inputs and the Au reset button did not help, replugging the Ft+ USB
  cable did, so the FT601/USB side, not the FPGA logic (TDC_Firmware audit,
  same day). Done (not committed): timeouts say what arrived while waiting
  (`Session::WaitLog`: nothing at all + when the last bytes came, DATA frames
  of a run still streaming, late responses, non-frame bytes) and name the
  command; "nothing arrived" advises replugging the Ft+ USB (the Au reset does
  not reset the FT601); stream failures (silence, no final response, no START
  ack) say the same; `StreamResult::recovery` = the recovery STOP's outcome;
  `TdcBackend::run` reports the run's own failure first (before, the STATUS of
  `lclk.off()` threw and replaced it), then the recovery and the LCLKIN-off
  error; `TdcBackend::open_notes()` (fault bits, stale frames, junk bytes,
  STOP attempts) logged by the app on connect; FakeFpga `wedged` /
  `ignore_commands`; README section.
- 2026-12-08: "Build release 4 with just the indicators on it ... Take it to
  the finish line" (TDC_Firmware). Host side done here (not committed):
  design 0x54440004 (`kDesignVersionR4`, 119 response fields; release 3's 113
  still decode), `StallRecord` (fields 113-118) in `Response::stall`,
  `describe_stalls()`, an "on connect:" note from `TdcBackend::open_notes()`,
  a `link stalls:` line in `tdcctl status`; the simulated FPGA is release 4 by
  default (`release3()` added, `stall_fields` settable); `rtl_frames` checks
  release 4 frames.

- 2026-12-08: "automatically [apply] saved comparator values to the board at
  the start of a measurement, only if they differ from what's on the board".
  Done: `Device::apply_saved_comparator_if_differs()` (synchronous, from
  `Panel::start` before the engine starts; per channel, trigger > 0.5 mV or
  hysteresis > 25 ohm off; logged). Replaces "it never changes them by
  itself"; the connect-time prompt stays. Self-test step 4 + checks.

- 2026-12-08: "make it write the event log to a file" (after the app lost the
  board with no kernel USB event). Done: `LogView` in `app/main.cpp` appends
  every line to `<data folder>/logs/dantagger-YYYY-MM-DD.log` (flushed per
  line; start/close markers; the self-test writes to its own folder).

- 2026-12-08: Countrate: "the main count/s number that is printed for each
  channel seems like it's averaged over a pretty long time period - can you
  make it just print the average over the last second". Done: the tile's big
  number is counts over the last second (from snapshots of the totals at
  each pull, ~10/s; the whole-capture average before 1 s and for a file
  source); "avg" under it is the whole-capture average, which CSV export and
  the metrics (`rateN`, plus new `rate1sN`) keep. Self-test checks `rate1s`.
  Repo moved `~/Desktop/Dantagger` -> `~/git/Dantagger` the same day (absolute
  `-Wl,-rpath` to `third_party/ftd3xx`: rebuild after a move).

- 2026-12-03: "When a measurement is closed I want the app to forget about
  it entirely" and "instead of entering a resistance value for hysteresis
  have a slider that shows the calculated hysteresis in mV". Done (on branch
  `pulse-width-mode`, merged into `main` and pushed 2026-12-07; see Decisions, "Closing forgets" and
  "Hysteresis slider").

- 2026-12-03: "Go ahead and implement pulse-width mode on dantagger" (after
  a feasibility report: the TDC-GPX2 has no START/STOP mode; its
  CHANNEL_COMBINE = "pulse width" times both edges of STOP1/STOP2, and
  TDC_Firmware release 3 already accepts it, so no firmware change). Goal:
  average pulse widths. Done on branch `pulse-width-mode` (merged into `main` and pushed 2026-12-07; see
  Decisions, "Pulse-width mode").

- 2026-11-16: "add the ability to track coincidences between channels" in
  the Countrate panel: an **"Add coincidence countrate"** button adds a
  tracker of coincidences per second, plotted with the other countrates; the
  user picks the channels and a window in ps; a coincidence is a tag on one
  channel within the window of a tag on the other; "if [not in] the python
  library as a measurement class ... do so"; **the coincidence's channels
  need not be active in the countrate measurement**; "verify, then merge and
  push to remote". Done on branch `coincidence-countrate`, merged into
  `main` and pushed (see Decisions, "Coincidences").

- 2026-11-16: GitHub remote `origin` = `git@github.com:dwsorensen/Dantagger.git`
  (**public** repository; SSH key `~/.ssh/id_ed25519` is the user's
  account; on the lab PC, where FIPS mode refuses Ed25519, `~/.ssh/id_rsa`, added 2026-12-08). Default branch renamed `master` -> `main`. Push only when asked.

- 2026-11-05: "Please switch to the new version ~/dws/Dantagger and remove
  the old one in SDE". Done: the SDE venv's switch was reinstalled from
  `tools/install_timetagger_hook.py` here (so `import TimeTagger` is this
  package), and `SDE/Dantagger` was moved to the desktop trash. (The old
  copy only spoke Release 1; with Release 3 on the board it failed with
  "response payload length 452 (expected 436)". Its folder also shadowed
  this package when a script ran from SDE, because the switch appends
  `python/` to `sys.path`.)

- 2026-10-22: Unify both projects here: one C++ backend that talks to the
  board; C++ libraries for live computation of every measurement type; a
  Python library exposing them "just like current Dantagger, don't really
  change it"; a standalone C++ measurement app (layout and design conventions
  of the TDC Control app, but a significant rewrite) that exposes every
  measurement type the Python library has, talking to the C++ components
  directly (no Python). Start, configure and stop any of them; several
  running at once; flexible window management (share one window, split into
  separate windows, or tabbed pages). **Every measurement panel at the level
  of detail of the old Live 2D Histogram page.**
- 2026-10-22: Copy/edit into this directory only. **Do not change
  `../FPGA/TDC_Firmware` or `../SDE/Dantagger`** (until the user says so).
  (`SDE/Dantagger` no longer exists: removed 2026-11-05, see below.)
- 2026-10-22, answers to the plan:
  1. Support firmware releases 1 and 2 (copy TDC_Firmware's working tree, which
     has the uncommitted release-2 host code).
  2. Python stays strict (`SettingsBusyError` while a user-started
     measurement runs). The app applies trigger/hysteresis/delay changes during
     acquisition by stopping the run, applying, and restarting.
  3. **Per-channel input delays only** (Swabian `setInputDelay` convention).
     No per-measurement "instant shift" delays and no view-margin machinery in
     the app (maybe later).
  4. Python's **never-save rule is unchanged**. The app: every measurement has a
     save option (default off) that writes the **unprocessed tag stream** into
     the data folder here (`data/`). Every measurement can run on the **live
     stream or on a saved tag file**.
  5. TimeTagStream panel: trigger/hysteresis configuration, "stream to disk
     for X seconds", start/stop.
  6. **Trigger levels and hysteresis in the app are persistent and shared
     across measurements.**
  7. Keep Countrate vs trigger, LED controls and the `tdcctl` CLI; drop the
     Tk GUI; **no StartStop** mode.
  8. Python and the app never run at the same time; each gives a clear error
     if the FT601 is busy.
  9. Docking: use the best docking library (Dear ImGui docking branch).
  10. Frames: release 2 = shortest safe frame (tdcctl's automatic choice);
      release 1 = 24 + 20 bits until 16 + 18 is tested on the board. **Show in
      the app which release is loaded and what the frames are** (config panel).
      **Superseded 2026-10-22 (later): release 2 default = 24 + 18 bits**
      (user: "I want 24, 18 to be the default"), after discussing the 6-bit
      index's re-anchoring at low rates.
- 2026-10-22 (later): "take a look at release 2 ... give me instructions" for
  the first hardware test: `docs/HARDWARE_TEST_R2.md`.
  11. **Neither the app nor Python resets anything on connect/open** (no
      trigger/hysteresis defaults applied; read back what the board has).
      Python still configures and calibrates the GPX2 on the first open after
      plug-in (that is setup, not a reset).
  12. Python package lives here (`python/Dantagger`). Since 2026-11-05 the
      SDE venv's `TimeTagger` switch points here (see below).
  13. `git init` here; commit at the end of the work session. The app is
      called **Dantagger**.
- 2026-10-22: **`icon.png` (repository root) is the app's icon "in this and
  future releases".** `build.py` embeds it at every app build (`icon_source()`:
  RGBA at 16-256 px; Pillow if available, else a pure-Python decoder that
  matches it); the app sets it on its main window and on measurements in
  their own windows; X11 class `Dantagger`. Replace the file to change it.
- 2026-10-22: **2D histogram zoom**: click and drag a region on the map and
  it is measured again to fill the view: adjust the bin widths and delays,
  never the number of bins. Axes stay 0 to max (delays not subtracted);
  shared delays are changed even if other panels use those channels; an axis
  that cannot move (STOP = START, or x STOP = y STOP) is fine as is; Back and
  Reset zoom; bin widths clamped to at least 1 ps; the zoom is not exactly a
  crop (first STOP after the START) and that is fine.
- 2026-10-22: "make that firmware change. Package it into release 3 and make
  sure it's super safe for my board" (compact 4-byte records), then "one
  thread receiving data and the other processing it" (done first). Answers:
  **`../FPGA/TDC_Firmware` is "firmly in-limits"** (editable; its released
  folders stay frozen); freeze Release 2 first and record the day's hardware
  results; **"Dantagger should speak release 3, don't worry about the older
  libraries"**; commit at the end. The board may be used for commands when
  the user says so ("You can use the board again"); loading the FPGA stays
  the user's.
- Carried over from both projects: hardware access is the user's (do not
  load the FPGA, run commands on the board only when asked); commit only when
  asked; one heavy job at a time (N95, 4 cores, 7.7 GB, shared machine; no
  CMake).

## Decisions (2026-10-22)

- **One board backend for both releases.** `core/tdc_backend.cpp` uses
  TDC_Firmware's release-2-aware host library (copied from its working tree).
  Each run takes the GPX2 configuration and clocking from a STATUS at its
  start (decoder: divisions, LSB, widths, coarse tick 10 ns / 8 ns, latency
  spread from `tdcctl::max_result_latency_us`) and refuses runs that
  `tdcctl::capture_problem` rejects.
- **Decoder for short reference indices.** The release-2 policy frame has a
  6-bit index (8 us wrap). The decoder chooses the wrap only while the
  prediction error (latency spread + clock-ratio uncertainty x gap) stays
  below 0.45 wrap, else re-anchors to the coarse clock; each re-anchor starts
  a new clock-ratio segment (before, a re-anchor could mix a wrong wrap into
  the ratio). Simulated: exact to the ps with +-95 ppm and 1 us jitter; one
  re-anchor after a 2 s silence.
- **Frame policy** in `dt::policy_gpx_config` (both the app and Python):
  release 2 24 + 18 bits (11.9 M events/s per channel at 250 MHz DDR, 2.1 s
  wrap), DDR unless the last calibration was SDR; release 1 24 + 20 SDR.
- **The setup follows the last successful calibration** (state file:
  divider code and `ddr`), so a release-2 fallback rate calibrated once in the
  app's TDC page survives power cycles and is used by Python too. **One state
  file per release** (`<serial>.json` release 1, as SDE/Dantagger;
  `<serial>.release2.json`): power cycles bring back release 1 from flash
  while release 2 is tested from RAM, and neither overwrites the other.
- **Opening applies nothing** (`Backend::current_trigger/hysteresis`,
  `Tagger::sync_from_backend`). Python's first open after power-up still
  configures and calibrates (setup, not a reset). The app connects with
  `SetupMode::none` and offers "Set up the board" (same state file).
- **App settings rule:** `SettingsPolicy::restart`; device commands that need
  an idle board (GPX2, calibration, scan, count) are refused while
  measurements run (`Tagger::exclusive(..., false)`); LEDs and comparator
  changes pause and resume the run.
- **Timed windows cover captured time.** `Engine::dispatch` moves a running
  window's end out by any gap between runs inside it. Found because SDE's
  tomography flow test failed about half the time (also with the original
  SDE/Dantagger): a window begun while the previous run was ending lost the
  gap, so a Counter bin of the window length never completed.
- **Saved tag streams = raw FPGA records** (`dt::StreamRecorder`, a
  `RecordTap` on the backend's reader thread with its own writer thread;
  `dt::FileBackend` decodes them like live data). Same format as
  `tdcctl stream` (FILE + FILE.json, extra sidecar keys: runs, comparator,
  channel mask). A recording that joins a run late gets a synthetic START, one
  that ends early a synthetic END. Python never registers a tap.
- **App measurement panels use the library's measurement classes** (no
  separate accumulators); per-panel delays and the old app's instant-shift
  windows were dropped (user answer 3); delays are per channel.
- Diagnostics added to Histogram/HistogramND are counted in locals and stored
  once per block (members aliased the histogram writes: -20 % on
  HistogramND).
- **2D panel limit** 4096 bins per axis, 1,048,576 in all (the library allows
  more; the app copies the data 10 times a second).
- Docking: Dear ImGui 1.90.9-docking (same release as before, ImPlot 0.16
  unchanged), multi-viewport on (separate OS windows through XWayland here).

- **USB buffering (2026-10-22, user's first app session on release 2):**
  constant FPGA overflow warnings with ch 1-3 at high rate while the PC was
  saturated (SDE `tomography_bootstrap_gui.py` with 4 workers, 0 % idle,
  3 GB swap). Read-only diagnosis: USB 3 at 5 Gb/s; no app thread pegged;
  the tight spot was 8 x 4 KiB transfers in flight + the FPGA's 8192-record
  FIFO (~1 ms at full speed) that the D3XX library thread must keep serviced.
  Now 64 transfers in flight and a 4096-buffer library queue
  (`TdcOptions::usb_urb_count/usb_queue_buffers`, env `DANTAGGER_USB`,
  fallback to the defaults if refused); transfer size unchanged (4 KiB = one
  frame: a lone response still completes its transfer, no low-rate delay).
  `build/usb_bench` compares settings on the board. **Not yet measured on the
  board.**
- **Three threads per board (2026-10-22, user: "one thread receiving data
  and the other processing it").** `TdcBackend::run`: `dt-receive` only reads
  USB and checks frames (`Session::stream_batches`, one call per DATA frame)
  and hands each read's records to `dt-decode` through a 256 MB
  `RecordQueue`; `dt-decode` runs the taps (rate bar, recorder) and the record
  decoder and pushes chunks to the engine; `dt-engine` merges and measures.
  Threads are named (`top -H`). ThreadSanitizer: clean (run with `setarch
  $(uname -m) -R`, this kernel's ASLR otherwise breaks TSan). Board, live
  inputs, 2026-10-22: **23.35 M tags/s for 6 s, 0 dropped**; receive 56 %,
  decode 49 %, engine 61 % of a core (the single-thread design dropped at
  12.6 M/s). Link ceiling measured with `usb_bench`: ~28 M records/s
  (~225 MB/s, test pattern; 58 M pattern events, 0 wrong). Next limit: the
  engine thread (~35-38 M/s estimated).

- **Release 3 compact records (2026-10-22).** TDC_Firmware PROTOCOL.md 3.4:
  START flag bit 0, 4-byte words (event = stop 18 | channel 2 | ref low 12;
  EPOCH word = ref bits 23:12 when they change; markers HEAD/HI/LO; PAD to
  1007 words per frame). `tdcctl::Session::stream_batches` expands them
  (`CompactExpander`) to 64-bit records as they arrive (an event gets the
  last marker's coarse time), so the decoder, taps, recorder files and old
  tools see one format; `DecoderConfig::coarse_uncertainty_ps` (2^14 + 16
  ticks) widens the wrap budget and the watermark margin; sidecars carry
  `record_format` / `coarse_uncertainty_ticks` for the file backend.
  `TdcBackend` uses compact records automatically when
  `tdcctl::compact_problem` allows (release 3, 12-24 index bits, <= 18 stop
  bits; the 24 + 18 policy does); `TdcOptions::compact` / env
  `DANTAGGER_COMPACT=0|1`. `CompactPacker` = the FPGA packer in software
  (FakeFpga, tests; `rtl_frames` checks it word for word against RTL frames).
  Release 3 shares release 2's state file (same receive path). The app's TDC
  page shows the record format.

- **2D zoom** (`panel_hist2d.cpp`): left drag with auto-fit on; the STOP
  channels' delays move by the corner (x STOP = y STOP: both by the smaller
  corner, bins widened to cover the rectangle), bin width = span / bins
  rounded, >= 1 ps. A running panel stops, the delays go through
  `Device::set_delay`, and it starts again (cleared) once `Device::idle()`.
  Back / Reset zoom restore bin widths and delays (in memory, not in the
  session file).

- **Coincidences (2026-11-16).** Swabian `Coincidence` / `Coincidences` as
  virtual channels (`core/virtual_channels.hpp`), not a separate measurement,
  so every measurement can count them (Countrate, Counter, Correlation,
  Histogram, HistogramND, TimeTagStream) and Python scripts use the Swabian
  API. The engine runs the registered virtual channels over each merged
  block (before dispatch, engine mutex; nothing when none exist), in
  registration order, and inserts each tag **right after the tag that made
  it** (Swabian's order; sorting equal times by channel number broke chained
  coincidences on tied tags, found by the dense oracle stream). Semantics
  measured on Swabian 2.22.6 (14 hand cases + random/dense oracle streams):
  latest tag of every other group channel within `t - tag < window`
  (strict; same time counts); nothing used up; group = set; window 0 never
  fires. Channels 5-31 (`kMaxChannel`; measurement arrays are
  `kChannelSlots` = 32), lowest free number, never one still read by another
  virtual channel; a new run or an OverflowBegin clears the memory; only
  `CoincidenceTimestamp.Last`; start/stop switch one on/off, not part of
  SynchronizedMeasurements. App: the Countrate panel always counts 1-4
  (tiles show the chosen ones; accidental estimate `Σ R_i ∏ (1 - e^-R_j W)`
  from them) plus one virtual channel per coincidence (max 8 per panel);
  `Panel::make(dt::Tagger&)` creates them on the tagger the panel runs on
  (live or file replay) and `adopt_edited()` swaps them with the old ones;
  coincidences on a right-hand axis by default.

- **Pulse-width mode (2026-12-03).** GPX2 CHANNEL_COMBINE 2: GPX2 channels
  3/4 time the falling edges of STOP1/STOP2. **No firmware change**: the FPGA
  only refuses code 3 (`tdc_engine.sv` `gpx_cfg_ok`) and decodes the four
  lanes alike. Naming: the core keeps channels 1-4; in this mode 3 and 4 are
  the falling edges of inputs 1 and 2, which Python and the app name -1 and
  -2 (Swabian's falling-edge numbers; `dt::pulse_width_slot/name`, Python
  `_channel`, app `ui::channel_label`); inputs 3/4 are off (Python
  `ValueError`). Trigger/hysteresis of -1 are input 1's (Python `_input`);
  delay and dead time per edge. **Hold:** the GPX2 reads a rising edge out
  only with its falling edge, so a rising-edge record arrives up to one
  pulse width late; `DecoderConfig::hold_ps` (= the max pulse width, default
  1 ms, at most 100 ms) widens the prediction error and the watermark
  margin, and `pulse_width_problem` refuses a run (and `set_pulse_width` a
  frame) whose reference index wraps within 4 x (latency + hold). Tags
  behind the watermark are counted (`DecoderStats::late`) and reported
  during the run (warning kind "late", at most once a second; Python banner)
  instead of being moved silently. Mode switch: `Backend::set_pulse_width`
  (TdcBackend reconfigures the GPX2 with the policy + combine; SimBackend
  makes falls at `width_ps` +- `width_jitter_ps`; FileBackend keeps the
  recording's mode from the sidecar `channel_combine` / `max_pulse_width_ps`,
  else register 1 of `gpx_registers`; Replay has none). Lifecycle: an
  automatic open applies the policy (mode off, as for HIGH_RESOLUTION);
  SetupMode::none keeps the board's mode and "Set up the board" keeps it;
  `reset()` turns it off. Python refuses to switch while a measurement or
  coincidence uses core channel 3 or 4 (`TimeTagger._users`, `_slots`); the
  app disables the switch while streaming. **PulseWidth** (core, Python,
  app panel): start-stop pairing (a rising tag waits; a second one replaces
  it; a falling tag with none waiting is unpaired), exact 128-bit sums for
  mean and sample std, min/max, histogram; a gap forgets the waiting edge.
  FakeFpga models the hold (`hold_rising_edges`). Simulation finding: the
  std counts every pulse, so a few glitch pairs (a dark count inside a
  pulse) widen it (24 ps for a 15 ps core in the app self-test); the fit or
  the histogram shows the core.

- **Closing forgets (2026-12-03).** Closing a panel stops it, detaches its
  measurement and virtual channels (as before), writes `session.ini` at once,
  clears its ImGui window settings (`ClearWindowSettings` at the top of the
  next frame) and, at startup, drops ini layouts of `###panel` windows not in
  the session. A panel has two numbers: `number()` (title; a new panel takes
  the lowest one no open panel has) and `id()` (internal key: window name,
  file dialogs, CSV keys, probes; never reused within a run) so no ImGui or
  ImPlot state (zoom, hidden legend items) of a closed panel reaches a new
  one. Saved raw tag files are not deleted.
- **Hysteresis slider (2026-12-03).** `ui::hysteresis_slider` (channel table
  both layouts, scan page): label = `hysteresis_mv` of the snapped step;
  position log-scale in resistance (5075 Ω left/least … 75 Ω right/most:
  75-800 Ω gets 56 % of the travel), snapped to the 257 wiper steps, all
  reachable; applied on release only (each change is an I²C write and pauses
  runs). Ω shown beside it. Python and `tdcctl` still take ohms.

- **Library split (2026-12-09).** `build.py` builds `build/lib/libdantagger.so.0.1.0`
  (soname `libdantagger.so.MAJOR.MINOR`: no stable C++ ABI, minor versions
  do not mix; run path `$ORIGIN`, FTDI's `libftd3xx.so` (soname without a
  version) copied beside it), `build/include/{dantagger,tdcctl,au2ft601}`
  (links into the tree) and `build/lib/pkgconfig/dantagger.pc` (the tree
  usable uninstalled). `--install [--prefix]` copies the library, the
  public headers (`core/*.hpp` as `include/dantagger/`, `host/include/*`),
  the `.pc` and `tdcctl` (linked to the library, run path
  `$ORIGIN/lib:$ORIGIN/../lib`), with a manifest for `--uninstall`; it
  installs nothing Python. Version: `core/version.hpp` (macros = headers,
  `dt::version()` = the loaded library; `build.py` reads the macros).
  Python: `python/setup.py` + `pyproject.toml`; the venv's pip compiles
  `python/src/module.cpp` (moved from `core/python/`) against the installed
  library found through `dantagger.pc` (`DANTAGGER_PREFIX`, else
  `~/.local`, `/usr/local`, `/usr`; pkg-config itself is not installed, the
  file is parsed), run path = the library's folder; pybind11 from
  `third_party/`; package version = the library's. `build.py --python` still
  builds the module in place for the running interpreter (tests; linked to
  `build/lib`). `_dantagger.version()` / `compiled_with`. The module no
  longer includes the private `host/src/d3xx_common.hpp`
  (`TdcBackend::list_serials()`; `host/` unchanged). Moved in from the app:
  `RateMonitor` (`core/rate_monitor.*`, namespace `dt`) and the simulated
  board signals (`core/sim_signals.hpp`, `dt::use_simulated_signals`).
  Tests: `DANTAGGER_TEST_INSTALLED=1` makes pytest use the installed
  package (the switch/SDE-stack test is skipped then).

## Status (2026-12-09)

| Part | State |
|---|---|
| Copy, provenance, build (`build.py`) | Done; `docs/PROVENANCE.md`, `docs/copied_sha256.txt` |
| Host library tests (TDC_Firmware) | 194 checks PASS 2026-12-10 (release 5: fields 119-124, RESET_USB incl. a bad argument and a wedged link, a run ended by a STOP in a stall, sync draining a run left streaming; release 4 pinned with `release4()`, its RESET_USB = BAD_COMMAND), with compact records (packer/expander round trip, bad streams, frames, FakeFpga runs, refusals); ASan/UBSan last run 2026-12-03 |
| ftcfg | 2026-12-14: `ftcfg_tests` PASS (Test_project's configuration workflow tests + 50 MHz: one-byte change, 66.67 <-> 50, preview prints `--fifo-clock 50`, apply writes once); host 199, core 4,494,044 checks PASS (the recorder "joined mid-run" check failed once under load, 524 of 4752 matched, and passed on the rerun). Used on the board: FT601 66.67 -> 50 MHz, readback and verify identical |
| Release 6 host support | 2026-12-11: host 199 checks PASS (new: release 6 decode, 20 ns stall times, clock notes, release 5 still 15 ns); core 4,494,044 checks PASS (release 6 by default; new R5 image case); Python `test_fpga_sim.py` + `test_script_flows.py` 10 PASS; RTL → host cross-check of release 6's bench frames PASS (293 frames); Dantagger-App self-test 36 steps PASS (Release 6 shown with "50 MHz"). Not on the board |
| Python USB reset | 2026-12-10: `resetUsb()` / `isUsable()`; `test_fpga_sim.py` 8 PASS (on request with settings kept, refused while measuring, a run lost to a wedged link recovered, refused by a release 4 image); core 4,494,033 checks PASS; Python suite 36 PASS + 6 skipped, the 6 SDE-dependent tests fail on the lab PC (no `~/dws/SDE`, same before the change). Not on the board |
| Release 5 host support | 2026-12-10: core 4,494,033 checks PASS (new: USB reset on open and on request, release 4 wedged: the open fails with the reason; an R4 image case); Python `test_fpga_sim.py` + `test_script_flows.py` 10 PASS; Dantagger-App self-test 36 steps PASS against `build/`. Not on the board |
| Pulse-width mode | Implemented 2026-12-03 (core, Python, app; branch `pulse-width-mode`, merged into `main` 2026-12-07). C++: PulseWidth pairing/statistics/gaps; simulated FPGA in the mode with exact widths (37.777 ns, 1.234 us, 25.001 ns with +80 ppm and 1 us latency jitter, 400 us held), late detection (400 us pulses, 10 us max), refusal with a 6-bit index, lifecycle; signal simulator (20 ns +- 30 ps); recording -> replay keeps the mode. Python `tests/test_pulse_width.py` 6 PASS. App self-test steps 26-27 (12.5 ns pulses: mean 12 499.47 ps, fit sigma 15.0 ps). **Not on the board yet** (open item 9) |
| Core C++ tests | 4,493,997 checks PASS 2026-12-03 (also ASan/UBSan; every normal-mode hardware case also checks that no tag arrives late): pulse-width mode (above), coincidence virtual channels (chunking invariance, run gap and overflow resets, numbering), release-3 (compact and 64-bit), release-2 and release-1 policy frames on the simulated FPGA, windows across run gaps, recorder -> file backend round trip (from run start, joined mid-run, time limit) |
| Python tests | 44 of 45 PASS 2026-12-03, bit-exact against Swabian (oracle), coincidences and pulse width included. `test_api_coverage` FAILS since SDE added `tomography_hist_autotune_new.py` (2026-11-23), which calls `tagger.sync()`: Dantagger has no `sync` (unrelated to pulse width; not addressed) |
| Benchmarks | as SDE/Dantagger within noise: end to end tomography set 55-59 M tags/s, HistogramND 360-372, decoder 85-99 M records/s (noisy). 2026-11-16 against `main` side by side: equal within noise except HistogramND 4 ps ~7 % lower, also with HistogramND's code reverted (code placement, not the change); Countrate 1-4 + 3 coincidences end to end ~28 M tags/s (loaded PC) |
| Install / packaging | 2026-12-09: `build.py --install --prefix` (scratch) + `pip install ./python` into a fresh venv (default build isolation worked: PyPI reachable): Python tests on the installed package 43 PASS + 1 skipped + the known `test_api_coverage`; in place 44 of 45 (same as before). Dantagger-App's self-test 34 steps PASS against the installed library and against `build/` uninstalled. **Not yet installed into `~/.local` or any real venv** (open item 10) |
| App | **Moved to Dantagger-App 2026-12-09.** Before: `build/app/dantagger`; `--selftest` 33 steps PASS 2026-12-03 (incl. pulse-width mode on/off and a Pulse width panel; closing a panel forgets it; hysteresis slider click applied and read back) (coincidences: 1+2 at 8 k/s within 1 ns, ~80/s within 100 ps, 1+3 at the accidental estimate, the Add button with channels 1 and 2 hidden), screenshots; `--snapshot` works against the simulator |
| Hardware | Release 2 on the board 2026-10-22: calibrated 250 MHz DDR, link ~28 M records/s, 23.35 M tags/s live with 0 dropped (TDC_Firmware `project_1/results/2026-10-22-release2-hw/`) |
| Release 3 | **Built and verified 2026-10-23, packaged** in TDC_Firmware `releases/release-3/` (tag `release-3`; BIN `ecc9ff7f…bad97f`): every build gate, full bench, RTL -> host cross-check with `build/rtl_frames` (271 frames, 33 compact, 0 failures), mutation 67/67. Host support here. **Not yet on the board** (open item 8) |

## Open items (need the user or hardware)

1. First hardware session: the app's `dantagger --snapshot DIR` (Dantagger-App) (STOP +
   STATUS, LCLKIN off if on), then Set up the board and a Countrate panel;
   Python `createTimeTagger()` twice (second: "setup skipped").
2. Release 1 with the 24 + 20 policy reads out at most 2.27 M events/s per
   channel; the SDE laser start runs at 2.73 MHz. That is why SDE/Dantagger
   used 16 + 18 (2.94 M/s). With release 1 and those scripts use
   `DANTAGGER_FRAME=16,18` (untested on the board) or release 2 (20.8 M/s).
3. ~~Release 2 decoding at low rates (6-bit index re-anchors)~~: resolved by
   the 24 + 18 default (simulated: no re-anchor over 30 s of silence at
   +100 ppm). The 6-bit frame remains an override and keeps its tests.
7. Release 2 bring-up on the board: `docs/HARDWARE_TEST_R2.md` (tdcctl with
   `--ref-bits 24 --stop-bits 18`, then the app and Python; fallback ladder in
   the app). USB 3 throughput (test pattern at full rate) still unmeasured.
4. Python scripts that relied on the 0.010 V / 1000 ohm defaults on open now
   get the board's values (a freshly powered board: -0.1004 V).
5. The SDE venv's `import TimeTagger` switch points here (2026-11-05). The
   user toggles it: `tools/install_timetagger_hook.py [--uninstall]`; check
   the live state with `.venv/bin/python -c "import TimeTagger;
   print(TimeTagger.__file__)"` rather than trusting notes.
6. Separate OS windows were checked only hidden (self-test); look at them on
   the desktop (XWayland).
8. Release 3 on the board: TDC_Firmware `project_1/README_HW_TEST_R3.md`
   (load to RAM, set up as release 2, `usb_bench --format both`, a compact
   stream, real signals; `DANTAGGER_COMPACT=0` falls back to 64-bit).

9. **Pulse-width mode on the board** (2026-12-03): nothing has run on
   hardware. Suggested first check: a generator pulse of known width into
   input 1, app TDC page "Pulse-width mode" on, a Pulse width panel (1 / -1),
   two widths (their difference cancels the fixed rise/fall offset); confirm
   the GPX2 readback shows register 1 = 0x2F and no "late" warnings. Open
   question for the datasheet: whether PIN_ENA_STOP3/4 must be set for
   SDO3/4 to run in this mode (the policy keeps all four enabled).

10. **Install for real** (2026-12-09): `python3 build.py --install` (into
    `~/.local`), `pip install ./python` into the venvs that need it (the SDE
    venv only if the user wants), then Dantagger-App's `build.py --install`.
    Scripts that relied on `sys.path` / `PYTHONPATH` pointing at `python/`
    keep working after `build.py --python`.

## How to work here

- Build and test: see README.md (`build.py [--python] [--tests]`,
  `pytest tests`). Use the SDE venv's Python
  (`/home/qittlab/dws/SDE/.venv/bin/python`) for the in-place module; one
  heavy job at a time. The app and its self-test: Dantagger-App
  (`--dantagger ../Dantagger/build` builds it against this tree uninstalled).
- A change of the public headers or the library's behaviour that the app
  relies on: bump `core/version.hpp` (minor for anything that changes the
  binary interface) and the app's `MIN_LIBRARY`.
- Tests that run SDE scripts use `PYTHONDONTWRITEBYTECODE=1` so nothing is
  written into SDE.
- `../SDE/Dantagger` is gone (removed 2026-11-05). `../FPGA/TDC_Firmware` may be changed
  (since 2026-10-22), never its `releases/` folders.

## Lessons

- 2026-12-08: a cleanup command after a failure (LCLKIN off, a STATUS) must
  not replace the failure's message: the board that stopped answering made
  the cleanup time out too, and only that timeout reached the user.

- 2026-10-22: a self-test that compares a frame-start snapshot with a live
  flag races (the scan finished mid-frame: "idle" but stale results). Use the
  snapshot for both.
- 2026-10-22: performance counters in a measurement's hot loop must live in
  locals; members alias the histogram writes.
- 2026-10-22: the decoder benchmark varies by ~15 % run to run on this PC;
  compare several runs before calling a regression.
- 2026-10-22: a record without its own coarse time (compact) must be
  anchored at the latest coarse time it could have, not the marker's: with
  latency jitter an earlier event can arrive after a later one and land before
  the run's base.
- 2026-10-22: `last_status()` during a run is the pre-START STATUS; check what
  a run did (record format, counts) after it ends.
- 2026-10-22: a Vivado build here can be killed by Claude Code's low-memory
  reaper (swap nearly full with the user's programs open); it is not a build
  failure. Check `free -m` first and do not restart it without asking.
- 2026-11-16: compare benchmarks against a build of `main` in a worktree
  (scratchpad), alternating runs; the PC's load moves single runs by 20 %+.
  A per-bin `fill()` of a channel-indexed array was a real 3x (Counter, 1 us
  bins) once the array grew to 32 channels; clear only the channels in use.
- 2026-11-16: doc edits by script must assert that the old text was found
  (a silent `str.replace` miss left the README's switch note stale).

## Change log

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
