# Link-stall record read off the FPGA (2026-12-10)

Board: Alchitry Au V2 + Ft+ (FT601, serial 000000000001) + TDC-GPX2,
TDC firmware **release 4** (design 0x54440004, link-stall record in STATUS
fields 113-118). Host: Dantagger library `main` (2fef8e8), `build/tdcctl`.

## Sequence

1. ~09:45 MST: `build/tdcctl status` failed before any response:

   ```
   error: could not connect: the FT601 accepted no command bytes for 3000 ms (1024 of 4096 written)
   ```

   Nothing else had the FT601 open (no app, no Python, no other tdcctl).
   `lsusb` still listed the FT601 (`0403:601f`). The kernel log (last 3 h)
   had no USB events.
2. The user unplugged and replugged the **Ft+ USB cable**. The FPGA was not
   reloaded and the Au reset was not pressed, so the stall record survived.
3. ~09:49 MST: `build/tdcctl status` succeeded. The output follows.

## `tdcctl status` output (verbatim)

```
Connected to FT601 000000000001 (USB 480 Mb/s); TDC firmware 0x54440004 (release 4, LCLKIN up to 250 MHz, SDR/DDR, compact records, link-stall record)
STATUS: OK
  comparator ch1: threshold 0.4000 V (code 13118), hysteresis 2575 ohm (wiper 128)
  comparator ch2: threshold 0.4000 V (code 13118), hysteresis 2575 ohm (wiper 128)
  comparator ch3: threshold -0.1004 V (code 0), hysteresis 2575 ohm (wiper 128)
  comparator ch4: threshold -0.1004 V (code 0), hysteresis 2575 ohm (wiper 128)
  LED1: off   LED2: off
  devices: DAC OK, MCP23S08 OK, U3 OK, U8 OK, AW2013 OK, TMP117 OK
  temperature: 38.602 C (TMP117 ID 0x0117, polls 58940 ok / 0 failed)
  GPX2: configured, readback verified, measuring; PARITY pin 1 (readback parity 0, DIFFERS); INTERRUPT high
    written:  3F 0F 35 48 E8 01 C0 53 A1 13 00 0A CC CC F1 7D 00
    readback: 3F 0F 35 48 E8 01 C0 53 A1 13 00 0A CC CC F1 7D 00
    STOP pins F hits F, LVDS out on, ref index 24 bits, stop 18 bits, divisions 125000, DDR, test pattern off
  LVDS: LCLKIN 250.00 MHz (divider 0: 250.00 MHz), bit phase 0, sampling phase 38 (679 ps); MMCM locked, IDELAYCTRL ready; frames 24+18 bits DDR (1 samples per bit)
    last link test (1250000 cycles):  frames / good / bad / structure / SDO ones / FRAME ones
      ch1: 119048 / 119048 / 0 / 0 / 2500000 / 952384
      ch2: 119048 / 119048 / 0 / 0 / 2500000 / 952384
      ch3: 119048 / 119048 / 0 / 0 / 2500000 / 952384
      ch4: 119048 / 119048 / 0 / 0 / 2500000 / 952384
      LCLKOUT ones per sample slot: 27706 65535 27161 65535 27724 65535 26961 65535
  run: stopped, records 0 in 0 frames, events 26829, dropped 92084, FIFO max 16385
  faults: USB link was lost since the FPGA reset
  link stalls: the FPGA recorded 1 USB link stall since it was configured (a frame waited 0.5 s or more while the FT601 refused data). The last lasted 1.65e+04 s and never ended: it lasted until the USB link went down (cable unplugged) or the FPGA was reset; a DATA frame was waiting, none of it sent yet; during a run, 252 DATA frames into it; the PC sent data during it that the FPGA could not read. Longest wait for the FT601: 64.4 s
```

The `link stalls:` line is `tdcctl::describe_stalls()`
(`host/src/tdc_protocol.cpp:798`) applied to `StallRecord`
(`host/include/tdcctl/tdc_protocol.hpp:259`). Raw field values were not
printed. `tdcctl status --json` (keys `link_stalls`, `link_stall_last`,
`longest_txe_wait_s`) would give them, but the record shows the same
information.

