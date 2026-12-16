# Astra report on the TDC link freezes

16 December 2026 · Dantagger `5f270bd` · TDC_Firmware `be41b80` · offline review

**Run the next experiment on Release 6.** Keep the FPGA, FT601 configuration, input rate and PC fixed. Compare one-frame reads with and without D3XX stream mode, after reproducing the default failure. The most useful distinction is whether the host has to send a new FT601 session command for every read. Neither December experiment removed those commands.

I found a reproducible D3XX configuration problem that explains why the intended control never ran. **The bundled Linux library takes the IN slot limit from the entry its header calls OUT.** With Dantagger's settings the read limit is eight. The stress test put 64 operations in the application's rotation. It did not establish 64 simultaneous USB reads. The supposed 81 ms driver timeout also has a simpler explanation. Eight groups of eight reads, expiring about every 10 ms, take about 81 ms to rotate.

The slot reversal explains why the zero-timeout test hung. **It does not establish the cause of the freeze.** My leading hypothesis is a rare failure of IN session handling as the PC repeatedly replaces unfinished reads while the FPGA supplies whole 4 KiB buffers at roughly 1 ms intervals. A competing explanation is a bridge or bus fault at the buffer handoff itself. The two can now be tested separately.

## Where the data stopped

I re-read the [December 15 usbmon archive](sessions/2026-12-15-diagnosis/capture/stall-20261215-1233.zip), including bytes on cancelled completions, and compared the two host logs with the FPGA's independent count in field 117.

| Observation | December 15 default | December 16 stress 2 |
|---|---:|---:|
| DATA frames parsed by host | 960,983 | 1,032,686 |
| DATA frames counted sent by FPGA at stall | 960,983 | 1,032,686 |
| Difference | **0** | **0** |
| Last nonempty read seen by app | 253,952 B (62 frames) | 12,288 B (3 frames) |
| First known recovery | abort, inferred from capture and 228 s record | abort, verified by STATUS and 929 s record |

Sources are the [default log](sessions/2026-12-15-diagnosis/app.txt), [default probe](sessions/2026-12-15-diagnosis/probe.txt), [stress log](sessions/2026-12-16-readmode/stress-2-app.txt) and [stress probe](sessions/2026-12-16-readmode/stress-2-probe.txt).

