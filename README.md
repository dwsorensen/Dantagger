# Dantagger

Software for the TDC board (Alchitry Au V2 + Ft+ FT601 + comparator board +
TDC-GPX2 daughterboard; firmware in `../FPGA/TDC_Firmware`, releases 1 and 2).
One package with four faces over one C++ core:

- **`dantagger-server`** (`build/dantagger-server`): keeps the board open
  and shares it. The app and every Python script are its clients, all at
  the same time; they start it themselves when it is not running.
- **The Dantagger app** (`build/app/dantagger`): every measurement type as a
  panel; any number running at once on the live stream or on saved tag
  files; panels as tabs, side by side, or in their own windows.
- **The Python library** (`python/Dantagger`): the Swabian-compatible
  `TimeTagger` replacement the SDE scripts use. Same API as
  `SDE/Dantagger`.
- **`tdcctl`** (`build/tdcctl`): the board's command-line tool from
  TDC_Firmware, unchanged.

```
FT601 (D3XX) ─ host/  tdcctl library: transport, protocol, session, calibration, simulated FPGA
            └─ dantagger-server (one process per board)
                 TdcBackend (all releases) → RecordDecoder → board delays → tag ring (shared memory)
                 board settings · exclusive sections (tunnel) · raw recordings · rate monitor
                      │ Unix socket (commands, events) + read-only ring (decoded chunks)
                 ┌────┴───────────────────────────────┐
            client library (core/, in each program): RemoteBackend → Merger → Engine → measurements
                 Countrate · Counter · Histogram · Correlation · HistogramND · TimeTagStream · PulseWidth
                 virtual channels: Coincidence (channels 5-31, counted by any measurement)
                 input delays, dead times: each program's own
                 FileBackend (saved tag streams) · SimBackend (synthetic signals)
     ├─ python/Dantagger   pybind11 module + the Swabian-style API
     └─ app/               Dear ImGui (docking) + ImPlot app, links the client library
```

## Build

