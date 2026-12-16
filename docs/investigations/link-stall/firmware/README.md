# Firmware reference (copied from TDC_Firmware)

The FPGA firmware lives in `../FPGA/TDC_Firmware`. That repository has no
git remote and is not on the lab PC, so the files an agent needs for the
link stall are copied here. These are **read-only copies**:

- change the firmware in TDC_Firmware, on the development PC;
- re-copy these files after a new release.

Copied 2026-12-16 from TDC_Firmware commit `be41b80` (working tree clean).
The RTL and constraints are as built for Release 6 (`31d372e`, BIN SHA-256
`43b64584…e630`).

| File here | Source | What to read it for |
|---|---|---|
| `PROTOCOL-release6.md` | `PROTOCOL.md` | Envelope, commands, STOP in a stall (§3.5), RESET_USB (§2.4), **response fields 113-124 = the stall record** (§4), LEDs and the stall display (§5) |
| `tdc_engine.sv` | `project_1/rtl/tdc_engine.sv` | The FT601 bus engine: command receive, DATA bursts, TXE gate, `tx_blocked` / `stall_now`, the stall record `rec_*`, commands during a stall |
| `top_tdc.sv` | `project_1/rtl/top_tdc.sv` | FT601 clocking (MMCM, launch edge), the bus supervisor, the FT clock identifier, FT_RESET_N sequencer, LEDs |
| `ft601_50mhz.xdc` | `project_1/constraints/ft601_50mhz.xdc` | FT601 I/O timing at 50 MHz (input delay 3.0 / 17.5 ns, output +2.0 / -4.8 ns) |
| `README_HW_TEST_R6.md` | `project_1/README_HW_TEST_R6.md` | How Release 6 is loaded and paired with the FT601's 50 MHz clock |
| `FT600-FT601-datasheet-v1.05.pdf` / `.txt` | `../FPGA/Test_project/docs/FT600-FT601-current.*` | FTDI's datasheet, v1.05: 245 FIFO bus timing (TXE_N, WR_N, BE), the IN/OUT buffers |

Build results for Release 6 (TDC_Firmware `project_1/build/artifacts/6_tdc.build_info.txt`):

- FT601 output paths: setup +2.962 / hold +3.015 ns;
- **input paths: setup +0.514 / hold +0.051 ns** (unchanged from Release 5);
- WNS +0.463 ns.

The simulation benches use a behavioural FT601 model, not the real chip.
