# Release 6 link stall, diagnosed on the lab PC (2026-12-15)

Source: the lab PC agent's run of `../Dantagger` `docs/STALL_DIAGNOSIS.md`
(Dantagger 0.3.1). The original zip is `stall-20261215-1233.zip`; it holds
everything, including the raw usbmon capture `usbmon.pcap00` (27 MB). The
extracted copy `stall-20261215-1233/` has no pcap. The agent's report is
`stall-20261215-1233/REPORT.md`. This file is Claude's re-analysis of the
same data (2026-12-15, on this machine), with the capture decoded by
`../Dantagger/tools/usb_capture_summary.py`'s pcap reader.

## Setup

| Item | Value |
|---|---|
| Machine | Lab PC (bellamd2) |
| Firmware | Release 6 (0x54440006) |
| FT601 FIFO clock | 50 MHz |
| USB | **5000 Mb/s (USB 3)**, bus 2, device 18 |
| Software | Dantagger-App 0.3.0 on library 0.3.1 |
| Rate | ~3.9 MB/s |

The run started at ~12:35:12. The last data arrived at **12:51:59.593**,
after 1009.5 s and 960 983 DATA frames. Before the run the FPGA's record
already held 6 earlier stalls.

## Correction: the stall ended at probe step 2 (FT_AbortPipe), not step 5

The probe reported "recovered at step 5 (RESET_USB)". The evidence says the
FT601 started taking data again at **step 2**.

1. The FPGA's stall record counts from when a frame starts waiting until
   TXE_N goes low again (`tdc_engine.sv`: `rec_cycles` = `wait_cycles` + 1
   while `tx_blocked`; `rec_ended` is set when `tx_blocked` falls). It says
   **228 s**, which puts the end between 12:55:47.1 and 12:55:48.1. Each
   probe step lands at a different point on that clock:

   | Probe step | Time | Seconds after the last data |
   |---|---|---|
   | 2: FT_AbortPipe | 12:55:47.622 | 228.0 |
   | 4: USB port reset | 12:55:53.8 | 234 |
   | 5: RESET_USB | 12:55:58.1 | 238.5 |

   Only step 2 falls in the window.
2. On the wire, FT_AbortPipe sent the FT601 its session command 0 on
   endpoint 0x01 (`10000000 82 00 ...`) at 12:55:47.622344. At 12:55:47.822758
   a 0x82 read ended, cancelled, **with 4096 bytes**. That is one frame:
   the FT601 sent data again. Nothing else came before RESET_USB.
3. Why steps 2-4 then "heard nothing": the app had sent STOP during the stall
   (12:52:01.73). Under Release 5/6, a STOP pending in a stall discards the
   run's waiting data (`run_abort`), so the STOP response is the only frame
   left to send. That one frame is most likely the 4096 bytes. Their
   contents were not captured, so this is not proven. D3XX did not hand
   them to the probe, because the read was being cancelled: the "4 KiB the
   probe did not count" in REPORT.md item 2. After that the FPGA had nothing
   to send, so listening heard nothing, although the link was working.
   **Probe design flaw (Claude's):** it judged recovery by listening only.
   In stall mode it should send STATUS after each step. Release 5/6 read and
   drop commands during a stall, so this is harmless. Recovery should be
   judged by the answer.
4. Session command 3 (D3XX sends it at every open, and FT_FlushPipe sends
   it too) did **not** clear the stall. It was sent at the probe's open,
   12:55:44.114, inside the stall. Command 0 (abort) did clear it.

So the FT601's stuck state is its **IN read-session state**, which the host
sets with session commands on endpoint 0x01. A host-side abort command
clears it. No chip reset is needed, and neither the FPGA side nor a USB
port reset is involved.

## The likely trigger: D3XX cancels a part-filled read about 80 times a second

How data was read in this run (D3XX 1.1.8 on Linux, Dantagger's pipelined
reads):

- Every FT_ReadPipeAsync is one 256 KiB URB on 0x82, plus a session
  command 1 on 0x01 ("send 256 KiB"). 8 were in flight. The app's log line
  "64 x 4 KiB in flight" does not describe what ran.
- The FPGA sends 4096-byte frames, a multiple of the 1024-byte USB 3 packet,
  so the FT601 never ends a transfer with a short packet. A read ends only
  when it holds a full 256 KiB (1614 reads) or when D3XX's timeout of about
  100 ms cancels it (**78 795 reads**, 78 per second).
- **3.51 GB of the 3.94 GB arrived in reads that ended cancelled with bytes
  in them** (33 641 such reads; 432 of them not a multiple of 4096 bytes,
  all multiples of 1024).
- Every cancelled read is followed by a new session command 1. Over the run
  21.1 GB were requested against 3.9 GB delivered. (A counter-overflow idea
  was checked and ruled out: requested minus delivered passed 1, 2 and 3 x
  2^32 at 12:39, 12:43 and 12:47 without a stall, and was 35 MB short of
  2^34 at the stall.)

FTDI's D3XX README (`../Dantagger/third_party/ftd3xx/1.1.8/README.pdf`,
"Data loss" row) documents this class of failure:

