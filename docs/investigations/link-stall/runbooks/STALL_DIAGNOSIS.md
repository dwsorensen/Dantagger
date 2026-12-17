# Link-stall diagnosis on the lab PC (runbook for the lab PC's agent)

> **0.3.7 update.** This is a historical procedure. Normal operation now
> uses four-read `nocancel`. To reproduce the former default explicitly set
> `DANTAGGER_READ_MODE=legacy` before launching the app or tdcctl.
> See the [current record](../README.md) before running diagnostics.

> **Status 2026-12-16:** run once, on 2026-12-15 (results in
> `../sessions/2026-12-15-diagnosis/`). Read `../README.md` first: it says
> what is known now and whether this procedure still applies.

Written 2026-12-14 for Dantagger 0.3.1; updated 2026-12-15 (0.3.2) after the
first run:

- the repositories on the lab PC are in `~/git`;
- `sudo` asks for a password there, so the user starts the capture in their
  own terminal;
- the link was USB 3 that day;
- the probe now asks STATUS after every step;
- the summary counts reads D3XX ended early as data.

The follow-up test is `READ_MODE_TEST.md`. **If you are an agent on the lab PC
and the user asked you to run the stall diagnosis: read this whole file,
then follow it step by step.** Report back as described in "What to send
back". When something here does not match what you see, stop and tell the
user; do not improvise around it.

## Background (why this exists)

The TDC board (Alchitry Au V2 + Ft+ FT601 + comparator board + TDC-GPX2)
streams time tags to the PC over the FT601 USB chip. After minutes of
streaming the link **freezes**. This has happened with every firmware
release, most recently Release 6 on the lab PC, about 5 minutes into
streaming (2026-12-14).

- The FPGA's stall record (firmware releases 4-6) says the FT601 stops taking
  data from the FPGA: its TXE_N stays high, so the FPGA cannot send. The
  FT601's clock keeps running, and PC-to-FPGA commands still arrive.
- Only resetting the FT601 clears it: RESET_USB (the app's "Reset USB link",
  `tdcctl reset-usb`) or replugging the Ft+ cable. STOP does not.
- Release 6 runs the FT601 bus at 50 MHz instead of 66.67 MHz, which gives
  the FPGA's outputs about 3 ns of timing margin instead of 0.03 ns. **It
  still freezes**, so FPGA-to-FT601 output timing is not the cause.

What is left is to find **which layer is stuck**:

1. the host software, which stopped asking for data;
2. FTDI's D3XX library or the PC's USB stack, holding the pipe;
3. the FT601's USB side, with its IN pipe out of step with the PC;
4. the FT601's FIFO side (the FPGA side): only a chip reset helps.

Two tools answer this together, from one freeze:

- **A. `tdcctl stall-probe`**, run while the board is still frozen. It tries
  the gentlest remedy first and climbs a ladder, stopping at the first step
  after which data flows again. The step that worked names the layer.
- **B. A usbmon capture** of the FT601's USB traffic, running in the
  background the whole time, plus Dantagger's own transfer trace
  (`DANTAGGER_USB_TRACE`). Together they show what the PC asked the FT601
  for in the seconds before and after the freeze, and what came back.

## Safety rules (must follow)

- **Do not program the FPGA.** Do not run `alchitry`, Vivado or any loader,
  and do not touch the flash. The board stays on Release 6 (design
  `0x54440006`).
- **Do not write the FT601's configuration.** Do not run `ftcfg apply` or
  `ftcfg restore`, and do not use FTDI's configuration tool. Release 6 needs
  the FT601 FIFO clock at **50 MHz**. You may run `ftcfg verify` or
  `tdcctl status`, both read-only.
- Run only the commands in this file. `sudo` is only for
  `tools/usb_capture.py` (usbmon needs root). The capture only watches: it
  sends nothing to any device.
- Do not touch other programs the user has running: temperature control
  scripts, other venvs, other USB devices.
- **When the board freezes, do not press "Reset USB link", do not click
  Reconnect, and do not replug anything before `tdcctl stall-probe` has
  run.** Any of those clears the stall and destroys the evidence. The probe
  does the resets itself, in order.
- USB 2 (480 Mb/s) or USB 3 (5000 Mb/s, seen 2026-12-15) are both normal on this PC. It is not a fault, so do not try to
  fix it. Everything here works at USB 2.

## Step 0: update and build (about 5 minutes)

```sh
cd ~/git/Dantagger                       # or wherever the Dantagger repository is on this PC
git pull
python3.10 build.py --install            # this PC needs python3.10 for build.py
which tdcctl                             # ~/.local/bin/tdcctl (on PATH)
tdcctl --help | grep stall-probe         # must list "stall-probe [--rehearse] [--listen-ms N]"
dantagger --version                      # "... Dantagger library 0.3.1 ...": the app loads the new library
```

The Dantagger app (`../Dantagger-App`) needs no rebuild. The library it
loads is updated by the install above, and `dantagger --version` shows which
one it loads. If the app does not start, rebuild it:
`cd ~/git/Dantagger_App && git pull && python3.10 build.py --install`.

