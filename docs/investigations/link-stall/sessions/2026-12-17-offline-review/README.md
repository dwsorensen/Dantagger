# December 17 offline review

**Update after review.** The user accepted rare marked gaps and chose
nocancel for normal lab operation in 0.3.7. The following review concerns
the earlier trials. The proposed race diagnostic remains deferred.

Nocancel greatly improved observed uptime. The
evidence for the freeze points to the host and bridge read session. There
is also a specific D3XX polling race that could explain the missing frames.
No board access or new lab observations in this review.

## Where the default run stopped

I decoded the little-endian usbmon records directly from the [December 15
zip](../2026-12-15-diagnosis/capture/stall-20261215-1233.zip), bus 2,
device 18. I paired 0x82 submissions and completions by URB ID and counted
bytes even when status was −2. Comparing the two nonempty completions
separated by the longest silence gives the following timeline.

| Seconds from last nonempty completion | Observation |
|---:|---|
| −1007.4649 | START submitted on 0x02 |
| −2 to 0 | 6–8 IN requests outstanding after each IN event |
| 0 | 253,952 bytes returned on cancellation, seven requests still pending |
| +0.000180 | Next IN submitted |
| First two seconds | 160 new IN requests, 159 empty cancellations, zero bytes |
| +2.1372 | Next FPGA command submitted |
| +224.521378 | Session command 3 at probe open |
| +228.029077 | Session command 0 at abort |
| +228.229491 | 4,096 bytes on a cancelled IN completion, payload unavailable |

Through time zero the kernel returned 3,936,231,424 bytes, exactly
960,994 frames including 11 expected replies. Both the [app](../2026-12-15-diagnosis/app.txt)
and [FPGA](../2026-12-15-diagnosis/probe.txt) count 960,983 DATA frames.
The totals leave no missing complete frame. They cannot establish internal
buffer occupancy at the instant TXE changed or exclude every bus error.
The 228 s FPGA record strongly supports abort as the point data resumed.
The old probe verified communication only after RESET_USB.

The [stress probe](../2026-12-16-readmode/stress-2-probe.txt) verified
recovery at abort after reopen failed. Both ends counted 1,032,686 frames.
The last nonempty app read was 12,288 bytes. In the compressed stress trace
the median interval over eight submissions was 10.153 ms and over 64 was
81.475 ms. This supports the eight-slot interpretation in [Astra](../../astra_report.md).
One freeze in 3,027 s across two runs weakens a simple per-expiry model.
Stress changed several variables and the trial cannot exclude timeout effects.

## Loss accounting

Summing only final “nocancel mode” lines across the six [compressed traces](../2026-12-16-nocancel-capture/traces/)
avoids double-counting pre-teardown lines. In 16 runs there were 69,682,447
full reads (285.42 GB including replies), 15 empty, zero partial and four
errors at the user disconnect. The two long runs show 3 and 12 empty reads
respectively. The [app](../2026-12-16-nocancel-capture/app-log.txt) reports
the same counts of missing frames, 166 + 314 missing **records** and 15 + 2
additional events skipped during resynchronization. Records include timing
information. The exact event loss cannot be read from the overflow banners.

The [final STATUS](../2026-12-16-nocancel-capture/status-after.txt) reports
63,211,595 DATA frames, dropped 0, FIFO maximum 1,013 and no stall since
reconfiguration. The 63,211,589 full reads plus 12 missing frames balance
with six replies including four at teardown. The 55.465 ms wait is a maximum
since configuration. Its time and relation to the FIFO maximum are unknown.

The [saved scan](../2026-12-16-nocancel-capture/scan-pcap02.txt) reports all
268,820 IN completions full and successful. The [window](../2026-12-16-nocancel-capture/window-124150-124202.txt)
shows no sequence gap in the 12:41:55 warning second. Its gap at 12:41:58.676
skips four sequences and five session counters. The [offset](../2026-12-16-nocancel-capture/offset-pcap02.txt)
changes 302 times, returning to 18. The script pairs by observation order,
so the offset can vary with batching. This supports host loss but cannot
identify the exact missing frame. The original pcap is on the lab PC.

The 0.3.6 trace tails contain no individual successful empty completions.
[ReadStats](../../../../../host/src/read_mode.cpp#L89) combines zero-byte
FT_OK and FT_TIMEOUT. In contrast, the [0.3.5 trace](../2026-12-16-nocancel-run/trace-long-run-at-failure.txt)
directly shows slot 3 returning FT_OK with zero bytes at 11:49:20.499389
and being resubmitted 49 µs later. The app saw sequence 269571 instead of
269570 and a 54-record gap.

## A testable cause for missing frames

In the bundled Linux x86-64 libftd3xx.so 1.1.8 (SHA-256
`949445eb019a6fe3e314e54cc45af1b8ddb1fcdf0c377f1144a59143d0a08752`),
inspect each symbol with `objdump -d -Mintel --disassemble=SYMBOL`.

1. FT_ReadPipeAsync sets pending at 0xbd34 and clears the count at 0xbd41.
2. transfer_cb stores translated status at 0x112aa, then actual length at
   0x112bc, then signals the event at 0x112db.
3. FT_GetOverlappedResult checks pending at 0xc4a0. Once status changes it
   bypasses the event and reads the count at 0xc509. Even wait=true can
   follow this path if called after the status store.
4. [Dantagger](../../../../../host/src/d3xx_transport.cpp#L395) copies the
   reported byte count and resubmits the slot. A poll while the callback
   pauses between stores can therefore discard an entire frame.

Offline check from the repository root, only for this inspected binary.
The synthetic structure models successive states of the same read. The
nonblocking function only checks the handle for non-null on this path.

```python
from ctypes import CDLL, byref, c_uint32, c_void_p
lib = CDLL("./third_party/ftd3xx/1.1.8/libftd3xx.so")
ov = (c_uint32 * 8)(0x103, 0)
def poll():
    count = c_uint32(999)
    status = lib.FT_GetOverlappedResult(c_void_p(1), byref(ov), byref(count), 0)
    print(status, count.value)
poll()
ov[0] = lib.translateTransferStatus(0)
poll()
ov[1] = 4096
poll()
```

Observed status and count pairs were (25, 0), (0, 0), (0, 4096).
This checks the intermediate state deterministically. It does not measure
the frequency of concurrent execution or establish what happened in the lab.

**Next test.** Verify the loaded library hash. Keep four one-frame reads
and zero timeout. On an empty result retain the slot, log status and time,
check its completion event with a bounded wait and re-query the same result
before reuse. Record whether the count becomes 4096 and whether the frame
header matches the expected run and sequence. Preserve the watchdog and
report unresolved gaps. This needs only small exception logs. Separately,
compare matched read plans with differing expiry settings and measure
actual expiries. A timer that never fires gives little information about
cancellation. Keep automatic recovery deferred.