CMake is not installed on the lab PC; `build.py` drives g++. Run it with the
Python the module is for (the SDE venv's 3.12):

```sh
PY=/home/qittlab/dws/SDE/.venv/bin/python
$PY build.py               # Python module + dantagger-server + tdcctl
$PY build.py --app         # + the app (build/app/dantagger, portable copy in build/app/dist/)
$PY build.py --tests       # + C++ tests (host library, core 4.49 M checks, server: build/server_tests)
$PY build.py --asan        # the C++ tests under AddressSanitizer + UBSan
$PY build.py --bench       # + build/bench
$PY -m pytest tests        # Python tests (bit-exact against the Swabian library where installed)
build/app/dantagger --selftest /tmp/dt-selftest   # the app against the simulated FPGA (36 steps, screenshots)
```

The app needs, to build: `libgl-dev libx11-dev libxrandr-dev libxinerama-dev
libxcursor-dev libxi-dev`. At run time only a desktop with an OpenGL driver
(X11 or XWayland). Another Linux computer: copy `build/app/dist/` (the binary
and `libftd3xx.so`); the FT601 needs the same udev rule as here; the file
dialogs use `zenity`. The core is compiled for x86-64-v3 (AVX2).

## The server

One process, `dantagger-server`, keeps the board open; the app and every
Python script talk to it, several at once. Nothing needs starting by hand:
the first program that wants the board starts the server (double fork, its
log in `~/.local/state/dantagger/server.log`), and the server stays when the
programs leave, with the board open and calibrated.

```sh
build/dantagger-server                # in the foreground (Ctrl-C ends it); the only FT601 board
build/dantagger-server --simulate     # the simulated FPGA with the app's simulated signals
build/dantagger-server --status       # the board, who is connected, rates
build/dantagger-server --stop         # ends a running server (the board closes)
```

Options: `--socket PATH`, `--serial S`, `--state-dir DIR`, `--ring-mb N`
(tag ring, default 256 MiB, ~1 s at the link's top rate), `--no-open`,
`--quiet`. The socket: `$DANTAGGER_SERVER`, else
`$XDG_RUNTIME_DIR/dantagger/board.sock` (else `/tmp/dantagger-<uid>/`); one
server per socket. Clients find the binary next to their own library or
program, or at `$DANTAGGER_SERVER_BIN`.

**What is shared and what is not.**

- **The board's settings are global:** trigger levels, hysteresis, the
  resolution mode, pulse-width mode and the **board delays**. A change by one
  program pauses the run briefly (the firmware refuses comparator commands
  while streaming), and every other program that is measuring gets a warning
  naming who changed what (Python: the banner "ANOTHER PROGRAM CHANGED THE
  BOARD DURING A MEASUREMENT"; the app: its log). The app keeps another
  program's trigger and hysteresis as its saved values, so it does not put
  its own back at the next start.
- **Everything else is each program's own:** measurements, input delays
  (`setInputDelay`, the app's channel table), dead times, coincidence
  channels. The server decodes the board's records once and publishes the
  decoded tags; each program merges, delays and measures them itself.
- **Board delays** (`setDelayHardware` / `getDelayHardware` in Python, the
  "Board delays" card on the app's Comparator page) shift a channel's tags
  for every program before its input delays. They are a server setting, not
  a firmware feature (the firmware has none), so they are lost when the server
  exits and are not in raw recordings.

**Streaming.** The board streams while any program measures. A program
that starts during another's run joins it (its first tags are the run's
next ones); a program that stops keeps its demand 250 ms, so a quick
stop / start does not restart the board. A program that falls more than the
ring behind (~1 s at full rate) gets an "overflow" warning and a gap in its
timeline; the others are not slowed down.

**Device commands that need the board to themselves** (Set up the board,
calibration, trigger scan, Count 1 s, the GPX2 and LVDS pages, LEDs) run
in an exclusive section: the program's own `tdcctl` session talks to the
board through the server (same commands on the wire as before), while the
others' runs pause. The ones that must not interrupt anybody (calibration,
scan, count, GPX2) are refused while another program measures: "other
programs are measuring on this board: …". A program that dies inside a
section is cleaned up after (the board is re-synchronised).

**Opening.** `createTimeTagger()` connects; the first open after the board is
plugged in still configures and calibrates. While other programs share the
board, an open leaves a set-up board exactly as it is (their resolution and
pulse-width mode stay); alone, it behaves as before (defaults applied, as the
single-program library did).

**Raw recordings** ("save raw tags", TimeTagStream "stream to disk") are
written by the server, where the raw records are; the paths are the
program's (absolute), on this computer.

**When the board fails** mid-run (e.g. the FT601 stops answering), every
program measuring gets the error. The server then stops the run the FPGA may
still be streaming; if the board does not answer, it closes it, and the next
program that measures opens it again (replug the Ft+ USB cable first: the Au
reset does not reset the FT601).

**Without the server.** `createTimeTagger(direct=True)` (or env
`DANTAGGER_DIRECT=1`) opens the board in the script's own process as before:
nobody else can use it meanwhile, and a running server holds it (the error
says so). `createTimeTagger(simulate="fpga")` and the app's `--simulate` run
a server inside their own process.

## The app

```sh
build/app/dantagger              # the board
build/app/dantagger --simulate   # a simulated board: 1 MHz laser on ch 4, detectors on 1 and 2 (31.55 / 31.75 ns), Poisson on 3
build/app/dantagger --server SOCKET   # a dantagger-server on another socket (default: the one Python uses too)
```

**Icon.** `icon.png` in the repository root is the app's icon: every app
build embeds it (no file is needed next to the binary), and the window class
is `Dantagger` (for a desktop launcher's `StartupWMClass`).

**Board.** The app is a client of `dantagger-server` (see above): scripts can
measure on the board while the app does. Connecting changes nothing on the board. The sidebar and the
*TDC-GPX2 & LVDS* page show the firmware release and the capture format
(e.g. *Release 2 (design 0x54440002) · 24 + 18-bit frames (42 bits), DDR at
LCLKIN 250 MHz: at most 11.90 M events/s per channel*). If the board is not
configured and calibrated (after a power cycle), **Set up the board** does
what the Python library does on its first open: GPX2 configuration with the
frame policy, LVDS calibration, recorded in the same state file, so scripts
started later skip their setup. The manual GPX2 configuration, link test,
phase and LCLKIN controls of the TDC Control app are on the same page.

**Frame policy.** Release 2: a 24-bit reference index and 18 stop bits (1 ps
LSB), DDR: 11.9 M events/s per channel at 250 MHz, and a 2.1 s index wrap,
so times unwrap safely at any count rate. Release 1: SDR, 24 + 20 bits.
Python uses the same (`DANTAGGER_FRAME=REF,STOP` or `frame=` overrides it
there). The setup calibrates at the LCLKIN rate and data rate (SDR/DDR) of
the last successful calibration: a fallback chosen once on the TDC page (if
250 MHz DDR does not work on the board) stays in use, also after power
cycles and in Python. Each release has its own calibration state file
(`~/.local/state/dantagger/<serial>.json` for release 1, as SDE/Dantagger;
`<serial>.release2.json`), so switching releases loses neither.

**Channels (shared, persistent).** Trigger level, hysteresis, input delay and
dead time per channel are shared by every measurement and saved for the next
session (`~/.config/dantagger/channels.ini`). Hysteresis is a slider labelled
with the TLV3901's typical hysteresis in mV (rough, interpolated from the
datasheet); it sets the HYS rheostat (75 … 5075 Ω, log scale, snapped to the
257 steps; more mV = less resistance) and is applied when you let go. They can be changed while
measurements run: the board's run stops, the change is applied and streaming
resumes (the FPGA takes no comparator commands while it streams); the
measurements keep their data, and their capture time excludes the gap. If the
board's comparator differs from the saved values when the app connects (e.g.
after a power cycle) the app says so and offers *Apply the saved values* or
*Keep the board's values*. Starting a measurement applies the saved trigger
level and hysteresis of every channel whose board value differs (and only
those) before it takes data, and says so in the event log. Input delays use
the Swabian `setInputDelay` convention (added to every tag of the channel,
exactly, in software).

**Pulse-width mode** (TDC-GPX2 & LVDS page, *Firmware and board setup*):
the GPX2 times inputs 1 and 2 on both edges. Rising edges stay channels 1
and 2; falling edges become channels **-1** and **-2** (everywhere in the
app: pickers, channel table, rate bar, plots); inputs 3 and 4 are off (their
GPX2 channels time the falling edges). *longest pulse* (default 1 ms) is how
long tags are held back for a rising edge the GPX2 has not sent yet (it
sends one only together with its falling edge); a longer pulse is reported
in the log and its times are moved. Stop the measurements before switching.
Then use a **Pulse width** panel (below). No firmware change is involved
(the FPGA already accepts the configuration); see *Pulse widths* under the
Python library for what the numbers mean.

**Measurement panels.** *+ New measurement* (sidebar or the Measurements
menu): Countrate, Counter, Histogram, Correlation, 2D Histogram
(HistogramND), TimeTagStream, Pulse width. These are the C++ classes of the Python
library, so their numbers are the library's (bit-exact against Swabian).
Every panel has:

- **Source**: the live stream, or a saved tag file (read as fast as the
  computer can).
- **Start** (clears), **Continue** (keeps adding up), **Stop**, **Clear**;
  **Run for** *X* s of tag time (Swabian `startFor`), 0 = until Stop.
- **save raw tags** (off by default): while it runs, the unprocessed record
  stream (all channels, markers included) goes to the data folder as
  `NAME_YYYYmmdd_HHMMSS.bin` + `.bin.json`. The Python library never saves
  tags; only the app does, and only when asked.
- Settings (applied on Start, or *Apply* while running, which clears), the
  shared channel table, and the view:
  - **Countrate**: rate tiles (the rate over the last second only), rate
    history plot, CSV (counts / capture, Swabian). **Add coincidence countrate** (up to 8): the
    coincidences per second of the chosen channels (two or more) within a
    window, as a tile (with the accidental rate the inputs' rates imply,
    `Σᵢ Rᵢ ∏ⱼ≠ᵢ (1 − e^(−Rⱼ·W))`) and a line in the history plot, on its own
    right-hand axis by default (*coincidence axis*). A coincidence is a tag on
    one of the channels while every other one had a tag less than the window
    before it (Swabian `Coincidence`, below). Its channels need not be shown;
    the input delays apply first. Each is a virtual channel of the board
    (27 at a time over all panels); a warning says when one counts nothing
    although its channels count (window too narrow for their offset).
  - **Counter**: rolling trace per channel, counts or rate, statistics per
    channel (last, mean, std, min, max, var/mean — 1 for Poisson), hover
    readout, CSV.
  - **Histogram** and **Correlation**: the TDC Control app's histogram plot:
    units, log y, auto-fit / zoom, hover readout, display merging, totals and
    warnings, live Gaussian fit (tallest peak or envelope of a comb) with
    errors and χ²/dof, CSV with the fit. Correlation also normalised (g2).
  - **2D Histogram**: the TDC Control app's 2D page: heatmap, log colour,
    colour maps, hover readout, display merging, starts / stops / pairs /
    outside / abandoned, the 1D projection at any angle (slider, arrows,
    keys) with its own CSV. Drag a rectangle on the map (auto-fit on) to
    measure that region again with the same bin counts: new bin widths (at
    least 1 ps) and the STOP channels' input delays (shared, so other panels
    on those channels move too); the axes stay 0 to max. Back / Reset zoom.
  - **TimeTagStream**: *Start streaming* writes the raw stream of the chosen
    channels for *Stream for* seconds of FPGA time (or until Stop), with the
    channel table open for trigger and hysteresis; shows the recording, the
    tags per channel, the newest tags, and the session's recordings with
    *open in a new Countrate / Counter / Histogram / Correlation / 2D
    Histogram* buttons. With a saved file as source it inspects that file.
  - **Pulse width**: rising and falling channel (default 1 and -1), the
    exact mean width (full precision, ± its standard error), the spread
    (standard deviation of every pulse), count, rate, min, max, unpaired /
    replaced edges, and the histogram plot of the Histogram panel (fit, CSV).
- **Windows.** Every panel and setup page is a dockable window: drag a tab to
  dock it elsewhere, split, or pull it out into its own OS window. Presets
  (sidebar, Layout menu): **Tabs**, **Grid** (measurements side by side),
  **Windows** (each measurement in its own window). Right-click a measurement
  in the sidebar: show, own window / dock back, rename, duplicate, close.
  Panels, their settings and the layout are restored at the next start
  (`~/.config/dantagger/session.ini`, `imgui.ini`; `--reset-layout`).
  **Closing a measurement forgets it entirely**: it is stopped, removed from
  the session file at once (not only at a clean exit), its window layout is
  cleared, and the next new panel reuses its number with no state carried
  over. Raw tag files it saved in the data folder are kept.

Also from the TDC Control app: the **rate bar** (live rate per channel and
FPGA drops, whatever is running), **Comparator** (shared channel table, 1 s
count, LEDs, board status) and **Countrate vs trigger**.

The data folder is `data/` in this repository when the app runs from
`build/app/` (else `~/Dantagger-data`); File > Choose the data folder
changes it, `--data DIR` or `DANTAGGER_DATA` too.

The event log (bottom of the window) is also appended to
`<data folder>/logs/dantagger-YYYY-MM-DD.log`, one file per day, with the
date, time and level of each line and markers where the app started and closed.

When the board stops answering, the message says what reached the PC while
the app waited, which tells the likely cause:

- **"nothing at all arrived from the board"**: the USB link or the FT601 is
  not passing data (or the FPGA is not running the TDC image). The FPGA's
  reset button does not reset the FT601; unplug and replug the Ft+ USB cable.
- **"N DATA frames of run ... arrived"**: the FPGA is still streaming and has
  not acted on the command.
- **"responses to other commands arrived"**: answers are late or out of step.

A failed run is reported with its own failure first ("streaming from the TDC
board failed (after X s, N DATA frames): ..."), then what happened to the STOP
sent afterwards and to switching LCLKIN off. On connect, the log also notes
what the board reported: fault bits (e.g. "USB link was lost since the FPGA
reset"), and frames or bytes left over from a run that was still streaming.

TDC firmware release 4 (design 0x54440004) adds a **link-stall record**: the
FPGA notes every time a frame waited 0.5 s or more while the FT601 refused
data, and keeps the last one's details through unplugging the Ft+ cable and
the reset button (not through a power cycle). On connect the log then says,
for example, "on connect: the FPGA recorded 1 USB link stall since it was
configured ... The last lasted 212 s and never ended ...; a DATA frame was
waiting, 412 of its 1024 words already taken by the FT601; during a run, 5120
DATA frames into it; the PC had sent data the FPGA could not read".
`tdcctl status` prints the same as `link stalls:`. While a stall lasts, the
board's LED7 blinks opposite LED0 (the stall display, TDC_Firmware
`PROTOCOL.md` §5). Releases 1-3 have no record and work as before.

## The Python library

```python
import sys; sys.path.insert(0, "/home/qittlab/dws/Dantagger/python")   # or PYTHONPATH
import Dantagger as TimeTagger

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
- **Both firmware releases**, with the frame policy above (release 1 now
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

## USB buffering

The FPGA's event FIFO holds 8,192 records (under 1 ms at full USB 3 speed).
Dantagger keeps 64 USB transfers of 4 KiB in flight (TDC_Firmware's tools: the
D3XX default 8) and a 4,096-buffer library queue (default 256), so short
pauses of this computer (a busy CPU) do not overflow it. The transfer size
stays one FPGA frame, so there is no added delay at low rates.
`DANTAGGER_USB=URBS,QUEUE` overrides it (app and Python; `0,0` = the
library defaults); if the driver refuses the values the open falls back to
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
board: `build/app/dantagger --snapshot DIR` (connects: STOP, STATUS, LCLKIN
off if on; screenshots of the Comparator and TDC pages).

## Files

| Path | What |
|---|---|
| `build.py` | the build (see above) |
| `host/` | TDC_Firmware's host library and `tdcctl` (copied; changes in `docs/PROVENANCE.md`) and its tests |
| `core/` | the Dantagger core: `tdc_backend` (board, all releases, frame policy, taps), `record_decoder`, `merger`, `engine`, `measurements`, `tagger`, `file_backend`, `recorder`, `sim_backend`, `rate_monitor`, `python/module.cpp`; the server: `server` (board owner), `remote_backend` (the client side), `ipc` (socket messages, shared-memory tag ring), `chunk_sink`, `sim_signals` |
| `server/` | `dantagger-server`'s `main.cpp` |
| `python/Dantagger/` | the Python package (`_dantagger*.so` is built into it) |
| `app/` | the app: `main.cpp` (window, docking, sidebar, rate bar, layouts, self-test), `device` (board worker, shared channel settings, scan, pulse-width mode), `panel` (panel base, channel table), `panel_*.cpp` (the seven types; Pulse width is in `panel_hist1d.cpp`), `pages` (setup pages), `ui_common`, `config` |
| `tests/` | Python tests (`test_server.py`: two programs on a `dantagger-server --simulate`), `tests/cpp/test_core.cpp`, `tests/cpp/test_server.cpp`, the Swabian oracle |
| `bench/` | benchmarks |
| `switch/`, `tools/` | the `import TimeTagger` switch and its installer; the Swabian usage scanner; `usb_bench.cpp` |
| `third_party/` | FTDI D3XX 1.1.8, pybind11 3.1.0, Dear ImGui 1.90.9-docking, ImPlot 0.16, GLFW 3.4, portable-file-dialogs 0.1.0 |
| `docs/` | `HARDWARE_TEST_R2.md` (release 2 bring-up), `PROTOCOL.md` (firmware), provenance, the SDE Dantagger plan and API scan |
| `data/` | saved tag streams and exports (not in git) |