This is stronger than seeing a frame waiting. In [tdc_engine.sv](firmware/tdc_engine.sv#L1442), `sent_frames` increments at `S_TX_DONE` after 1,024 accepted words. In [tdc_session.cpp](../../../host/src/tdc_session.cpp#L562), the host checks run, sequence and prior record count before incrementing `result.frames`. The two counters agree all the way to the stop. On December 15 the kernel also returned **3,936,190,464 bytes = (960,983 + 1) × 4096**, exactly the DATA plus the START response.

If a reader simply stopped draining an otherwise writable bridge, one might expect the FPGA to finish another buffer or two that never reached the parser. Neither run has even one such full frame outstanding. That weakens the simple “the PC stopped, then the FIFO filled” model. Look for **permission to start the next write disappearing after a successful transfer**. The counts cannot tell whether the bridge withheld permission immediately, lost it during the idle gap, or buffered data internally before the last host completion.

### What the capture actually times

On bus 2, device 18, from the first 262,144-byte IN submission through the last nonempty IN completion:

- 80,416 IN submissions and 80,416 matching-count bulk session starts on endpoint `0x01`. All 20-byte session-start payloads specify `0x82`, command 1, length 262,144. No intervening session abort. Only one FPGA command submission on `0x02` (START), no endpoint-zero control traffic.
- 80,409 IN completions, including 78,795 with status −2. The last was at **12:51:59.593268**. Seven URBs were left pending. Another IN submission followed 180 µs later. In the next two seconds the host submitted 160 more IN reads and 160 session starts, with zero IN bytes returned. In the last two seconds before the stop, the pending count after each IN event ranged from **six to eight**.
- The start command went out at **12:35:12.128355**, about **1,007.465 s** before the last nonempty completion. The 1,009.5 s in the app is measured at the watchdog, including about two seconds of silence. The same distinction applies to the stress app's 1,065.3 s. The final cancellation timestamp measures when accumulated bytes were returned. It cannot locate the last USB packet or TXE transition to the microsecond. [Linux usbmon documentation](https://docs.kernel.org/usb/usbmon.html) describes the host-controller boundary.
- Command 0 at 12:55:47.622345 was followed by a 4,096-byte cancelled completion at 12:55:47.822759. Its contents are unknown. The [earlier reanalysis](sessions/2026-12-15-diagnosis/ANALYSIS.md) is persuasive on step 2. Step 4 then offers no clean test of a port reset against a still-frozen bridge.

The **place where recovery works** and the **event that causes the failure** are different questions. A fresh process and new reads failed on December 16. Abort affects both host transfers and the bridge. It can remove the consequences of a host, controller, bridge or FPGA fault. The [probe's step 2 verdict](../../../host/src/stall_probe.cpp#L30) overstates what it knows. Report the first returning bytes, first matching STATUS and FPGA record separately. Even `FT_OK` alone is weak evidence, given the [Linux SDK history](../../../third_party/ftd3xx/1.1.8/README.pdf) for 1.1.5.

## Why the test of the PC stalled

### The slot limit is reversed in the bundled binary

[The header](../../../third_party/ftd3xx/1.1.8/ftd3xx.h#L533) numbers IN as 0 and OUT as 1. [D3xxTransport](../../../host/src/d3xx_transport.cpp#L99) zeroes the configuration, sets the IN count to 64 for stress and nocancel, leaves OUT at default, then verifies the IN configuration through `FT_GetTransferParams`. That call copies the configuration table. It never inspects a live pipe's `TransferLimit`.

I used the shipped x86-64 library's debug types and ran its pipe initialization on a synthetic single-FIFO structure with device flushing disabled. No device was enumerated or opened. These are **measured offline** values.

| Header IN / OUT requested | GetTransferParams IN / OUT | ReadPipeInfo limit 0x82 | WritePipeInfo limit 0x02 |
|---|---|---:|---:|
| 64 / default | 64 / 8 | **8** | 64 |
| 13 / 5 | 13 / 5 | **5** | 13 |
| 5 / 13 | 5 / 13 | **13** | 5 |

In this binary `ft600_create` passes the configuration to `create_pipe`. At 0x1046b–0x10494 the latter selects the entry by endpoint bit 7, so 0x82 selects index 1. At 0x104ca–0x104e8 it loads that entry's count into the limit. `get_pipe_info` maps 0x82 to ReadPipeInfo. `acquire_pipe_slot` waits when the token count reaches that limit. See the reproduction below. Verify the loaded lab library's hash before extrapolating to another build.

**This predicts the nocancel hang.** [plan_reads](../../../host/src/read_mode.cpp#L32) requests 64. [begin_pipelined_reads](../../../host/src/d3xx_transport.cpp#L304) queues them before [START](../../../host/src/tdc_session.cpp#L423). On an idle device with expiry disabled, the ninth submission should block before START can produce the first response. The [backtrace](sessions/2026-12-16-readmode/gdb-nocancel.txt) ends in exactly this wait. It does not independently give the slot number. Polling later cannot rescue a thread stuck submitting.

### A second check using the lab trace

In the [20,000-event stress trace](sessions/2026-12-16-readmode/stress-2-trace-at-stall.txt.gz), `C` is when the application **reaps** a result, `S` is recorded **after** the next submission returns. I measured adjacent timestamps in file order.

| Statistic | Result |
|---|---:|
| Median S to next C | 1 µs |
| Same-slot C → S intervals longer than 5 ms | 1,226 of 9,999 |
| Median of those long intervals | 8.466 ms |
| Successive long intervals spaced exactly eight resubmissions apart | 1,222 of 1,225 |
| Median S[i+8] − S[i] | 10.153 ms |
| Median S[i+64] − S[i] | 81.475 ms |

The reader spends most of its waiting time **submitting**, then reaps already completed operations almost instantly. The initial 1,562 µs stagger only applies at startup. The 785 empty completions after the last data in this dump cover about **one second**, up to the automatic dump. They do not cover the full two-second watchdog.

[ReadStats](../../../host/src/d3xx_transport.cpp#L385) measures from before submission to reap. That includes slot wait and time sitting completed. The measured 785 completions/s × 10.15 ms ≈ 8 slots. The [read-test verdict](../../../host/src/tdcctl_main.cpp#L695) that 10 ms was ignored is unsupported. `FT_SetPipeTimeout` writes `ReadPipeTimeOut` at 0xe7f1 and `FT_ReadPipeAsync` passes it to libusb at 0xbe98–0xbed3. A nonzero synchronous `FT_ReadPipeEx` also writes that field at 0xb702, so the preceding [100 ms command read](../../../host/include/tdcctl/tdc_session.hpp#L41) can explain default expiry. Confirm with a short usbmon sample.

Stress really did increase the number of partial and empty endings. It weakens a fixed independent risk per ending. It does **not** test genuinely deep reads, zero cancellations, or absence of per-read session starts. The two stress runs include one clean user stop and one failure. Neither justifies excluding timing-dependent host triggers.

## Firmware findings that change the ranking

I compared the live TDC_Firmware tree with Release 6 (`31d372e`, no changes in `project_1/{rtl,sim,constraints}`) and checked the routed Vivado reports. Paths in this section are relative to `~/dws/FPGA/TDC_Firmware/project_1/` unless linked.

**The 51 ps number is for a different signal.** These are the first (worst listed) paths for the indicated source in `build/tdc_r{4,5,6}/reports/input_{hold,setup}_paths.rpt`, in ns. The reports cover up to 100 paths.

| Release | Worst input hold, all on ft_be[1] | Worst listed ft_txe hold | ft_txe → txe_q hold | Worst listed ft_txe setup |
|---|---:|---:|---:|---:|
| 4 | +0.060 | +0.770 | +1.241 | +0.427 |
| 5 | +0.052 | +0.510 | +0.561 | +0.519 |
| 6 | +0.051 | +0.499 | +1.143 | +0.514 |

Release 6's tight hold path ends at `be_in_q_reg[1]`, **an input for commands**. During DATA transmission the FPGA drives BE = 1111. The worst TXE hold path ends at `tx_count_reg[1]`, the worst setup at `abort_frames_reg[31]`. The [constraints](firmware/ft601_50mhz.xdc) assume a provisional board delay envelope. This is meaningful evidence against the specific 51 ps TXE story, with no guarantee about ringing, power integrity or actual pin skew.

**Two uses of TXE matter.** [The engine](firmware/tdc_engine.sv#L473) uses registered `txe_q` to grant a burst. Setup then proceeds to WR asserted without a second grant check. During a burst the live pin qualifies each accepted word. If TXE goes high the engine holds WR active and waits, advancing only on acceptance. A stale grant that got stuck there should leave a **mid-burst** record, potentially with word count zero. The observed between-frame records point instead to the idle gate or something that happened on the preceding transfer. A simple final-word miscount would also have to explain the intact host frames.

**The bank boundary is built into the test.** In single-channel 245 mode the [datasheet](firmware/FT600-FT601-datasheet-v1.05.txt#L504) describes two 4 KiB buffers per direction. One 4 KiB frame fills one bank if aligned. At 50 MHz its 1,024 words take 20.48 µs without waits. At ~970 frames/s only ~2% of time is spent writing. [The 1 ms flush timer](firmware/tdc_engine.sv#L905) explains why modest event rates still produce about 4 MB/s. The 16/128-cycle minimum gaps are 0.32/2.56 µs, usually dwarfed by this idle interval. A refusal at a boundary is natural for a banked FIFO. It gives little evidence that the FPGA violated timing on the last word.

**There is no pre-trigger history.** [The record](firmware/tdc_engine.sv#L1568) snapshots state when the blocked count hits 25 million cycles. The counter only starts with work pending. TXE could already have been high for most of a millisecond. Field 118 is a maximum since configuration, field 119 its value at detection. The 8.03 ms event occurred sometime between the previous observation and detection. It could be a response wait. It is not dated to the last few frames. The sticky clock-loss flag was already set at connect. [The supervisor](firmware/top_tdc.sv#L248) would release the bus on loss of qualification. Continued counting and command handling argue against a persistent stopped clock.

The simulation in `sim/ft601_fast_model.sv` takes TXE stalls from the bench, appends accepted writes to an unbounded queue and has no USB session state. Its successful stall tests validate the FPGA reaction to imposed backpressure. They cannot discover a device that stops granting writes due to a session transition.

## Ranked explanations

1. **An IN session transition fails while the PC is renewing incomplete reads.** Both app traces show the same configuration SHA-256 as `results/2026-12-14-release6-hw/ftcfg/verify/verify-readback.txt`. Flags `0x03c2` disable cancel-on-underrun and FIFO-width underrun detection on IN channels ([header](../../../third_party/ftd3xx/1.1.8/ftd3xx.h#L412)). Whole-frame pauses are multiples of both 512 and 1,024 bytes. [FTDI AN_412 §3.1.3](https://ftdichip.com/wp-content/uploads/2020/08/AN_412_FT600_FT601-USB-Bridge-chips-Integration.pdf#page=7) describes keeping a session open across such pauses. A host URB cancellation and a bridge session abort have different effects. The capture shows repeated starts without explicit aborts while delivering only a fraction of requested bytes. We do not know whether the bridge replaces, queues or coalesces those requests. Do not interpret their sum as a device counter. A race could depend on the relative timing of a bank switch, USB service and new command. **Key falsifier** — same stall with verified fixed stream mode, no repeated starts and no prior cancellations in the run.
2. **The bridge fails to rearm a bank, possibly depending on host-controller timing or link power state.** The count agreement, working OUT, persistent IN silence across reopen and response to abort fit this too. USB 2 and USB 3 share much of this path. Seeing both fail weakens a speed-specific theory. The development PC lacks comparable exposure. A controlled controller swap is more informative than changing speed again. If failures follow one Ft+ across controllers and a second matched Ft+ works, prioritize the bridge or its local electrical environment.
3. **A real FPGA/FT601 boundary error.** A glitch on WR, BE or TXE, or a disagreement among raw TXE consumers could leave the two sides in different states. The routing and frame counts push this below the first two. A captured anomalous edge, unexpected gap, partial frame or repeatable dependence on timing with host behavior fixed would move it up.
4. **GPX2, decoder, UI or storage as the direct cause** rank low. [The backend](../../../core/tdc_backend.cpp#L935) can block on its decode queue, but the December 15 host kept servicing IN and the FPGA still had DATA ready. A GPX2 failure alone cannot explain why STATUS also stopped returning and an IN abort worked. Separate the [December 9 FT_IO_ERROR with answered STOP](sessions/2026-12-09-release4-first-stall/2026-12-10-stall-record-lab-agent.md#L122) from the persistent failures.

**Errata check.** The earlier `~/dws/FPGA/Test_project/PROJECT_STATUS.md` records the package marking `LQ4309-01 / FT601Q / 2520-B` (Rev B). Confirm the module stayed the same. The captured device descriptor has bcdDevice 0x0000, which does not independently establish silicon or internal firmware revision. [FTDI TN_168](https://ftdichip.com/wp-content/uploads/2026/07/TN_168_FT600_601-Errata-Technical-Note-1-1.pdf) 0001 and 0003–0004 concern Rev A and list Rev B fixes. 0004 sounds strikingly similar at a full bank but involves a master stopping and a missing transfer terminator. Here another frame is waiting and the bridge withholds TXE. 0006–0007 concern USB 2 suspend configurations. No published match established. The SDK's “Data loss” example also assumes no more producer data. [AN_412 §3.2](https://ftdichip.com/wp-content/uploads/2020/08/AN_412_FT600_FT601-USB-Bridge-chips-Integration.pdf#page=9) describes coordinated abort with an out-of-band signal and a conditional unaligned write. It does not establish that every Linux short result needs a standalone abort, or that a closed session is the sole reason for high TXE. Keep pre-run abort policy identical across arms. Retain the current chip settings.

## The smallest useful next experiment

These are proposed diagnostics, with no changes to the running library, hardware or firmware. Keep the current [lab rules](README.md#rules-for-working-on-this), Release 6 at 50 MHz, the same app workload and the same port. No permanent configuration writes or automatic recovery.

### 1. Verify what the driver actually does

- Record the path and SHA-256 of the loaded `libftd3xx.so`, kernel, USB speed, controller PCI ID, port and initial STATUS. Compare with the appendix. Log both directions' configured counts and the requested pipeline depth separately.
- For an opt-in test build, start with **four** 4,096-byte reads. Set both direction counts explicitly to eight for this test, or retain the current defaults and cap the test depth at four. Do not simply turn both counts up to 64. Use a **finite explicit 100 ms** timeout applied immediately before queuing, poll with a bounded deadline and keep the silence watchdog. At the observed rate four frames should normally return in about 4 ms. First prove idle start, timeout, clean stop, post-run STATUS and no silent fallback. Then try zero timeout at depth four only as a separate control.
- Timestamp submit entry and return, reap and byte count. For calibration, a few seconds of header-only usbmon on the target device are enough. Pair URB IDs, count actual IN depth and durations, count `0x01` opcodes, include bytes on cancellations. If testing the old stress setup, expect about eight active reads expiring around 10 ms. Stop if measured behavior differs and use the measured values. No long packet capture is required.
- **Preserve the failure.** [end_pipelined_reads](../../../host/src/d3xx_transport.cpp#L441) aborts outstanding polled reads after 300 ms, before the recovery STOP in `Session`. This can erase exactly the evidence sought, even with `DANTAGGER_NO_AUTO_USB_RESET=1`. Prefer bounded natural expiry for the first comparison. Separate polling from abort-on-exit in the diagnostic design. Freeze telemetry before any abort, stream clear, close or reset. Do not release buffers still owned by D3XX. If cleanup must abort, mark that run as intervened and record the FPGA count afterwards. A later probe cannot identify the original recovery step.

### 2. Vary one thing at a time

| Arm | Requested reads | Session behavior | What it tests |
|---|---|---|---|
| A | current 8 × 256 KiB | normal per-read starts | confirm a local baseline |
| A′ | 4 × 256 KiB, 100 ms | normal | separate depth from size |
| B | 4 × 4 KiB, 100 ms | normal | eliminate most streaming cancellations while **increasing** starts toward one per frame |
| C | same as B | fixed 4 KiB IN stream | remove per-read starts at matched size, depth and timeout |

Run each arm from a consistent initial state. Include setup and teardown reads in the log to catch timeouts carried over from earlier runs. If testing an abort before START, vary it separately from the read strategy. Start with A, B, C. Add A′ if A and B differ. In C use `FT_SetStreamPipe(handle, FALSE, FALSE, 0x82, 4096)` before priming, scoped to IN only. Preserve the 4 KiB START response, DATA and final response, and return to normal mode after draining outstanding work on a healthy exit. [AN_379, Streaming Transfer Design](https://www.ftdichip.com/Support/Documents/AppNotes/AN_379%20D3xx%20Programmers%20Guide.pdf#page=49) describes the intended effect. The bundled async code branches around `send_cmd_start_async` when `StreamingOn` is set. **Verify suppression on endpoint 0x01** before crediting C. If B or C still cancels reads during steady streaming, record that and test the bounded-depth zero-timeout variant with the evidence precautions above.

- **A and B fail, C stays clean** → prioritize per-read session commands. Switch back to B to check reproducibility.
- **A and A′ fail, B and C stay clean** → prioritize unfinished large reads and timeout interaction. Hold size fixed and vary expiry next. A clean B alone cannot distinguish size from cancellation.
- **C fails despite zero cancellations and zero recurring starts** → move straight to another controller and the recorder below. If only A fails, isolate depth and submission timing before attributing anything to stream mode.
- **No baseline failure** → report exposure, no resolution claim. Compare time, DATA frames, session starts and cancellations per arm. Alternate order across repeats. Keep user stops as clean exposure. For scale, zero events in one hour still permits about three per hour at a one-sided 95% Poisson upper bound (`−ln(0.05)/hours`, assuming a steady independent rate).

Use the small app trace and before/after STATUS, plus periodic totals and a short in-memory ring. Log run ID, host and field 117 counts, last complete sequence, partial scanner bytes, raw fields 102–103 and 113–124, first intervening action, and any clock fault **change**. On a preserved freeze close the app as in the runbook and use **`tdcctl stall-probe` first** before reconnect, reset or replug. Record any abort on close. Do not treat STOP-discarded frames as missing USB data or resume a measurement across an unaccounted gap.

### 3. If C also freezes

Move the same stack and cable to an independent controller with comparable data rate and exposure, then return to the original. Record actual link power settings before any single-variable power-management comparison. Keep USB 2 supported. If the fault persists across controllers, compare another matched Ft+ if available. A second PC also changes software and power, so prefer a controller swap on the same PC when possible.

For a user-loaded diagnostic image, **record transitions and completed bursts**, alongside a small raw sample window. A 4,096-cycle ring at 50 MHz spans 81.92 µs. It will usually miss the preceding frame even if stopped at the first blocked cycle. Waiting for the half-second detector guarantees overwriting it.

- Save timestamped summaries of the last 32 bursts including frame number/type, first and last accepted edge, accepted count, TXE transitions through idle, WR/BE, RXF, ownership, gap, and FIFO level. Track raw and registered TXE separately. Include the last WR release and whether TXE *ever* went low again before the next request.
- Retain the final cycles of the previous burst separately. Latch a candidate at first blocked demand, commit on prolonged wait, and keep a separate longest self-clearing example with run ID and frame number. Preserve across link reset like the existing record. Test with a 1 ms idle gap, a transient 8 ms wait, a persistent refusal and a true mid-burst stop. Recheck timing after adding fanout.
- If internal samples look normal but the failure persists, compare at the pins with a qualified external capture. A recorder on the same clock cannot prove its own sample was electrically correct. Give FTDI the package marking, configuration hash, baseline versus C result, short USB trace, boundary history and abort timeline. Ask how repeated starts are handled when the previous host transfer expired without a device abort, and what can keep TXE high after the last full bank was delivered.

## Reproducing the offline findings

The capture window here excludes the ten pre-stream command responses. Including them gives 960,994 frames across the wider app session. To reproduce the streaming count from the repository root use Python 3 with the existing capture reader.

```python
import sys, tempfile, zipfile
from pathlib import Path
sys.path.insert(0, "tools")
from usb_capture_summary import read_pcap

root = Path("docs/investigations/link-stall/sessions")
with zipfile.ZipFile(next(root.glob("*diagnosis/capture/*.zip"))) as z, tempfile.NamedTemporaryFile() as f:
    f.write(z.read(next(p for p in z.namelist() if p.endswith("pcap00") and "rehearsal" not in p)))
    f.flush()
    events = [e for e in read_pcap(f.name) if e.bus == 2 and e.dev == 18]
start = next(e.t for e in events if e.ep == 130 and e.kind == "S" and e.length == 262144)
stop = next(e.t for e in events if e.t > start + 1 and e.ep == 2 and e.kind == "S")
reads = [e for e in events if start <= e.t < stop and e.ep == 130 and e.kind == "C"]
last = max(e.t for e in reads if e.length)
print(last, sum(e.length for e in reads), sum(e.t <= last for e in reads))
# 1797364319.593268 3936190464 80409
```

To reproduce the stress timing separately, count long gaps from a completion to the next submission of the same slot. These times come from the application clock.

```python
import gzip
from pathlib import Path
from statistics import median

root = Path("docs/investigations/link-stall/sessions")
with gzip.open(next(root.glob("*readmode/stress-2-trace-at-stall.txt.gz")), "rt") as f:
    rows = [line.split() for line in f if not line.startswith("#")]
def us(row):
    return int(row[0].replace(".", ""))
submits = [us(x) for x in rows if x[3] == "S"]
delays = [us(b) - us(a) for a, b in zip(rows, rows[1:])
          if a[3] == "C" and b[3] == "S" and a[4] == b[4]]
slow = [i for i, d in enumerate(delays) if d > 5000]
print(len(delays), len(slow), sum(b-a == 8 for a, b in zip(slow, slow[1:])))
for n in (8, 64):
    print(n, median(b-a for a, b in zip(submits, submits[n:])))
# 9999 1226 1222
# 8 10153.0
# 64 81475.0
```

For the slot test, the offsets below come from the debug symbols in this exact ELF file (`gdb` commands `ptype /o *(PDEVICE_DATA)0`, `ptype /o PIPE_INFO`, `ptype /o FT_TRANSFER_CONF` and `ptype /o struct FT_PIPE_TRANSFER_CONF`). The following standalone Python example exercises only local configuration and synthetic pipe initialization. The hash guard and skip-flush flag are essential. These private layouts are for reproducing the diagnosis only. Production code should use the public API.

```python
import ctypes as c, hashlib, pathlib, struct
p = pathlib.Path("third_party/ftd3xx/1.1.8/libftd3xx.so.1.1.8")
if hashlib.sha256(p.read_bytes()).hexdigest() != "949445eb019a6fe3e314e54cc45af1b8ddb1fcdf0c377f1144a59143d0a08752":
    raise SystemExit("Different library")
lib = c.CDLL(str(p.resolve()))
for i, o in [(64, 0), (13, 5), (5, 13)]:
    cfg = c.create_string_buffer(56)
    struct.pack_into("<H", cfg, 0, 56)
    cfg[12], cfg[32] = i, o
    struct.pack_into("<I", cfg, 52, 1)  # skip device flush
    if lib.FT_SetTransferParams(cfg, 0) or lib.FT_GetTransferParams(cfg, 0):
        raise RuntimeError("params")
    if struct.unpack_from("<I", cfg, 52)[0] != 1:
        raise RuntimeError("flush enabled")
    d = c.create_string_buffer(1464)
    struct.pack_into("<I", d, 880, 1)  # one FIFO
    if not lib.init_pipe_infos(d):
        raise RuntimeError("init")
    for ep in (2, 130):
        if not lib.create_pipe(d, 0, ep, cfg):
            raise RuntimeError("pipe")
    print(i, o, cfg.raw[12], cfg.raw[32],
          *(struct.unpack_from("<I", d, k)[0] for k in (396, 892)))
    lib.destroy_pipe_infos(d)
```
