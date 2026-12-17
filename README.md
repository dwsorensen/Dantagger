# Dantagger

The library for the TDC board (Alchitry Au V2 + Ft+ FT601 + comparator board
+ TDC-GPX2 daughterboard; firmware in `../FPGA/TDC_Firmware`): it talks to the
board, decodes its records into time tags and runs the measurements on them.

- **The C++ library** (`libdantagger.so`, version in `core/version.hpp`): the
  board backend (every firmware release), the record decoder, the
  measurements, saved tag streams, the simulated FPGA.
- **The Python library** (`python/`, package `Dantagger`): a thin pybind11
  wrapper over the C++ library with the Swabian-compatible `TimeTagger` API
  the SDE scripts use.
- **`tdcctl`**: the board's command-line tool from TDC_Firmware, unchanged.

The **Dantagger app** is its own repository,
[Dantagger-App](https://github.com/dwsorensen/Dantagger-App) (until
2026-12-09 it was `app/` here): install this library, then the app.

```
FT601 (D3XX) ─ host/  tdcctl library: transport, protocol, session, calibration, simulated FPGA
            └─ core/  TdcBackend (all releases) → RecordDecoder → Merger → Engine → measurements
                      Countrate · Counter · Histogram · Correlation · HistogramND · TimeTagStream · PulseWidth
                      virtual channels: Coincidence (channels 5-31, counted by any measurement)
                      pulse-width mode: both edges of inputs 1, 2 (falling = channels -1, -2)
                      FileBackend (saved tag streams) · StreamRecorder (raw record files)
                      RateMonitor (rate bar tap) · SimSignals (the simulated board's signals)
     = libdantagger.so + include/dantagger, include/tdcctl, include/au2ft601 + dantagger.pc
         ├─ python/       pybind11 module + the Swabian-style API (pip install into any venv)
         └─ Dantagger-App the measurement app (separate repository)
```

## Install

The C++ library (CMake is not used; `build.py` drives g++), into `~/.local`
by default:

```sh
python3 build.py --install                 # lib/libdantagger.so (+ FTDI's libftd3xx.so beside it),
                                           # include/{dantagger,tdcctl,au2ft601}, lib/pkgconfig/dantagger.pc, bin/tdcctl
python3 build.py --install --prefix DIR    # elsewhere
python3 build.py --uninstall [--prefix DIR]
```

C++ programs: `#include "dantagger/tagger.hpp"` etc., and the flags from
`lib/pkgconfig/dantagger.pc` (`-I PREFIX/include -L PREFIX/lib -ldantagger
-Wl,-rpath,PREFIX/lib`). The shared library's soname is
`libdantagger.so.MAJOR.MINOR`: C++ has no stable binary interface, so a
program built against another minor version does not load it (rebuild the
program). `dt::version()` is the loaded library's version, `DANTAGGER_VERSION`
the headers'.

The Python package is installed separately, into the venv you choose, after
the C++ library (`build.py --install` installs no Python):

```sh
/path/to/venv/bin/pip install /path/to/Dantagger/python                  # library in ~/.local (or /usr/local, /usr)
DANTAGGER_PREFIX=DIR /path/to/venv/bin/pip install /path/to/Dantagger/python
/path/to/venv/bin/pip install -e /path/to/Dantagger/python               # editable: Python edits apply at once
```

pip builds the module for that venv's Python and links it to the installed
`libdantagger.so` (nothing else to set at run time). It needs g++ and the
Python headers; pybind11 is the copy in `third_party/`. Offline, add
`--no-build-isolation` (the venv then needs `setuptools`). numpy is the only
Python dependency. After updating the C++ library, reinstall the package.

## Build and test (development)

```sh
PY=/home/qittlab/dws/SDE/.venv/bin/python
$PY build.py               # build/lib/libdantagger.so, build/tdcctl, build/usb_bench
$PY build.py --python      # + the module in place (python/Dantagger), for the Python running build.py
$PY build.py --tests       # + C++ tests (host library, core 4.49 M checks)
$PY build.py --asan        # the C++ tests under AddressSanitizer + UBSan
$PY build.py --bench       # + build/bench
$PY -m pytest tests        # Python tests on the in-place module (bit-exact against the Swabian library where installed)
DANTAGGER_TEST_INSTALLED=1 /path/to/venv/bin/python -m pytest tests   # the package pip installed in that venv
```

