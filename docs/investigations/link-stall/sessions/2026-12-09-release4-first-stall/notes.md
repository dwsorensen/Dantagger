# Release 4 on the board, 2026-12-09 (user)

Release 4 (`4_tdc`, 0x54440004) in flash, the Au powered by its own USB-C
cable. Streamed ~10 minutes, then the link froze.

Dantagger (`dantagger_error.png`): the run failed after 1013.9 s and 974 335
DATA frames: no frames for 2000 ms; the recovery STOP got no answer in
5000 ms (last bytes 7.2 s before); the LCLKIN-off STATUS got no answer in
3000 ms; "The FT601 took the command, but nothing came back".

LEDs while frozen (user): LED0 and LED7 blinking opposite each other (stall
display), LED1, 4, 5, 6 on, LED2 and 3 off. Per README_HW_TEST_R4.md:
- stall display active: a frame waited with TXE_N high for >= 0.5 s;
- LED1: FT link up (the FT601 still drives its 66.67 MHz clock);
- LED2 off: the stall began between frames (no burst under way; the previous
  frame had completed);
- LED3 off: the waiting frame was DATA, not a response;
- LED4/5: LCLKIN on, run active;
- LED6 on: the PC's commands sat in the FT601 unread (RXF_N low). Expected
  either way: after a STOP the engine reads no new command until the run's
  final response is sent, and a response cannot go out while TXE_N is high.

Reading: the FT601's FPGA-to-PC (IN) side stopped accepting data, at a frame
boundary, while its PC-to-FPGA side and its clock kept working and the PC
kept asking for data. The stall record (Ft+ replug only, then connect) has
not been read yet.

USB connection (user, 2026-12-09): the Ft+ is plugged directly into the back
of the lab PC, no hub ("It is off the hub, we're just plugged directly into
the back of the computer now"). The earlier 4-4.3 hub path (2026-10-21) no
longer applies.

## 2026-12-10: first stall record read off the board

From the lab PC agent (`2026-12-10-stall-record-lab-agent.md`, verbatim
`tdcctl status` after an Ft+-only replug): 1 stall since configuration;
DATA frame waiting between frames (0 words taken), 252 DATA frames into a
run, never ended (lasted ~1.65e4 s = 4.6 h, until the replug); RXF_N low
during it (the PC wrote commands the FPGA did not read). Longest TXE wait
64.4 s = the 32-bit counter saturated (2^32 x 15 ns), and it includes this
stall, so it says nothing about waits before it (a Release 4 design limit).
The run's comparator settings were not the app's; who started it is not
known. Link at **480 Mb/s (USB 2)** in every 2026-12-09/10 session (USB 3 in
October), although plugged directly into the PC.

Correction to the lab agent's hypothesis (checked in `tdc_engine.sv`): the
engine does read a command while a DATA frame waits between frames
(`rx_candidate` has priority in S_IDLE). But a STOP during a run is answered
only when the run ends, and once the run is draining (`final_wait`) or a
response is outstanding no further command is read; nothing can be sent
while TXE_N is high. So after the first command, later commands stay in the
FT601 (RXF_N low). `Session::sync()` (Dantagger) writes STOP before reading
anything; with the FT601's OUT side full the write blocks and IN is never
drained. Whether draining IN would end such a stall without a replug is
untested.

User, 2026-12-10: origin of the stalled run unknown; "definitely wedged -
nothing could connect to the board in that state"; board power cycled after
the 2026-12-09 failures. USB 3 cannot be made to work on the lab PC: USB 2
(480 Mb/s) is a supported operating condition, not a fault.