If the user streams from Python instead of the app, reinstall the Python
package into that venv after the library install, as the README describes
(`/path/to/venv/bin/pip install ~/git/Dantagger/python`).

## Step 1: check the board (read-only)

Close every program that uses the board first. Only one program can open it
at a time.

```sh
tdcctl status
```

Expect all of these:

- `Connected to FT601 ... (USB 480 Mb/s, FT601 FIFO clock 50 MHz); TDC firmware 54440006 (release 6 ...)`;
- STATUS OK;
- `link stalls:` line(s). Copy them into the report: the record survives
  until the FPGA is power-cycled.

If the FIFO clock says 66.67 MHz, or the board answers nothing: **stop and
tell the user** (the FT601 clock pairing; see "FT601 clock pairing" in
TDC_Firmware's AGENTS.md). Do not change it yourself.

## Step 2: rehearsal on a healthy board (about 3 minutes)

This proves every tool works on this PC before the real run.

```sh
tdcctl stall-probe --rehearse 2>&1 | tee ~/stall-rehearsal-probe.txt
```

It runs every step of the ladder on the healthy link:

1. close and reopen;
2. abort the IN pipe;
3. flush the IN pipe;
4. USB port reset;
5. RESET_USB.

It sends STATUS after each step. Expect `REHEARSAL PASS` at the end. Steps
4 and 5 make the FT601 leave USB and come back, with a new device number.
That is expected. If a step fails, keep its output and tell the user. The
real run still works without that step, but say so in the report.

Then a 30 s test capture. **About `sudo`:** if `sudo -n true` fails, sudo
wants a password, which an agent cannot type. Ask the user to run `sudo -v`
in your session (with Claude Code: type `! sudo -v`), or to start the
capture in a terminal of their own with the same command. Then go on.

```sh
cd ~/git/Dantagger
sudo -n true && echo sudo ok
sudo -n python3 tools/usb_capture.py --out ~/stall-rehearsal > ~/stall-rehearsal.out 2>&1 &
sleep 5; cat ~/stall-rehearsal.out                      # names the FT601 and the method
tdcctl count 2 2>&1 | tail -3                           # some traffic: a 2 s count over the link
sleep 20
sudo -n pkill -TERM -f '^python3 tools/usb_capture.py'  # stop it (as Ctrl-C does)
sleep 3; tail -3 ~/stall-rehearsal.out                  # "capture stopped; files in ..."
python3 tools/usb_capture_summary.py ~/stall-rehearsal | head -30
```

Expect:

- `usb_capture.py` names the FT601 (`bus B device D`) and the method it
  uses: `dumpcap`, `tcpdump` or `text`. All three work. `text` needs only
  the kernel.
- The summary shows `ep 0x82 bulk` with data, and either "no stall in this
  capture" or a short gap. A gap here is idle time between commands, not a
  stall.

If `usb_capture.py` fails, `~/stall-rehearsal/capture.log` says why. Try
`--method text`. If that fails too, tell the user. The probe (A) alone is
still worth running.

## Step 3: the real run

Use one folder per attempt, named with the date and time:

```sh
D=~/stall-$(date +%Y%m%d-%H%M); echo "$D"             # write the folder name down: later steps need it
cd ~/git/Dantagger
sudo -n python3 tools/usb_capture.py --out "$D" > "$D.capture.out" 2>&1 &
sleep 5; cat "$D.capture.out"                         # check it is capturing
```

(A person can run it in a terminal of their own instead, without the `&`,
and stop it with Ctrl-C.)

Then start the program the user streams with. The user usually starts it
from their own desktop session, so give them the command. Set two
environment variables:

- `DANTAGGER_USB_TRACE`, the directory for Dantagger's transfer trace;
- `DANTAGGER_NO_AUTO_USB_RESET=1`, so that a reconnect cannot quietly reset
  the frozen FT601 before the probe.

```sh
D=~/stall-...                                         # the same folder as above
DANTAGGER_USB_TRACE="$D/trace" DANTAGGER_NO_AUTO_USB_RESET=1 dantagger
# or, for a Python script:  DANTAGGER_USB_TRACE="$D/trace" DANTAGGER_NO_AUTO_USB_RESET=1 python my_script.py
```

Then the user streams as usual: the same signals, rates and measurement that
froze before. Note the start time.

The capture keeps only the newest 2 GB (20 files × 100 MB). That is at least
about 10 minutes at full USB 2 rate, and more when the rate is lower.
`capture.log` reports its size every minute. If the freeze takes much
longer than the ring holds, that is fine: the ring always holds the newest
part. Just do not wait long after the freeze before stopping it (step 4).

## Step 4: when it freezes

The signs: the count rate drops to 0 and stays there, or the app says the
link stalled or the board did not respond. On the board, the stall display
shows LED0 and LED7 blinking in opposite phase.

Do these in order, **promptly**, within a few minutes:

1. **Note the time** (`date`) and the board's LEDs: which are on, off or
   blinking.
2. Copy the app's last log lines, or the script's error, into
   `"$D/app.txt"`.
3. **Close the app or script.** Closing it is fine; it is not a reset. Do
   not press "Reset USB link" or Reconnect first.
4. Run the probe:

   ```sh
   tdcctl stall-probe 2>&1 | tee "$D/probe.txt"
   ```

   After each step it listens, then asks STATUS. During a stall the FPGA
   drops the STATUS; once data moves again, it answers. It takes from a few
   seconds to about a minute. It prints each step and
   ends with `STALL PROBE RESULT` and a `VERDICT:` line. When the board
   recovers, it then reads the full status, including the FPGA's stall
   record, into the same output.
5. Stop the capture:
   `sudo -n pkill -TERM -f '^python3 tools/usb_capture.py'`, or Ctrl-C in
   its terminal. Then `tail -3 "$D.capture.out"` must show
   `capture stopped`. Copy `"$D.capture.out"` into `"$D/"`.
6. Summarise:

   ```sh
   cd ~/git/Dantagger
   python3 tools/usb_capture_summary.py "$D" --trace "$D/trace" --at HH:MM:SS
   ```

   Replace `HH:MM:SS` with the freeze time from 1, to the second. This
   writes `"$D/summary.txt"`.
7. If the probe ended `NOT RECOVERED`, run `tdcctl status` once more. If the
   board is still silent, tell the user. A replug of the Ft+ cable is then
   theirs to do, and so is a power cycle if even that fails. Afterwards,
   `tdcctl status 2>&1 | tee "$D/status-after.txt"` reads the stall record.

## Reading the result

The probe's verdict, by the step that brought the data back:

| Step that worked | What it means | Next |
|---|---|---|
| 1: reopen and listen | The FT601 had data all along; the host software had stopped taking it. | Look at Dantagger/app: the trace and the summary's "the PC stopped asking". |
| 2: abort the IN pipe (`FT_AbortPipe`) | FTDI's library or the PC's USB stack held the pipe. | Host/D3XX side: change how reads are queued or cancelled. |
| 3: flush the IN pipe (`FT_FlushPipe`) | The FT601's IN pipe state was stuck and a pipe-level request cleared it. | Host-side workaround possible; firmware change unlikely to be needed. |
| 4: USB port reset | The FT601's USB side was stuck. | FT601/USB side: power, cable, port, FTDI driver. |
| 5: RESET_USB (chip reset through FT_RESET_N) | Stuck inside the FT601, likely its FIFO side. | Firmware: a bus recorder in the FPGA (Release 7) to catch the last bus cycles. |
| none | Nothing short of a replug helped, or the board was not frozen. | Report the probe output and the status. |

The capture summary's `WHAT IT SAYS:` section reads it independently:

- **"The PC kept asking for data ... The FT601 answered none of them"**: the
  PC side did not stop. Together with probe steps 3-5, the FT601 is stuck.
- **"The PC stopped asking for data"**: the host software stopped reading.
  This fits probe step 1. Look at the app and library, not at the FT601.
- **USB ERRORS** (EPIPE, EPROTO, ...): the USB link itself failed (endpoint
  halted, bad handshakes). That points at the cable, the port or the FT601's
  USB side.
- **"The FT601 accepted N PC-to-FPGA transfer(s) during the gap"**: its OUT
  direction kept working, as the FPGA's record says.

The probe and the summary should agree. If they do not, say so in the
report. That disagreement is itself information.

## What to send back

Commit nothing to the repositories from the lab PC for this. Give the user
(or write into a file they can copy):

1. `"$D/probe.txt"`: the whole probe output, especially the `VERDICT:`
   line.
2. `"$D/summary.txt"`: the whole summary.
3. `"$D/app.txt"`, the freeze time, the LEDs, how long it streamed, and at
   what rate.
4. The `tdcctl status` output from before (step 1) and after (the probe's
   own status, or `status-after.txt`).
5. `"$D/trace/"`: Dantagger's trace files. They are small; send them all.
6. `"$D/devices.log"`, `"$D/capture.log"` and `"$D/meta.json"`.

The raw capture (`usbmon*.pcap*` or `usbmon-text-*.txt`, up to 2 GB) stays
on the lab PC unless asked for. Do not delete it until the user says so.

A short first message is enough:

> Froze at HH:MM:SS after N min at R tags/s. Probe: recovered at step K (name) / not recovered.
> Summary: the PC kept asking / stopped asking; USB errors: none / ...
> Files: <paths>.

## Troubleshooting

- `tdcctl stall-probe` says the board is busy: a program still has it open.
  Close the app or script, then check `pgrep -a dantagger` and
  `pgrep -af python`.
- `usb_capture.py: expected exactly one FT601`: give `--serial S` (the
  serial `tdcctl status` prints).
- `/dev/usbmonN` missing: the script loads `usbmon` itself (`modprobe
  usbmon`). If that fails, `--method text` uses debugfs, which the script
  mounts itself.
- Not enough disk: the script lowers the file count to fit. Check its first
  lines. `--files 10` keeps 1 GB.
- The summary runs out of memory: `--max-mb 100` reads only the newest
  100 MB.
- The summary picked the wrong gap: give `--at HH:MM:SS`. It lists every gap
  of 1 s or more, and how much of each one the PC spent asking for data.