`build/` is also usable uninstalled: `build/lib/pkgconfig/dantagger.pc`
points at `build/lib` and `build/include` (links into the tree), e.g. for
`DANTAGGER_PREFIX=build` or the app's `build.py --dantagger
.../Dantagger/build`. The core is compiled for x86-64-v3 (AVX2).

## The Python library

```python
import Dantagger as TimeTagger              # pip installed (see Install), or PYTHONPATH=<repo>/python after build.py --python

tagger = TimeTagger.createTimeTagger()      # first open after power-up: configure + calibrate (~1-2 s)
tagger.setTriggerLevel(1, 0.05)
sync = TimeTagger.SynchronizedMeasurements(tagger)
rate = TimeTagger.Countrate(sync.getTagger(), [1])
hist = TimeTagger.Correlation(sync.getTagger(), 1, 4, 10, 3000)
sync.startFor(int(1e12))
sync.waitUntilFinished()
print(rate.getData(), hist.getData().sum())
TimeTagger.freeTimeTagger(tagger)
```

The API, semantics and behaviour are those of `SDE/Dantagger` (see its
README; `docs/SWABIAN_API_USAGE.md`, `docs/GAMEPLAN.md`), with these changes
(user, 2026-10-22):

- **Opening changes no setting.** Trigger levels and hysteresis are read back
  from the board (`getTriggerLevel` returns what the board has; a freshly
  powered board reports −0.1004 V, DAC code 0). `reset()` still applies the
  defaults (0.010 V, 1000 Ω). The first open after power-up still configures
  the GPX2 and calibrates.
- **Every firmware release** (1 to 6), with the frame policy above (release 1 now
  24 + 20 bits, the format proven on the board; it was 16 + 18; release 2
  24 + 18).
- `startFor(d)` now always covers exactly `d` of captured tag time: if the
  board's run restarts inside the window (a run that was still ending when
  the window began, or an autostarted measurement's settings change), the
  window's end moves out by the gap. Before, such a window ended short (a
  `Counter` bin of the window length then never completed; seen in the
  tomography flow test).

**Coincidences** (2026-11-16): `Coincidence(tagger, channels,
coincidenceWindow=1000)` and `Coincidences(tagger, groups, window)` are
Swabian's virtual channels; count them with any measurement through
`getChannel()` / `getChannels()`:

```python
c = TimeTagger.Coincidence(tagger, [1, 2], coincidenceWindow=1000)   # 1 ns
rate = TimeTagger.Countrate(sync.getTagger(), [1, 2, c.getChannel()])
```

A tag on a group channel makes a coincidence tag at its time when every other
group channel's latest tag is less than the window before it (the same time
counts; exactly the window does not). Nothing is used up (1, 2, 2 within the
window: two coincidences); a group is the set of its channels; window 0 never
fires; groups may contain virtual channels. The tag follows the tag that made
it in the stream. All of this was measured on Swabian 2.22.6 (virtual tagger)
and is checked bit for bit against it (`tests/oracle`, random and dense
streams, chained groups). Differences: only `CoincidenceTimestamp.Last` (the
others raise `NotImplementedError`); virtual channels run from creation
(`start()` / `stop()` switch one; `SynchronizedMeasurements` does not); a
new board run or an overflow clears their memory; numbers 5-31, at most 27 at
a time, freed with the object (`setInputDelay` etc. stay 1-4).

**Pulse widths** (2026-12-03): the TDC-GPX2's pulse-width mode
(`CHANNEL_COMBINE` = "pulse width", datasheet v1-03 pp. 24 and 36-37) times
inputs 1 and 2 on both edges. There is no START/STOP mode on the GPX2 (the
older TDC-GPX had one); every edge is a time tag, so a width is a difference
of two tags.

```python
tagger.setPulseWidthMode(True)              # reconfigures the GPX2 (no recalibration)
pw = TimeTagger.PulseWidth(tagger, 1, binwidth=10, n_bins=10000)   # input 1: rising 1, falling -1
pw.startFor(int(1e12)); pw.waitUntilFinished()
print(pw.getMean(), pw.getStd(), pw.getCount())   # ps; exact over every pulse
h = TimeTagger.Histogram(tagger, -1, 1, 1, 50000)  # the Swabian way works too
```

- Channels: rising edges 1 and 2, falling edges **-1** and **-2** (Swabian's
  falling-edge numbers); inputs 3 and 4 are off (`ValueError`).
  `getChannelList()` is `[1, 2, -1, -2]`. Trigger level and hysteresis of -1
  are input 1's; input delay and dead time are per edge (Swabian).
- `PulseWidth(tagger, rising=1, falling=-rising, binwidth, n_bins)`
  (Dantagger only): each falling tag pairs with the rising tag before it;
  `getMean()`, `getStd()` (every pulse: rare glitches inside a pulse widen
  it; the histogram's peak does not), `getMin()`, `getMax()`, `getCount()`,
  `getData()` / `getIndex()` (bins), `getStats()` (with unpaired / replaced /
  out-of-range counts). Without pulse-width mode give the falling channel
  (e.g. 3 for one signal split into inputs 1 and 3: input 3 is wired
  inverted on the board).
- `setPulseWidthMode(on, max_pulse_width=1e9)`: the GPX2 sends a rising
  edge only once its falling edge is in, so tags are held back up to
  `max_pulse_width` ps (1 ms; at most 100 ms). Longer pulses are flagged
  (*TAGS ARRIVED LATE* banner) and measured too short. It refuses a frame
  whose reference index wraps within that (the 24-bit default wraps every
  2.1 s), and refuses to switch while a measurement or coincidence uses
  channel 3, 4, -1 or -2 (their meaning would change). `reset()` and every
  `createTimeTagger()` turn it off.
- What a width means: the time the comparator output is high, at its
  trigger level and hysteresis, plus a fixed offset between the rising and
  falling paths (two GPX2 channels, the comparator's rise/fall delays, the
  LVDS buffer's pulse skew, up to 60 ps). Changes of the width are measured
  directly; an absolute width needs one calibration with a known pulse.
  Each edge has ~20 ps rms (HIGH_RESOLUTION off, on a ~44 ps step); pulses
  not locked to the 8 MHz reference average that out, so the mean of N
  pulses has an error of about 28 ps / sqrt(N).
- Limits (datasheet): pulses at least 2 ns, 20 ns after a pulse before the
  next (more with HIGH_RESOLUTION); two records per pulse, so 11.9 M
  pulses/s per input at 250 MHz DDR, about 14 M/s over USB in all.

`import TimeTagger` → Dantagger: `switch/` and `tools/install_timetagger_hook.py`
point at *this* package. The SDE venv's switch pointed here from 2026-11-05
(when `SDE/Dantagger` was removed) until it was uninstalled on 2026-11-06:
`import TimeTagger` there is Swabian again. Toggle it with
`tools/install_timetagger_hook.py [--uninstall]`.

## A USB link that stops passing data

TDC firmware release 4 records **link stalls** (the FT601 refusing data from
the FPGA for 0.5 s or more); release 5 adds two ways out (TDC_Firmware
`PROTOCOL.md` §2.4, §3.5): a STOP during a stall ends the run at once (the
run fails with "the USB link stalled ... discarded", saying how much was
lost), and **RESET_USB**, which makes the FPGA reset the FT601 (it leaves USB
and enumerates again). Dantagger:

- reports the stall record on open (`TdcBackend::open_notes()`, the app's
  "on connect:" lines) and in `tdcctl status` (`link stalls:`, `link
  recovery:`);
- reads what is waiting before its connect-time STOP;
- **resets the FT601 by itself when the board answers nothing at all on
  open** (`TdcOptions::reset_usb_if_silent`, on by default): RESET_USB, wait
  for the device to come back (a new USB device number; at most 10 s),
  reopen, try again. With release 4 or older images RESET_USB does nothing
  and the open fails with the reason (replug the Ft+ cable);
- `TdcBackend::reset_usb()` on request (the app's "Reset USB link"), in
  Python `tagger.resetUsb()` (refused while a measurement runs; clears the
  failure of a run the wedged link ended; `tagger.isUsable()` is False if the
  board did not come back: free it and create it again), and
  `tdcctl reset-usb` (works when the board answers nothing).

All of it works at USB 2 (480 Mb/s) as at USB 3.

### Finding which layer is stuck (`docs/investigations/link-stall/runbooks/STALL_DIAGNOSIS.md`)

The freeze recurs with release 6 (FT601 bus at 50 MHz), so it is not the
FPGA's output timing. Three tools localise it from one freeze; the runbook
`docs/investigations/link-stall/runbooks/STALL_DIAGNOSIS.md` says how to run them (written for an agent on the
lab PC):

- `tdcctl stall-probe`, run while the board is still frozen, climbs a
  ladder and stops at the first step after which data flows:
  1. reopen and listen;
  2. `FT_AbortPipe` on the IN pipe;
  3. `FT_FlushPipe`;
  4. USB port reset (`USBDEVFS_RESET`);
  5. RESET_USB.

  The step that worked names the layer: host software, D3XX/USB stack, the
  FT601's IN pipe, its USB side, or its FIFO side. Once data flows it reads
  the full status. `--rehearse` runs every step on a healthy link, with
  STATUS after each.
- `sudo python3 tools/usb_capture.py --out DIR` records the FT601's USB
  transfers with usbmon (dumpcap, tcpdump or the kernel's text interface) in
  a ring of files (2 GB by default), plus the FT601's bus and device number
  over time. It only watches.
- `DANTAGGER_USB_TRACE=DIR` makes the library keep its last 20 000 FTDI
  calls (open, submit, complete, read, write, abort, flush) and write them to
  DIR on close and when streaming reads return no data for 1 s.
  `DANTAGGER_NO_AUTO_USB_RESET=1` stops the open-time RESET_USB, so a
  reconnect cannot clear a freeze before the probe.

**Streaming reads (0.3.7)**

The app, Python and tdcctl use `nocancel` by default. The connection log
names the active mode. Set `DANTAGGER_READ_MODE` before opening the board.

| Value | Streaming reads | Missing DATA frame during a run |
|---|---|---|
| Unset, empty, `default` or `nocancel` | Four 4 KiB reads, no expiry, polled | Log sequence and records, mark the gap and continue |
| `legacy` | Previous default, up to eight 256 KiB reads, D3XX expiry | Fail |
| `stress` | Request 64 staggered 256 KiB reads with 10 ms timeout | Fail |

A [lab trial](docs/investigations/link-stall/sessions/2026-12-16-nocancel-capture/README.md)
ran about 20 hours at ~4 MB/s without a freeze, with 15 missing DATA frames.
Peak throughput and longer runs remain unverified. For diagnostics only,
launch with `DANTAGGER_READ_MODE=legacy dantagger` or
`DANTAGGER_READ_MODE=stress dantagger`. These modes can reproduce the freeze.

Polling preserves the two-second silence watchdog. Setup failures stop
the run. The default introduces no automatic recovery during acquisition.
The [lab procedure](docs/investigations/link-stall/runbooks/NOCANCEL.md)
describes the original trial.

With the board idle, `DANTAGGER_READ_MODE=nocancel tdcctl read-test 3`
checks that all four reads stay pending while idle and tests STATUS
afterward. D3XX does not end zero-timeout reads, and its abort did not
either, so at the end of a run the four reads are filled with STATUS
replies (one 4 KiB frame each) and the replies are dropped. Nothing aborts
the IN pipe, so a freeze is left intact for `tdcctl stall-probe`. On a
freeze the reads stay pending until the device is closed. In this mode only,
a missing DATA frame within an established stream does
not end the run: the gap is marked as an overflow, compact events after it
wait for a fresh EPOCH word and marker, and the terminal and the app's log
report the loss. The overflow marker counts missing records (up to 4095)
for a host gap and lost events for an FPGA FIFO overflow. Its total is not
an exact event count. Set
`DANTAGGER_USB_TRACE=DIR` to save the recent calls and read totals. The
app's `USB:` log line identifies the mode.

`python3 tools/usb_capture_summary.py DIR --trace DIR/trace [--at HH:MM:SS]`
turns the capture into a report:

- per endpoint, the transfers and how they ended;
- the gaps in data from the FT601;
- for the stall: the reads the PC had waiting and how much of the gap it
  kept asking, the commands accepted, USB errors, device-number changes, the
  transfers around its start, and the trace lines;
- a plain reading of all this;
- how the PC's reads ended (full, early with bytes, early empty, per second
  of streaming) and how long they lived.

## The FT601's FIFO clock (release 6)

TDC firmware **release 6** is release 5 with the FT601 bus at **50 MHz**; it
needs the FT601's FIFO clock set to 50 MHz. **Releases 1-5 need 66.67 MHz.**
`ftcfg` (built and installed with `tdcctl`) sets it; it changes only that
byte of the FT601's stored configuration, writes once and reads all of it
back:

```sh
ftcfg preview --serial 000000000001 --fifo-clock 50 --evidence-dir DIR   # read-only: shows the change
# then the `ftcfg apply ... --expect-current-sha256 HEX ... --confirm-write` line it prints
ftcfg verify --serial 000000000001 --expected DIR/apply/apply-expected.bin --evidence-dir DIR2   # read-only
```

(`--fifo-clock 66` for releases 1-5; `ftcfg restore` writes a saved image
back; `ftcfg help`.) FTDI's FT60X configuration tool (Windows) does the same. Dantagger accepts an FT601 at either clock,
shows it on connect (`tdcctl`: `(USB 480 Mb/s, FT601 FIFO clock 50 MHz)`; the
app's link text), and when the board answers nothing it says which releases
the FT601's clock suits (an image paired with the other clock is silent: the
FPGA leaves the bus alone). Release 6's FT-cycle fields count 20 ns cycles;
the stall record's times are converted accordingly.

## USB buffering

The four outstanding one-frame streaming reads are separate from the
D3XX buffering parameters for synchronous reads. The app and Python
request 64 URBs and a 4096-buffer queue. `DANTAGGER_USB=URBS,QUEUE`
overrides those requests. Use `0,0` for library defaults. If the driver
refuses the values the open falls back to
the defaults and says so (log, `info()`). `build/usb_bench` measures the
board's USB throughput under several settings (test pattern or `--live`,
`--load N` busy threads to simulate a loaded computer).

**Threads.** Per open board, `dt-receive` only reads USB and checks frames,
`dt-decode` turns the records into tags (and feeds the rate bar and raw
recordings), and `dt-engine` merges them and runs the measurements, so the
FPGA's FIFO is drained even while the processing is busy. On the board,
2026-10-22: 23.35 M tags/s on four channels for 6 s with nothing dropped,
each thread at about half a core of this N95.

## Hardware status

Release 2 ran on the board with this package on 2026-10-22 (calibrated,
23.35 M tags/s live); release 3 is in flash (status OK, 2026-10-26).
**Pulse-width mode has not run on the board yet.** A first check: a
function generator's pulse of known width into input 1, the app's TDC page
*Pulse-width mode* on, a Pulse width panel (rising 1, falling -1), compare
the mean with the generator's width at two widths (the difference cancels
the fixed offset). What is tested: the whole path against the
simulated FPGA of both releases (calibration, frames, decoding with ±95 ppm
clock drift and latency jitter, drops, fallback calibrations), the app's
self-test, and the measurements bit-exact against the Swabian library.

**Release 2 bring-up: `docs/HARDWARE_TEST_R2.md`.** For a quick look at a
board: the app's `dantagger --snapshot DIR` (Dantagger-App; connects: STOP,
STATUS, LCLKIN off if on; screenshots of the Comparator and TDC pages).

## Files

| Path | What |
|---|---|
| `build.py` | the build and install (see above) |
| `host/` | TDC_Firmware's host library and `tdcctl` (copied; changes in `docs/PROVENANCE.md`) and its tests |
| `core/` | the C++ library (installed as `include/dantagger`): `tdc_backend` (board, all releases, frame policy, taps), `record_decoder`, `merger`, `engine`, `measurements`, `tagger`, `file_backend`, `recorder`, `sim_backend`, `sim_signals`, `rate_monitor`, `virtual_channels`, `version` |
| `python/` | the Python package: `Dantagger/` (the Swabian-style API), `src/module.cpp` (pybind11 bindings), `setup.py` + `pyproject.toml` (pip) |
| `tests/` | Python tests, `tests/cpp/test_core.cpp`, the Swabian oracle |
| `bench/` | benchmarks |
| `switch/`, `tools/` | the `import TimeTagger` switch and its installer; the Swabian usage scanner; `usb_bench.cpp` |
| `third_party/` | FTDI D3XX 1.1.8 (`libftd3xx.so` is installed beside the library), pybind11 3.1.0 |
| `docs/` | `HARDWARE_TEST_R2.md` (release 2 bring-up), `PROTOCOL.md` (firmware), provenance, the SDE Dantagger plan and API scan |
| `data/` | saved tag streams and exports of the app, when it ran from here (not in git; the app keeps using it if it was chosen as its data folder) |
