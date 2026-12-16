# Four-read nocancel trial on the lab PC

Dantagger 0.3.3 · Release 6 at 50 MHz · USB 2 or USB 3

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

Check that the loaded library is 0.3.3. The app itself can remain at 0.3.0.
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
`READ TEST (nocancel): PASS` and `STATUS after the test: OK`.
All four reads should remain pending until cleanup. On failure or a hang,
stop and save the output. An idle startup hang alone is a different symptom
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

The existing cleanup waits 300 ms and aborts reads still pending. This can
clear a freeze even with automatic RESET_USB disabled. The `before-abort`
trace captures the ring before that call. A step-1 probe success therefore
cannot exclude a freeze. Compare the FPGA stall counts and the app error.
Repeat a clean run before drawing conclusions about the cause.
