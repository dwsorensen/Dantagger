# 2026-12-10/11: Release 5, RESET_USB recovers a stall (lab PC)

What ran: Release 5 (0x54440005, FT601 at 66.67 MHz). It reads commands
during a stall, a STOP in a stall ends the run, and RESET_USB pulses
FT_RESET_N.

- **12-10** was on the development PC: GPX2 bring-up. A seating fault was
  fixed. No stall.
- **12-11** was on the lab PC.

Result (12-11, lab PC, user):

- A stall recurred. STOP did not bring it back, because no response can go
  out while TXE_N is high.
- **Reset USB link (RESET_USB) recovered it.**
- Stall record (USB 2):
  - 2 stalls; the last lasted 13.9 s, 136 DATA frames into a run, a DATA
    frame waiting between frames;
  - longest earlier self-ending wait 0.544 ms.
- A second stall at USB 3, after a USB extender was removed, was not
  recorded: `FT_BUSY`, because the app still had the device open.

Files:

| File | What |
|---|---|
| `notes.md` | TDC_Firmware's notes (from `project_1/results/2026-12-10-release5-hw/`; the first half is the 12-10 GPX2 bring-up) |
| `tdcctl_status_2026-12-11_104710.txt` | Status after the RESET_USB recovery (stall record) |
| `tdcctl_status_2026-12-11_105408.txt` | The `FT_BUSY` attempt |
