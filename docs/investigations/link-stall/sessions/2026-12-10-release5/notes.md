# Release 5 on the board, 2026-12-10 (this machine, USB 2)

Board on this machine (not the lab PC), FT601 at 480 Mb/s. Release 5
(0x54440005) loaded by the user. Commands run by Claude at the user's
request ("feel free to poke at the board"); Dantagger 0.2.0 `tdcctl`.

1. App reported a failing GPX2 configuration readback. `tdcctl status`:
   comparator devices, TMP117 (26.7 C), MMCM, IDELAYCTRL all OK; GPX2
   readback 17 x `FF` (mismatch 0x1FFFF), also after `gpx-reset` (a
   responding chip reads back its reset values). The FPGA pulls MISO up
   (`tdc_pins.xdc`), so all ones = the GPX2 never drove MISO. Release 5
   changes nothing on the GPX2 path (diff release-4-source..release-5-source:
   only the FT601 reset sequencer and `safe_request_q`). LCLKIN not enabled
   while the chip was not answering.
2. User reseated the TDC PCB. `tdcctl gpx-config` (6 + 18 bits DDR):
   readback = written byte for byte, measuring.
3. `tdcctl calibrate` (250 MHz DDR, test pattern): phase step 34 (607 ps);
   link test 1 250 000 cycles: 208 333 frames per channel, all good, 0 bad,
   0 structure errors; LCLKOUT present. LCLKIN off afterwards.

Conclusion: the all-`FF` readback was a seating fault of the TDC
daughterboard (SPI header contacts), not the firmware. The status still
shows "last GPX2 error: readback differs ..." from step 1 (sticky field).

## Lab PC, 2026-12-11 (user report)

Release 5 on the lab PC. A stall recurred. STOP did not bring the run back
(no STOP response reached the host); **Reset USB link recovered the board
successfully** (RESET_USB read by the FPGA during the stall, FT601 reset,
host reconnected). Since RESET_USB travels on the same PC -> FPGA path as
STOP, the FPGA reads commands during the stall; what stays blocked is the
FPGA -> PC direction (TXE_N high). The stall record of this event (fields
118-124: aborted run, discarded frames/records, dropped commands, longest
wait before the stall) not yet read.

## Status files from the lab PC, 2026-12-11 (copied here)

`tdcctl_status_2026-12-11_104710.txt` (USB 2, after recovery): 2 stalls
since configuration; the last lasted 13.9 s and never ended (until a
RESET_USB); a DATA frame waiting between frames, none of it sent; 136 DATA
frames into a run; nothing pending from the PC when it was detected (data
from the PC came later: the user's STOP / reset); longest earlier wait that
ended by itself 0.544 ms (= the whole session's maximum): no slowdown
before the stall. RESET_USB requested 8 times. The STOP-abort and
dropped-command fields are cleared when the link resets, so whether the
STOP reached the FPGA cannot be read after RESET_USB (design gap).
Dantagger's text "data the FPGA could not read" is release-4 wording;
in release 5 the FPGA reads commands during a stall.

`tdcctl_status_2026-12-11_105408.txt` (USB 3 after removing a USB
extender, stall again): `FT_BUSY`, another program had the device open; no
record. The FPGA was not reconfigured, so a later `tdcctl status` (app
closed) should show that stall as the last one.
