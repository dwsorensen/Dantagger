# 2026-12-09/10: Release 4, the first stall record (lab PC, USB 2)

What ran: Release 4 (0x54440004, FT601 at 66.67 MHz), the app streaming
real signals; the link at 480 Mb/s.

Result:

- **12-09:** froze after 1013.9 s (974 335 DATA frames).
  - The stall display came on.
  - LED2 off: the stall began between frames. LED3 off: a DATA frame was
    waiting, not a response.
  - LED6 on: the PC's commands sat unread in the FT601.
  - Only an Ft+ replug cleared it.
- **12-10:** the lab PC agent read the first stall record after a replug.
  The board had been power cycled after 12-09, so this was a new stall:
  - DATA frame waiting between frames, 252 frames into a run of unknown
    origin;
  - lasted 4.6 h, until the replug;
  - the longest-wait field saturated (a Release 4 limit, fixed in Release 5).

Files:

| File | What |
|---|---|
| `notes.md` | TDC_Firmware's session notes (copied from `project_1/results/2026-12-09-release4-hw/`), including the reading of the LEDs and a correction to the lab agent's deadlock idea |
| `2026-12-10-stall-record-lab-agent.md` | The lab agent's message with the verbatim `tdcctl status` |
| `dantagger_error.png` | The app's error at the 12-09 freeze |
