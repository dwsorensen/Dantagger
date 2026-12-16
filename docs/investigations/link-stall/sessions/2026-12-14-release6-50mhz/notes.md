# Release 6 on the board: 2026-12-14

Board on **this machine** (not the lab PC), Ft+ at USB 3 (5000 Mb/s).

## 1. Image

The user flashed `6_tdc.bin` (BIN SHA-256 `43b64584…e630`).

## 2. Mismatched pair first (image 6, FT601 still at 66.67 MHz)

`tdcctl status` (Dantagger 0.3.0) before the FT601 change:
`tdcctl_status_before_ftcfg.txt`. As designed: nothing came back (STOP not
answered after 3 attempts), and the error named the pairing ("The FT601 is
configured for a 66.67 MHz FIFO clock: TDC firmware releases 1 to 5 work
with it. If the FPGA holds release 6, set the FT601's FIFO clock to
50 MHz ..."). The FPGA kept the bus released (safe, silent).

## 3. FT601 FIFO clock 66.67 -> 50 MHz (Claude, at the user's request)

Tool: `ftcfg` (Dantagger `build/ftcfg`, copied from Test_project's
`ftcfg_main.cpp` the same day, `--fifo-clock 50` added). Evidence under
`ftcfg/`:

- `preview` (read-only): current image SHA-256
  `e1021e5d30bcdca4b9cd33d86bc79d6d6f0c0f71005afe465324d0baf5786ebb`,
  FIFOClock 66.67 MHz, 245 mode, 1 bidirectional channel, FTDI identity;
  proposed change exactly one byte, FIFOClock @137 `01 -> 02`
  (66.67 -> 50 MHz).
- `apply --expect-current-sha256 e1021e5d… --confirm-write`: written once,
  re-enumerated within 1.6 s, full 152-byte readback = intended image
  (SHA-256 `af09c50028c3a5a632bf93476741725f40949b12305ee95861ed7568a78d0587`):
  **PASS**.
- `verify` (read-only, separate run) against `apply/apply-expected.bin`: all
  152 bytes identical.

Back to 66.67 MHz (for releases 1-5): `ftcfg preview --serial 000000000001
--fifo-clock 66 ...` then the printed `apply`, or `ftcfg restore` with
`ftcfg/apply/apply-before.bin` (SHA-256 `e1021e5d…6ebb`, the exact
pre-change image).

## 4. Release 6 talking

`tdcctl status` after the change (`tdcctl_status_after_ftcfg.txt`):
`Connected to FT601 000000000001 (USB 5000 Mb/s, FT601 FIFO clock 50 MHz);
TDC firmware 0x54440006 (release 6 ...)`, STATUS OK, every comparator device
and the TMP117 (30.2 °C) present, MMCM locked, IDELAYCTRL ready, LCLKIN
high-Z, GPX2 not yet configured, `link stalls: none since the FPGA was
configured`.

Not yet run: GPX2 configure / calibrate, streaming, the stall experiment
(`README_HW_TEST_R6.md` steps 2-5).

## 5. Result (user, later 2026-12-14)

"that release is working just fine in all ways the last ones did. BUT IT
DOES NOT STOP THE FREEZING." The link stall recurs at 50 MHz, so the
FPGA-to-FT601 output timing (+0.029 ns at 66.67 MHz, +2.96 ns here) is not
its cause. Details of the freeze (machine, USB speed, time to stall, the
stall record) not yet recorded.

## 6. Where it froze; diagnosis tools (2026-12-14)

The user reported that the freeze was on the **lab PC, about 5 minutes into
streaming**. It did not happen on this machine. The stall record of that
freeze has not been read.

For the next freeze, `../Dantagger` 0.3.1 (`5021e51`) provides:

- `tdcctl stall-probe`, run while the board is frozen. It tries a recovery
  ladder and stops at the first step after which data flows:
  1. reopen and listen;
  2. `FT_AbortPipe`;
  3. `FT_FlushPipe`;
  4. USB port reset;
  5. RESET_USB.
- `tools/usb_capture.py`, a usbmon capture of the FT601's USB transfers.
- `DANTAGGER_USB_TRACE`, a trace of the library's FTDI calls.
- `tools/usb_capture_summary.py`, which reports whether the PC kept asking
  for data, which commands were accepted, any USB errors, and device-number
  changes.

The runbook for the lab PC's agent is `docs/STALL_DIAGNOSIS.md`. Here is
what each recovery step points at:

| Step that recovers | Layer pointed at |
|---|---|
| 1 | host software |
| 2 | D3XX / USB stack |
| 3 | the FT601's IN pipe |
| 4 | the FT601's USB side |
| 5 | the FT601's FIFO side (this one leads to a firmware bus recorder) |