## What the record says

| Item | Value | Meaning |
|---|---|---|
| count | 1 | one stall (TXE_N high >= 0.5 s with a frame to send) since the FPGA was configured |
| length | 1.65e4 s (~4.6 h) | 64-bit FT-cycle counter (15 ns); real |
| ended | no | lasted until the cable replug (fault: "USB link was lost since the FPGA reset") |
| frame type | DATA | not a RESPONSE |
| in burst | no | **not one word** of the frame was taken by the FT601 |
| run | yes, 252 DATA frames after START | stalled almost immediately after a run began (~1 MB at 4 KiB/frame) |
| RXF during | yes, not at detection | the PC wrote data (commands) during the stall; the FPGA did not read it |
| longest TXE wait | 64.4 s | **saturated**: 2^32 x 15 ns = 64.42 s; the 32-bit counter is pinned, not a measurement |

Run counters (that run): events 26829, dropped 92084, FIFO max 16385 (FIFO
filled while the frame could not leave).

Timing: if the replug was just before 09:50 MST, the stall began around
**05:15 MST 2026-12-10**.

## Other observations

- **The USB link is at 480 Mb/s (USB 2)**, not 5 Gb/s. It was also USB 2 in
  every session of the 2026-12-09 log (below). Earlier sessions (2026-10-22)
  ran at USB 3.
- The comparator state (ch1/ch2 0.4000 V, 2575 ohm) is **not** the app's
  saved values (ch1 0.4000 V, ch2 0.5000 V, 75 ohm, applied at every app
  measurement start). The app's event log has no entries on 2026-12-10. So
  the stalled run was probably started by something other than the app
  (a Python script or tdcctl); not yet confirmed with the user.
- GPX2 `PARITY pin 1 (readback parity 0, DIFFERS)`: noted, not investigated.

## Hypothesis (unverified)

A host started a run and then stopped reading the IN pipe without sending
STOP, for example a script that exited or crashed. The FT601's IN buffering
(the chip plus outstanding transfers) filled after ~252 frames, so TXE_N
stayed high. The FPGA does not service RX while a TX frame is pending, so
later commands from the PC filled the FT601's OUT direction ("the PC sent
data during it that the FPGA could not read").

On connect, `tdcctl::Session::sync()` (`host/src/tdc_session.cpp:268-273`)
**writes STOP before reading anything**. The write blocks on the full OUT
direction, the host never drains IN, and the deadlock persists until a USB
replug resets the FT601. This matches "accepted no command bytes for
3000 ms (1024 of 4096 written)". If this is right, this stall is a
host/firmware deadlock and not an FT601 fault.

Possible fixes (not implemented):
- Host: drain and discard IN data while sending the connect-time STOP.
- Firmware: accept commands, or at least STOP, while a TX frame is pending.

This does **not** obviously explain the 2026-12-08 and 2026-12-09 16:53
failures. There, the app was reading continuously and data stopped arriving
mid-run. Those may be a different cause: a genuine FT601/USB stall. Neither
was captured in a stall record: the 12-08 one predates release 4 on the
board, and the board was set up again after the 12-09 one.

## Relevant event log: `data/logs/dantagger-2026-12-09.log` (Dantagger-App, tail)

