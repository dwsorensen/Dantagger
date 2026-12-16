# 2026-12-14: Release 6, FT601 bus at 50 MHz, still freezes

What ran:

- Release 6 (0x54440006) is Release 5 with the FT601 bus at 50 MHz, a
  timing experiment: output margins rise from +0.03 ns to +3 ns.
- It was flashed and the FT601 set to 50 MHz with `ftcfg` on the
  development PC; `status` was OK.
- The board then went to the lab PC.

Result (user): "working just fine in all ways the last ones did. BUT IT DOES
NOT STOP THE FREEZING". It froze on the lab PC about 5 minutes into
streaming. No stall record or probe was taken for this freeze.

**FPGA→FT601 output timing is ruled out.**

Files:

| File | What |
|---|---|
| `notes.md` | TDC_Firmware's notes (from `project_1/results/2026-12-14-release6-hw/`): the FT601 clock change, the result, the plan for the diagnosis tools |
| `tdcctl_status_before_ftcfg.txt`, `tdcctl_status_after_ftcfg.txt` | Status with the mismatched clock (silent, as designed) and after the change |

The `ftcfg` evidence (the FT601's configuration images) stays in
TDC_Firmware.