> Host will hang when FT_ReadPipe read 8K but FIFO master only returns 1K
> and no more data's coming, abort procedure is required to recovery from
> hang but 1K data will be lost.

The Linux workaround it gives is `dwURBBufferSize` 1024 in
FT_SetTransferParams.

Working hypothesis: one of the ~80 000 cancellations of a part-filled read
per run races with the FT601's read session and leaves it believing no
read is open. The FT601 then sends nothing, its buffers fill, and TXE_N
stays high: the FPGA's "stall". This fits everything seen so far:

- the onset is sudden, with no slowdown before it and an FPGA wait of at
  most 2.36 us before;
- the time to a stall is random, minutes to ~17 min;
- it happens at USB 2 and USB 3, at FT clocks of 66.67 and 50 MHz, and
  with any FPGA output margin;
- OUT keeps working;
- STOP does not help;
- the abort command clears it, as does a chip reset.

**Not proven.** The abort command would also clear an FT601 fault with
some other trigger. The test that decides it is listed under "Next" below.

## Tool and runbook problems found (to fix in Dantagger)

1. `usb_capture_summary.py` counts only 0x82 completions with status 0 as
   data. Most data arrives in cancelled reads, so it misdates the stall and
   invents gaps. Count every completion with bytes (REPORT.md item 1).
2. `tdcctl stall-probe`: send STATUS after each step in stall mode; report
   bytes D3XX received but dropped (item 3 above; REPORT.md item 2).
3. `usb_capture.py` creates the output folder as root, so the app could not
   write `trace/` inside it and the automatic no-data dump was lost. Hand
   the folder to `SUDO_UID` at the start (REPORT.md item 3).
4. Runbook:
   - sudo needs a password on the lab PC;
   - the repositories there are at `~/git/Dantagger` and
     `~/git/Dantagger_App`;
   - the link was USB 3 (5000 Mb/s) this time, not USB 2.
5. The app's "USB: 64 x 4 KiB in flight" line does not match the 8 x 256 KiB
   reads on the wire.

## Other observations

- GPX2 "PARITY pin 1 (readback parity 0, DIFFERS)": the same inverted
  PARITY pin known since 2026-10-20. The configuration read back correctly.
- LCLKIN was left at 250 MHz after the run, because the app's teardown
  could not switch it off during the stall. This is in spec; the next
  connect or measurement takes control of it again.
- The 30 EPIPE on control endpoint 0 come in bursts of 6 at every open,
  including in the healthy rehearsal. They are D3XX's probing at open and
  unrelated to the stall.

## Next

1. **Decisive test (host only, no firmware, no flashing).** Remove the
   part-filled-read cancellations and stream for several times the usual
   time to a stall (≥ 1 h), using one of these:
   - FT_SetPipeTimeout(0x82, 0) with reads of one frame (4096 B);
   - FTDI's `dwURBBufferSize` workaround.

   If it never stalls, that confirms the trigger. The converse test makes
   it worse on purpose: a 10 ms pipe timeout should bring the stall about
   10x sooner if cancellations cause it.
2. Recovery without RESET_USB: on "no data for N ms while reads are
   waiting", Dantagger sends FT_AbortPipe(0x82), re-arms the reads, and
   counts the lost frame.
3. Fix the tool problems above.
