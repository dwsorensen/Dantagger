# Read-mode test of the link stall (runbook for the lab PC's agent)

> **0.3.7 update.** This is a historical procedure. Normal operation now
> uses four-read `nocancel`. To reproduce the former default explicitly set
> `DANTAGGER_READ_MODE=legacy` before launching the app or tdcctl.
> See the [current record](../README.md) before running diagnostics.

> **Historical procedure for 0.3.2.** Stress ran on December 16 and
> nocancel blocked before START. See [the results](../sessions/2026-12-16-readmode/).
> Use [the four-read trial](NOCANCEL.md) for 0.3.3.

Written 2026-12-15 for Dantagger 0.3.2. **If you are an agent on the lab PC
and the user asked you to run the read-mode test: read this whole file, then
follow it step by step.** It builds on `STALL_DIAGNOSIS.md` (the first
diagnosis run); read that file's "Safety rules" too. Report back as
described in "What to send back". If something here does not match what you
see, stop and tell the user. Do not improvise around it.

## Background

The first diagnosis run (2026-12-15, `~/stall-20261215-1233`; analysis in
TDC_Firmware `project_1/results/2026-12-15-release6-stall/notes.md`) showed:

- The stall is the FT601's **IN read session** getting stuck. The PC asks
  for data and the FT601 sends none. Its buffers fill, so the FPGA sees
  TXE_N held high.
- **FT_AbortPipe clears it.** The probe reported step 5, but the FPGA's
  228 s stall length and the capture show that step 2 brought the data
  back. The probe only listened, and the FPGA had nothing left to send.
  The probe now also asks STATUS after every step.
- While streaming, FTDI's D3XX library ends each of Dantagger's 256 KiB reads
  after ~100 ms whether or not it is full. **33 reads a second ended
  part-filled** (and 45 empty); 89 % of the data arrived in such reads.
  FTDI's own D3XX README describes a hang of this kind that needs an abort.

**Hypothesis:** a read ended part-filled eventually leaves the FT601's read
session stuck. This test changes how the PC reads and nothing else (no
firmware, no FT601 setting). It does so through one environment variable,
`DANTAGGER_READ_MODE`:

| Mode | What the PC does | Prediction if the hypothesis is right |
|---|---|---|
| `default` | As before: 8 reads of 256 KiB, ended by D3XX at ~100 ms. | Stalls after 5-17 min (as so far). |
| `stress` | 64 reads of 256 KiB, started 1.6 ms apart, pipe timeout 10 ms: **many more reads ended part-filled**. | **Stalls much sooner** (a minute or two). |
| `nocancel` | 64 reads of exactly one 4096-byte frame, no pipe timeout: every read ends full when its frame arrives, **no read ends part-filled**. | **No stall** in an hour or more. |

D3XX may ignore the pipe-timeout part of these settings: on 2026-09-23 it
ignored 500 ms. Step 2 measures this. The other half of each mode works
either way:

- staggering gives stress about 20x more part-filled reads;
- one-frame reads keep nocancel's reads from ending part-filled.

## Safety rules

All of `STALL_DIAGNOSIS.md` "Safety rules" apply. In short:

- do not program the FPGA or write the FT601's configuration (it stays at
  50 MHz for Release 6);
- run only the commands here;
- leave other programs alone;
- **when the board freezes, run `tdcctl stall-probe` before any Reset USB
  link, Reconnect or replug.**

Also:

- `DANTAGGER_READ_MODE` changes only how this PC reads from the FT601.
  Nothing is written to the board. A stress-mode freeze is the same freeze
  as before and clears the same way (the probe, or RESET_USB).
- Set the variable only on the commands below. Do not export it in a shell
  profile.
- **`sudo` asks for a password on this PC.** The user starts the capture in a
  terminal of their own. Give them the exact command.

## Step 0: update and build

The repositories on this PC are in `~/git`:

```sh
cd ~/git/Dantagger && git pull && python3.10 build.py --install
tdcctl --help | grep -A2 read-test        # must list "read-test [SECONDS]"
dantagger --version                       # "... Dantagger library 0.3.2 ...": the app loads the new library
```

If `dantagger` does not start, rebuild it:
`cd ~/git/Dantagger_App && git pull && python3.10 build.py --install`.

Make the folder for this test:

```sh
D=~/readmode-$(date +%Y%m%d-%H%M); mkdir -p "$D"; echo "$D"   # write the folder name down
```

## Step 1: check the board (read-only)

Close the app first.

```sh
tdcctl status 2>&1 | tee "$D/status-before.txt"
```

Expect all of these:

- `FT601 FIFO clock 50 MHz`;
- `TDC firmware 54440006`;
- `STATUS: OK`.

The `link stalls:` line gives the stall count so far, so later stalls can be
counted. If anything else shows, stop and tell the user.

## Step 2: what each mode does on this PC (board idle, ~1 minute)

```sh
for m in default stress nocancel; do
  DANTAGGER_READ_MODE=$m tdcctl read-test 3 2>&1 | tee "$D/read-test-$m.txt"
done
```

Each run holds the mode's reads for 3 s while the board sends nothing, and
reports how they ended. Read the `READ TEST (...)` line:

- `default`: "D3XX ended idle reads after about 100 ms by itself".
- `stress`: either "the 10 ms pipe timeout is in effect" or "D3XX ignored the
  10 ms pipe timeout". Both are fine: note which.
- `nocancel`: either "the pipe timeout of 0 is in effect (the waiting reads
  were aborted at the end, as designed)" or "D3XX ignored the pipe timeout of
  0". Both are fine: note which. If it was ignored, nocancel still avoids
  part-filled endings but not empty ones, and the result must be read that
  way.
