# Four-read nocancel trial on the lab PC

> **0.3.7 update.** This is a historical procedure. Normal operation now
> uses four-read `nocancel`. To reproduce the former default explicitly set
> `DANTAGGER_READ_MODE=legacy` before launching the app or tdcctl.
> See the [current record](../README.md) before running diagnostics.

Dantagger 0.3.6 · Release 6 at 50 MHz · USB 2 or USB 3

> **Status 2026-12-16: ready for the measurement.** The idle check passed
> on the lab PC with 0.3.5 (bellamd2, 11:33 and 11:38). 0.3.3 and 0.3.4
> could not end zero-timeout reads: D3XX's abort ended 1 of 4. Since 0.3.5
> the teardown never aborts. It asks the FPGA for one STATUS reply per waiting
> read, and those replies fill the reads. See
> [the session](../sessions/2026-12-16-nocancel-idle/README.md).
>
> **0.3.6:** the first long run lost one DATA frame at 277 s and failed
> ([session](../sessions/2026-12-16-nocancel-run/README.md)). Since 0.3.6 a
> nocancel run **goes on after a lost frame**, so it can reach the freeze
> window. Each loss prints `Dantagger: nocancel: N DATA frame(s) lost at
> the host (sequence A-B, R records); marked as an overflow, the run
> continues` on the terminal. Note the time of that line. The app shows the
> usual "EVENTS WERE LOST" overflow banner, and after the run a
> `lost_frames` line. Compact events right after a gap are dropped until
> the time context is restored, so no event gets a wrong time.

Test whether the freeze still occurs without reads expiring during streaming.
Use the same port, signals and measurement as the December 16 stress run.
Keep the current FPGA image and FT601 configuration. No sudo, usbmon or raw
tag recording needed. Run on hardware only at the user's request.

**If already frozen**, skip setup. Close the app and run
`tdcctl stall-probe` before any other board command, reconnect or reset.
See the [investigation rules](../README.md#rules-for-working-on-this).

## Build and check idle reads

Close the app first. In one Bash terminal on the lab PC, run

```bash
cd ~/git/Dantagger && git pull --ff-only && python3.10 build.py --install
dantagger --version
```

Check that the loaded library is 0.3.6 or later (0.3.3 hangs and 0.3.4 fails in the teardown; 0.3.5 ends the run at a lost frame). The app itself can remain at 0.3.0.
Then run

```bash
set -o pipefail
D=$(mktemp -d "$HOME/nocancel-XXXXXX")
echo "$D"
tdcctl status 2>&1 | tee "$D/status-before.txt"
```

Check for Release 6, 50 MHz and STATUS OK. Record the stall count.
Stop on a mismatch. With the board idle, run

```bash
DANTAGGER_READ_MODE=nocancel DANTAGGER_USB_TRACE="$D/idle" \
  timeout -k 5s 30s tdcctl read-test 3 2>&1 | tee "$D/read-test.txt"
```

Require four 4 KiB reads, successful timeout setting (0 ms),
`reads: 4 full, 0 ended part-filled ... 4 ended at the teardown by frames
asked for`, `READ TEST (nocancel): PASS` and `STATUS after the test: OK`.
The reads stay pending while the board is idle, and four STATUS replies end
them at the teardown. The trace shows four `w`, one `Q 0 FT_OK 4 4` and four
`C ... FT_OK 4096`. On failure or a hang, stop and save the output. An idle startup hang alone is a different symptom
from a freeze while streaming.

## Run one measurement

From the same terminal start the desktop app with

```bash
DANTAGGER_READ_MODE=nocancel DANTAGGER_NO_AUTO_USB_RESET=1 \
  DANTAGGER_USB_TRACE="$D/run" dantagger
```

Confirm the app log says `read mode nocancel: up to 4 x 4 KiB` and
`pipe timeout 0 (none), polled`. Record the start time. Aim for 2–3 hours
at the usual ~4 MB/s or until the first freeze. The two-second silence
watchdog is still active. A trace event W means a poll deadline passed
while the USB read remained pending.

- **Freeze** — note the time and LEDs, save the app log, close the app,
  then immediately run `tdcctl stall-probe 2>&1 | tee "$D/probe.txt"`.
  Do this before STATUS, reset, reconnect or replug. Stop if the probe fails.
- **Clean run** — stop the measurement, save the app log and close the app.

After a clean run or successful probe, run

```bash
tdcctl status 2>&1 | tee "$D/status-after.txt"
grep -h '^# note: nocancel' "$D"/run/*-close.txt
```

## Interpret the result

Keep the small trace folder and record elapsed time, stall counts before
and after, read totals and any probe result. Check the **before teardown**
line for full reads and zero part-filled, empty and error completions.
Unexpected completions mean the zero-expiry condition needs investigation.

At the end of a run the teardown waits 300 ms. It then sends one STATUS
command per read still waiting and waits up to 2 s for the replies.
**It never calls `FT_AbortPipe`**, which can end a freeze. After a clean
stop the trace's `# note: nocancel mode` line should report `4 ended at the
teardown by frames asked for` and no `never ended`.

On a freeze the FPGA cannot answer. The reads stay pending (`4 never ended
(left to close)`, `USB read cleanup failed`), and the app's STOP and
LCLKIN-off time out. That is expected. Closing the app releases the reads
(`FT_Close`), and the freeze is left for `tdcctl stall-probe`. Compare the
FPGA stall counts before and after.

The trial changes read size, depth and expiry together. Repeat a clean run
before drawing conclusions about the cause.