```
2026-12-09 16:29:26  INFO   ---- app started (pid 1253995; Dantagger-App 0.1.0, Dantagger library 0.1.0) ----
2026-12-09 16:29:26  OK     connected to FT601 000000000001 · USB 480 Mb/s, Release 4 (design 0x54440004); board not set up (configure and calibrate it)
2026-12-09 16:29:26  INFO   USB: 64 x 4 KiB in flight, 4096 x 4 KiB library queue
2026-12-09 16:29:27  OK     board set up: TDC-GPX2 configured (STOP pins F hits F, LVDS out on, ref index 24 bits, stop 18 bits, divisions 125000, DDR, test pattern off), LVDS calibrated (LCLKIN 250 MHz, bit phase 0, phase step 38, error-free window 786 ps of 2000 ps)
2026-12-09 16:29:30  OK     the board's comparator differed from the saved values; applied before the measurement: trigger 1 -0.1004 -> 0.4000 V, hysteresis 1 2575 -> 75 ohm, trigger 2 -0.1004 -> 0.5000 V, hysteresis 2 2575 -> 75 ohm, hysteresis 3 2575 -> 75 ohm, hysteresis 4 2575 -> 75 ohm
2026-12-09 16:42:35  ERROR  THE TDC DEVICE FAILED: streaming from the TDC board failed (after 286.5 s, 273747 DATA frames): read failed: FT_IO_ERROR. Then the STOP sent after the failure was answered. Every running measurement was stopped.
2026-12-09 16:43:04  OK     connected to FT601 000000000001 · USB 480 Mb/s, Release 4 (design 0x54440004); board not set up (configure and calibrate it)
2026-12-09 16:43:06  OK     board set up: ... (error-free window 821 ps of 2000 ps)
2026-12-09 16:43:40  INFO   ---- app closed ----
2026-12-09 16:44:02  INFO   ---- app started (pid 1258997) ----
2026-12-09 16:44:02  OK     connected to FT601 000000000001 · USB 480 Mb/s, Release 4 (design 0x54440004); board configured and calibrated
2026-12-09 16:51:25  INFO   ---- app closed ----
2026-12-09 16:52:23  INFO   ---- app started (pid 1261937) ----
2026-12-09 16:52:23  OK     connected to FT601 000000000001 · USB 480 Mb/s, Release 4 (design 0x54440004); board configured and calibrated
2026-12-09 16:53:05  ERROR  THE TDC DEVICE FAILED: streaming from the TDC board failed (after 33.1 s, 29953 DATA frames): no frames from the FPGA for 2000 ms during the run, 33.1 s after START: nothing at all arrived from the board: the USB link or the FT601 stopped passing data, or the FPGA stopped sending. Then the STOP sent after the failure got no answer within 5000 ms: nothing at all arrived from the board (the last bytes arrived 7.2 s ago). Then switching LCLKIN off failed: no response to STATUS from the FPGA within 3000 ms: nothing at all arrived from the board (the last bytes arrived 10.2 s ago). The FT601 (the board's USB chip) took the command, but nothing came back: the USB link or the FT601 is not passing data, or the FPGA is not running the TDC image. If it persists, unplug and replug the Ft+ USB cable (the FPGA's reset button does not reset the FT601). Every running measurement was stopped.
2026-12-09 16:53:13  INFO   ---- app closed ----
2026-12-09 16:53:14  INFO   ---- app started (pid 1262130) ----
2026-12-09 16:53:14  OK     connected to FT601 000000000001 · USB 480 Mb/s, Release 4 (design 0x54440004); board not set up (configure and calibrate it)
2026-12-09 16:53:16  OK     board set up: ... (error-free window 786 ps of 2000 ps)
2026-12-09 16:53:17  OK     the board's comparator differed from the saved values; applied before the measurement: trigger 1 -0.1004 -> 0.4000 V, ... trigger 2 -0.1004 -> 0.5000 V, hysteresis 1-4 -> 75 ohm
2026-12-09 17:04:31  INFO   ---- app closed ----
```

(Some repeated INFO/WARN lines and long set-up lines are shortened with `...`.
The full file is `data/logs/dantagger-2026-12-09.log`. There is no log for
2026-12-10.)

Notes on the log:
- 16:42:35: a different failure: `FT_IO_ERROR` on read after 286.5 s, and
  the board still answered STOP.
- 16:53:05: the run went silent 33 s in, and neither STOP nor STATUS was
  answered.
- After both, the reconnect found the board "not set up" with comparators
  at power-up defaults (-0.1004 V, 2575 ohm). That suggests the FPGA was
  reconfigured or power-cycled between sessions, which would have cleared
  any stall record from those events.