- Every run must end with `STATUS after the test: OK`.

If a run hangs for more than 30 s, press Ctrl-C (`kill` it if needed). Then
run `tdcctl status`. If that answers nothing, run `tdcctl reset-usb`. Stop
and report.

If the board is configured and its signals are connected, a short real count
in each mode shows that streaming works:

```sh
for m in default stress nocancel; do
  DANTAGGER_READ_MODE=$m tdcctl count 5 2>&1 | tee "$D/count-$m.txt"
done
```

Expect a `COUNT` line with rates, then `USB <mode> mode, reads: ...`:

- `nocancel`: almost all "full" and **0 "ended part-filled"**;
- `stress`: many "ended part-filled".

If `count` fails because the GPX2 or LVDS is not configured, skip it. The
app configures the board in step 3.

## Step 3: stress run (about 30 minutes)

1. **The user** starts the capture in their own terminal and leaves it
   running:

   ```sh
   cd ~/git/Dantagger && sudo python3 tools/usb_capture.py --out <D>/stress-capture --files 60
   ```

   Replace `<D>` with the folder from step 0. `--files 60` keeps 6 GB, the
   newest part; give fewer if `df -h ~` shows less than 8 GB free. The
   script prints `app trace folder (writable by you): DANTAGGER_USB_TRACE=...`.

2. Start the app in stress mode. The user starts it from their desktop, so
   give them the command:

   ```sh
   DANTAGGER_READ_MODE=stress DANTAGGER_USB_TRACE=<D>/stress-capture/trace DANTAGGER_NO_AUTO_USB_RESET=1 dantagger
   ```

   The app's log line `USB: read mode stress: up to 64 x 256 KiB streaming
   reads, submitted 1562 us apart ...` confirms the mode. If it says
   `read mode default`, stop: the variable did not reach the app.

3. Stream **as on 2026-12-15**:
   - the same signals, rates and measurement (~3.9 MB/s over USB then);
   - reads end part-filled only while data flows, so the rate matters;
   - note the start time.

4. **When it freezes**, follow `STALL_DIAGNOSIS.md` step 4, items 1-4:
   1. note the time and the LEDs;
   2. save the app log to `<D>/stress-app-N.txt`;
   3. close the app;
   4. run `tdcctl stall-probe 2>&1 | tee <D>/stress-probe-N.txt`.

   Then start the app again with the same command and stream again. Stop
   after **3 freezes, or 30 minutes of streaming in all**. No freeze in 30
   minutes is a result too.

5. The user stops the capture with Ctrl-C. Then summarise each freeze:

   ```sh
   cd ~/git/Dantagger
   python3 tools/usb_capture_summary.py <D>/stress-capture --trace <D>/stress-capture/trace \
       --at HH:MM:SS --out <D>/stress-summary-N.txt
   ```

   Run it once per freeze, with that freeze's time. A freeze older than the
   capture ring holds is not in it. Say so, and rely on the probe and the app
   log for that one.

## Step 4: nocancel run (at least 1 hour, 2 if possible)

The same as step 3, with these changes:

- capture folder `<D>/nocancel-capture`, still with `--files 60`;
- the app gets `DANTAGGER_READ_MODE=nocancel` and
  `DANTAGGER_USB_TRACE=<D>/nocancel-capture/trace`;
- the log line must say `read mode nocancel: up to 64 x 4 KiB streaming
  reads (one frame each) ...`;
- stream with the same signals and rates for **at least 60 minutes** of
  streaming;
- file names start with `nocancel-` instead of `stress-`.

Past stalls came after 5-17 minutes. If stalls came at random with an
average of about 10 minutes, a clean hour would happen by chance about
0.25 % of the time.

If it freezes, do step 3 item 4 once and stop: one freeze in nocancel mode
is the answer.

**Note:** in nocancel mode, when the app's run ends, Dantagger ends the
reads still waiting with FT_AbortPipe. That may clear the freeze before the
probe runs, in which case the probe reports `recovered at step 1`. That is
expected. The freeze still shows in:

- the app's error;
- the capture;
- the FPGA's stall record (`tdcctl status`: the stall count goes up).

Run `tdcctl status 2>&1 | tee <D>/status-after.txt` at the end of the test
whatever happened.

## Reading the result

| Stress | Nocancel | Meaning |
|---|---|---|
| freezes within a few minutes | no freeze in ≥ 60 min | **Confirmed:** reads ended part-filled trigger the stall. Next: nocancel-style reading becomes Dantagger's default. |
| freezes no sooner than 5-17 min | no freeze in ≥ 60 min | The read pattern matters but not in the way the stress lever tests. Likely still the reads. |
| freezes sooner | freezes | Endings matter, but not only part-filled ones. Check `read-test-nocancel.txt`: if D3XX ignored timeout 0, nocancel still ended empty reads. |
| no change | freezes at the usual rate | Not the reads. Back to the FT601 / firmware side. |

For each run, compare from `summary`'s "Reads on 0x82" line:

- reads ended part-filled per second of streaming (12-15 baseline: 33.1);
- reads ended empty per second (baseline 44.8).

That is the measured dose; the freeze times are the effect.

## What to send back

Write `<D>/REPORT.md` like last time's report, beginning with this table:

| Mode | Streamed (min) | Freezes | Time to each freeze | Part-filled endings/s | Empty endings/s | Probe verdicts |
|---|---|---|---|---|---|---|

Then add the `READ TEST` lines of step 2 and anything that did not match this
runbook. Zip `<D>`, leaving out the raw captures (`usbmon*`) if the zip would
pass ~200 MB, and give the user the zip.

Keep the raw captures on the lab PC until told otherwise.
