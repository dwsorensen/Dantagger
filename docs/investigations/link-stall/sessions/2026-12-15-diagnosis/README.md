# 2026-12-15: the first diagnosis run (lab PC, USB 3, usbmon capture)

What ran:

- Runbook `../../runbooks/STALL_DIAGNOSIS.md`, run by the lab PC's agent.
- Dantagger 0.3.1 and app 0.3.0, Release 6 at 50 MHz, USB 3, default reads
  (8 x 256 KiB).
- A usbmon capture, `DANTAGGER_USB_TRACE`, and `tdcctl stall-probe` at the
  freeze.

Result:

- Froze at 12:51:59.593, after 1009.5 s (960 983 DATA frames, ~3.9 MB/s).
- The PC kept reads waiting; OUT kept working; no bulk USB errors.
- **The probe said "recovered at step 5" (RESET_USB), but the data came
  back at step 2 (FT_AbortPipe).** Three things show it:
  - the FPGA's 228 s stall length ends at that moment;
  - the capture shows a 4096-byte frame 0.2 s after the abort;
  - the probe only listened, and the run's STOP had already discarded
    everything else.
- So the stuck state is the FT601's IN read session.
- Hypothesis then: D3XX's cancellation of part-filled reads (~33/s) causes
  it. **Refuted on 12-16** (`../2026-12-16-readmode/`).

Files:

| File | What |
|---|---|
| `REPORT.md` | The lab agent's report |
| `ANALYSIS.md` | Claude's re-analysis (written in TDC_Firmware as `project_1/results/2026-12-15-release6-stall/notes.md`; paths in it are relative to that place) |
| `probe.txt`, `app.txt`, `status-before.txt` | Probe output, app log, status before the run |
| `capture/stall-20261215-1233.zip` | The lab agent's complete zip, including the raw usbmon capture `usbmon.pcap00` |
| `capture/summary-0.3.1.txt` | The capture summary as the lab PC made it. **Wrong**: 0.3.1 counted only status-0 reads as data, so it misdates the stall and invents gaps |
| `capture/summary-0.3.2.txt` | The same capture summarised by 0.3.2's fixed tool: stall dated correctly, read endings counted |
| `capture/Trace/` | The app's USB trace at close |
| `capture/rehearsal/` | The healthy-link rehearsal (probe and a short capture) |
| `capture/capture.log`, `devices.log`, `meta.json` | The capture script's log and the FT601's USB state over time |
