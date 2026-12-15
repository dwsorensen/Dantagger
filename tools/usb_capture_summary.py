#!/usr/bin/env python3
"""Summarise a usbmon capture of the FT601 (tools/usb_capture.py) around the link stall.

    python3 tools/usb_capture_summary.py CAPTURE_DIR [--trace TRACE_DIR] [--out FILE]

Reads the capture (pcap from dumpcap/tcpdump, or the text interface's
files), keeps the FT601's transfers (its device numbers from devices.log),
and reports:
  - per endpoint: transfers, bytes and how they ended;
  - the gaps of 1 s or more in data from the FT601 (endpoint 0x82 IN), the
    longest first: what the PC had asked for at the start, what it asked and
    got during the gap, what it sent (commands, endpoint 0x02 OUT), and the
    USB device-number changes (a port reset or RESET_USB);
  - the transfers just before and after the longest gap's start;
  - what that says (the PC kept asking and the FT601 sent nothing; the PC
    stopped asking; a USB error);
  - with --trace (DANTAGGER_USB_TRACE files): FTDI library calls around it.
Writes the report to stdout and to CAPTURE_DIR/summary.txt (or --out).
No root needed.  Works with Python 3.6 and later.
"""

import argparse
import glob
import json
import os
import struct
import sys
from collections import Counter, defaultdict

STATUS = {
    0: "ok", -2: "ENOENT (cancelled by the PC)", -104: "ECONNRESET (cancelled by the PC)",
    -115: "EINPROGRESS (submitted)", -32: "EPIPE (endpoint halted: the device answered STALL)",
    -71: "EPROTO (USB protocol error: no/bad handshake)", -84: "EILSEQ (CRC or bit-stuff error)",
    -75: "EOVERFLOW (babble: more data than asked for)", -110: "ETIMEDOUT", -62: "ETIME",
    -108: "ESHUTDOWN (device or host controller gone)", -19: "ENODEV (device gone)",
    -121: "EREMOTEIO (short transfer refused)", -18: "EXDEV", -16: "EBUSY", -22: "EINVAL",
}
CANCELLED = (-2, -104)
ERRORS = (-32, -71, -84, -75, -110, -62, -108, -19, -121, -18)
XFER = {0: "iso", 1: "intr", 2: "ctrl", 3: "bulk"}


def status_name(s):
    return STATUS.get(s, str(s))


class Event(object):
    __slots__ = ("t", "urb", "kind", "xfer", "ep", "dev", "bus", "status", "length", "data")

    def __init__(self, t, urb, kind, xfer, ep, dev, bus, status, length, data):
        self.t, self.urb, self.kind, self.xfer, self.ep = t, urb, kind, xfer, ep
        self.dev, self.bus, self.status, self.length, self.data = dev, bus, status, length, data


# ---------------------------------------------------------------- readers

def read_pcap(path):
    """usbmon pcap (link types 189 USB_LINUX and 220 USB_LINUX_MMAPPED)."""
    with open(path, "rb") as f:
        head = f.read(24)
        if len(head) < 24:
            return []
        magic = struct.unpack("<I", head[:4])[0]
        if magic in (0xA1B2C3D4, 0xA1B23C4D):
            endian = "<"
        elif magic in (0xD4C3B2A1, 0x4D3CB2A1):
            endian = ">"
        else:
            raise ValueError("%s: not a pcap file (pcapng? capture with dumpcap -P)" % path)
        nano = magic in (0xA1B23C4D, 0x4D3CB2A1)
        linktype = struct.unpack(endian + "I", head[20:24])[0]
        if linktype not in (189, 220):
            raise ValueError("%s: link type %d is not usbmon" % (path, linktype))
        hlen = 64 if linktype == 220 else 48
        events = []
        while True:
            rec = f.read(16)
            if len(rec) < 16:
                break
            ts_s, ts_frac, incl, _orig = struct.unpack(endian + "IIII", rec)
            pkt = f.read(incl)
            if len(pkt) < 40:
                break
            # struct usbmon_packet is in the capturing host's byte order (little-endian on x86).
            urb, kind, xfer, epnum, devnum, busnum = struct.unpack("<QBBBBH", pkt[:14])
            status, length, len_cap = struct.unpack("<iII", pkt[28:40])
            t = ts_s + ts_frac / (1e9 if nano else 1e6)
            data = pkt[hlen:hlen + min(len_cap, 32)] if len(pkt) > hlen else b""
            events.append(Event(t, urb, chr(kind), XFER.get(xfer, str(xfer)), epnum, devnum, busnum, status,
                                length, data))
        return events


def read_text(path):
    """usb_capture.py's text files: '<epoch> <urb> <stamp> <S|C|E> <Bi:bus:dev:ep> ...'."""
    events = []
    with open(path) as f:
        for line in f:
            p = line.split()
            if len(p) < 6:
                continue
            try:
                t = float(p[0])
                urb = int(p[1], 16)
                kind = p[3]
                addr = p[4].split(":")
                xfer = {"B": "bulk", "C": "ctrl", "I": "intr", "Z": "iso"}.get(addr[0][0], "?")
                direction_in = addr[0][1] == "i"
                if len(addr) == 4:
                    bus, dev, ep = int(addr[1]), int(addr[2]), int(addr[3])
                else:
                    bus, dev, ep = 0, int(addr[1]), int(addr[2])
                rest = p[5:]
                if rest and rest[0] == "s":      # control setup: s bmRequestType bRequest wValue wIndex wLength
                    status = -115
                    length = int(rest[5]) if len(rest) > 5 else 0
                    tail = rest[6:]
                else:
                    status = int(rest[0].split(":")[0])
                    length = int(rest[1]) if len(rest) > 1 else 0
                    tail = rest[2:]
                data = b""
                if tail and tail[0] == "=":
                    data = bytes.fromhex("".join(tail[1:]))[:32]
            except (ValueError, IndexError):
                continue
            events.append(Event(t, urb, kind, xfer, ep | (0x80 if direction_in else 0), dev, bus, status, length,
                                data))
    return events


def load_capture(d, max_mb):
    """The newest capture files, at most max_mb in all (at least one): the
    stall is near the end (the capture is stopped minutes after it), and the
    whole ring would need several GB of memory here."""
    paths = glob.glob(os.path.join(d, "usbmon*.pcap*")) + glob.glob(os.path.join(d, "usbmon-text-*.txt"))
    paths.sort(key=lambda p: os.path.getmtime(p), reverse=True)
    chosen, total = [], 0
    for path in paths:
        size = os.path.getsize(path)
        if chosen and total + size > max_mb * 1000000:
            break
        chosen.append(path)
        total += size
    events = []
    for path in chosen:
        events.extend(read_text(path) if path.endswith(".txt") else read_pcap(path))
    events.sort(key=lambda e: e.t)
    return events, chosen, len(paths) - len(chosen)


def load_devices(d):
    """devices.log: [(epoch, bus, dev or None)]."""
    out = []
    path = os.path.join(d, "devices.log")
    if not os.path.exists(path):
        return out
    with open(path) as f:
        for line in f:
            if line.startswith("#"):
                continue
            p = line.split()
            if len(p) >= 2 and p[1] == "absent":
                out.append((float(p[0]), None, None))
            elif len(p) >= 3:
                out.append((float(p[0]), int(p[1]), int(p[2])))
    return out


def load_trace(path):
    """DANTAGGER_USB_TRACE files: [(epoch, text)], and the times streaming
    reads stopped returning data (the no-data files' 'last pipelined read')."""
    files = sorted(glob.glob(os.path.join(path, "usbtrace-*.txt"))) if os.path.isdir(path) else [path]
    out = []
    gaps = []
    notes = []
    for name in files:
        with open(name) as f:
            for line in f:
                if line.startswith("# read mode") or line.startswith("# note:"):
                    text = line[2:].strip()
                    if text not in notes:
                        notes.append(text)
                if line.startswith("# last pipelined read with bytes:") and "no-data" in name:
                    try:
                        gaps.append(float(line.split(":", 1)[1].split()[0]))
                    except (ValueError, IndexError):
                        pass
                if line.startswith("#"):
                    continue
                p = line.split(None, 1)
                try:
                    out.append((float(p[0]), "%s: %s" % (os.path.basename(name), line.strip())))
                except (ValueError, IndexError):
                    continue
    out.sort()
    load_trace.notes = notes
    return out, sorted(set(gaps))


# ---------------------------------------------------------------- analysis

def fmt_t(t):
    import time as _time
    return _time.strftime("%H:%M:%S", _time.localtime(t)) + (".%03d" % int((t % 1) * 1000))


def describe(e, t0):
    d = e.data[:16].hex() if e.data else ""
    return "%+10.3f ms  %s  ep 0x%02x %-4s dev %3d  %-34s len %6d%s" % (
        (e.t - t0) * 1000, e.kind, e.ep, e.xfer, e.dev, status_name(e.status), e.length,
        ("  data " + " ".join(d[i:i + 2] for i in range(0, len(d), 2))) if d else "")


def open_probe(e):
    return e.status == -32 and (e.ep & 0x7F) == 0


def median(values):
    v = sorted(values)
    return v[len(v) // 2] if v else 0.0


def read_endings(ev, w):
    """How the PC's reads on 0x82 ended: full, ended early with bytes
    (part-filled: the stall-trigger hypothesis of 2026-12-15), ended early
    empty; per second over the time data flowed; read sizes; lifetimes."""
    submitted = {}
    kinds = Counter()
    sizes = Counter()
    life = defaultdict(list)
    data_seconds = set()
    for e in ev:
        if e.ep != 0x82:
            continue
        if e.kind == "S":
            submitted[e.urb] = e
            sizes[e.length] += 1
            continue
        if e.kind not in ("C", "E"):
            continue
        s = submitted.pop(e.urb, None)
        req = s.length if s is not None else None
        if e.length > 0:
            data_seconds.add(int(e.t))
        if e.status == 0 and req is not None and e.length >= req:
            k = "full"
        elif e.status == 0:
            k = "short" if e.length else "empty-ok"
        elif e.status in CANCELLED:
            k = "part" if e.length else "empty"
        else:
            k = "error"
        kinds[k] += 1
        if s is not None and k in ("part", "empty"):
            life[k].append((e.t - s.t) * 1000.0)
    if not kinds:
        return
    span = len(data_seconds)
    rate = lambda n: (" (%.1f per second of streaming)" % (n / span)) if span > 0 else ""
    w("")
    w("Reads on 0x82 (the PC's IN transfers; streaming = the %d seconds in which data arrived):" % span)
    w("  ended full: %d; ended early WITH bytes (part-filled): %d%s; ended early empty: %d%s; short ok: %d; "
      "errors: %d" % (kinds["full"], kinds["part"], rate(kinds["part"]), kinds["empty"], rate(kinds["empty"]),
                      kinds["short"], kinds["error"]))
    w("  read sizes asked: %s" % ", ".join("%d B x%d" % (n, c) for n, c in sorted(sizes.items(), key=lambda x: -x[1])[:5]))
    if life["empty"] or life["part"]:
        w("  lifetime from submit to early end (median): empty %.1f ms, part-filled %.1f ms" % (
            median(life["empty"]), median(life["part"])))


def read_waiting(ev, start, end):
    """Reads waiting on 0x82 when the data stopped; the fraction of the gap
    (its last second left out: it may hold recovery steps) with at least one;
    and how long from the gap's start at least one was waiting without a break
    (the app gives up after a few seconds and is closed later: what matters is
    whether the PC was asking when the data stopped)."""
    outstanding = {}
    for e in ev:
        if e.t > start:
            break
        if e.ep != 0x82:
            continue
        if e.kind == "S":
            outstanding[e.urb] = e
        elif e.kind in ("C", "E"):
            outstanding.pop(e.urb, None)
    w_end = end - 1.0 if end - start > 2.0 else end
    waiting = dict(outstanding)
    asked = 0.0
    t_prev = start
    first_run = None if waiting else 0.0
    for e in ev:
        if e.t <= start or e.ep != 0x82:
            continue
        if e.t >= w_end:
            break
        if waiting:
            asked += e.t - t_prev
        t_prev = e.t
        if e.kind == "S":
            waiting[e.urb] = e
        elif e.kind in ("C", "E"):
            waiting.pop(e.urb, None)
            # A read ending and its replacement come microseconds apart.
            if not waiting and first_run is None:
                nxt = next((x for x in ev if x.t > e.t and x.ep == 0x82 and x.kind == "S"), None)
                if nxt is None or nxt.t - e.t > 0.01:
                    first_run = e.t - start
    if waiting and w_end > t_prev:
        asked += w_end - t_prev
    if first_run is None:
        first_run = end - start
    return outstanding, (asked / (w_end - start) if w_end > start else 0.0), first_run


def kept_asking(first_run, length):
    """The PC was asking when the data stopped and went on asking."""
    return first_run >= min(1.0, 0.9 * length)


def analyse(events, devices, meta, trace, report, at=None, trace_gaps=()):
    w = report.append
    if not events:
        w("No usbmon events in the capture.")
        return
    bus = meta.get("bus")
    devnums = set(dv for (_, b, dv) in devices if dv is not None)
    if not devnums:
        # No devices.log: the device with the most bulk IN bytes on endpoint 0x82.
        c = Counter()
        for e in events:
            if e.ep == 0x82 and e.kind == "C":
                c[(e.bus, e.dev)] += e.length
        if c:
            (bus, dv), _ = c.most_common(1)[0]
            devnums = {dv}
    ev = [e for e in events if e.dev in devnums and (bus is None or e.bus in (bus, 0))]
    w("Capture: %s .. %s (%.1f s), %d usbmon events, %d of them the FT601's (bus %s, device number(s) %s)" % (
        fmt_t(events[0].t), fmt_t(events[-1].t), events[-1].t - events[0].t, len(events), len(ev), bus,
        ", ".join(str(x) for x in sorted(devnums))))
    if meta:
        w("Capture settings: method %s, FT601 %s at %s Mb/s, %s" % (
            meta.get("method"), meta.get("serial"), meta.get("speed"), meta.get("host", "")))
    if not ev:
        w("No transfers of the FT601 in the capture.")
        return

    # Per endpoint.
    w("")
    w("Per endpoint (S = submitted by the PC, C = completed):")
    per = defaultdict(lambda: {"S": 0, "C": 0, "bytes": 0, "status": Counter()})
    for e in ev:
        p = per[(e.ep, e.xfer)]
        if e.kind == "S":
            p["S"] += 1
        elif e.kind in ("C", "E"):
            p["C"] += 1
            p["status"][e.status] += 1
            p["bytes"] += e.length   # a read ended (cancelled) early still delivered its bytes
    for (ep, xfer), p in sorted(per.items()):
        st = ", ".join("%s x%d" % (status_name(s), n) for s, n in p["status"].most_common())
        w("  ep 0x%02x %-4s  submitted %d, completed %d, %.1f MB; endings: %s" % (
            ep, xfer, p["S"], p["C"], p["bytes"] / 1e6, st))
    # D3XX probes with control requests at every open that the FT601 answers
    # with STALL (EPIPE on endpoint 0): normal, also on a healthy board.
    errors = [e for e in ev if e.kind in ("C", "E") and e.status in ERRORS and not open_probe(e)]
    probes = [e for e in ev if e.kind in ("C", "E") and open_probe(e)]
    if probes:
        w("")
        w("Control requests refused (EPIPE on endpoint 0) at device opens: %d, at %s. D3XX probes at every open; "
          "a healthy board shows the same: not an error." % (
              len(probes), ", ".join(sorted(set(fmt_t(e.t)[:8] for e in probes)))))
    if errors:
        w("")
        w("USB ERRORS (%d):" % len(errors))
        for e in errors[:20]:
            w("  %s  %s" % (fmt_t(e.t), describe(e, e.t)))

    read_endings(ev, w)

    # Data from the FT601: completions on 0x82 with bytes, whatever their
    # status (D3XX ends most reads early: they end "cancelled" with bytes).
    data_in = [e for e in ev if e.ep == 0x82 and e.kind == "C" and e.length > 0]
    if not data_in:
        w("")
        w("No data from the FT601 (ep 0x82) in the capture.")
        return
    gaps = []
    for a, b in zip(data_in, data_in[1:]):
        if b.t - a.t >= 1.0:
            gaps.append((a, b))
    end_gap = ev[-1].t - data_in[-1].t
    if end_gap >= 1.0:
        gaps.append((data_in[-1], None))
    gaps.sort(key=lambda g: -((g[1].t if g[1] else ev[-1].t) - g[0].t))
    w("")
    w("Data from the FT601 (ep 0x82): %.1f MB in %d transfers, %s .. %s" % (
        sum(e.length for e in data_in) / 1e6, len(data_in), fmt_t(data_in[0].t), fmt_t(data_in[-1].t)))
    if not gaps:
        w("No gap of 1 s or more in data from the FT601: no stall in this capture.")
        return
    w("Gaps of 1 s or more in data from the FT601, longest first (idle time between measurements is a "
      "gap too; the stall is picked below):")
    for a, b in gaps[:8]:
        end = b.t if b else ev[-1].t
        _, frac, run = read_waiting(ev, a.t, end)
        w("  %s .. %s  %6.1f s, the PC asking %3.0f %% of it, from its start for %.1f s%s" % (
            fmt_t(a.t), fmt_t(end), end - a.t, 100 * frac, run, "" if b else " (to the end of the capture)"))

    # Which gap is the stall: --at, else the Dantagger trace's no-data file
    # (written only while streaming reads run), else the longest.
    chosen, why = None, ""
    anchors = [(at, "--at %s" % fmt_t(at))] if at is not None else \
        [(t, "the Dantagger trace's no-data file") for t in reversed(trace_gaps)]
    for t, label in anchors:
        for g in gaps:
            g_end = g[1].t if g[1] else ev[-1].t
            if g[0].t - 2.0 <= t <= g_end:
                chosen, why = g, "picked by " + label
                break
        if chosen:
            break
    if chosen is None:
        asking = [g for g in gaps
                  if kept_asking(read_waiting(ev, g[0].t, g[1].t if g[1] else ev[-1].t)[2],
                                 (g[1].t if g[1] else ev[-1].t) - g[0].t)]
        if asking:
            chosen = asking[0]
            why = "the longest gap in which the PC kept asking for data"
        else:
            chosen = gaps[0]
            why = "the longest gap"
        why += (" (no gap contains the given time)" if anchors else " (--at HH:MM:SS or --trace picks another)")
    a, b = chosen
    start, end = a.t, (b.t if b else ev[-1].t)
    w("")
    w("THE STALL: from %s (the last data from the FT601) for %.1f s; %s" % (fmt_t(start), end - start, why))
    outstanding, asked_fraction, first_run = read_waiting(ev, start, end)
    w_end = end - 1.0 if end - start > 2.0 else end
    during = [e for e in ev if start < e.t < end]
    in_sub = [e for e in during if e.ep == 0x82 and e.kind == "S"]
    in_done = Counter((e.status, e.length) for e in during if e.ep == 0x82 and e.kind in ("C", "E"))
    out_done = Counter(e.status for e in during if e.ep == 0x02 and e.kind in ("C", "E"))
    other = Counter((e.ep, e.xfer, e.kind) for e in during if e.ep not in (0x82, 0x02))
    w("  reads the PC had waiting on 0x82 when the data stopped: %d" % len(outstanding))
    w("  the PC had at least one read waiting for %.0f %% of the gap%s, without a break from its start for %.1f s" % (
        100 * asked_fraction, " (its last second left out)" if w_end < end else "", first_run))
    w("  during the gap: %d reads submitted on 0x82; reads ended: %s" % (
        len(in_sub), ", ".join("%s len %d x%d" % (status_name(s), l, n) for (s, l), n in in_done.most_common(6))
        or "none"))
    w("  PC-to-FT601 transfers on 0x02 (commands) completed during the gap: %s" % (
        ", ".join("%s x%d" % (status_name(s), n) for s, n in out_done.most_common()) or "none"))
    if other:
        w("  other endpoints during the gap: %s" % ", ".join(
            "ep 0x%02x %s %s x%d" % (ep, x, k, n) for (ep, x, k), n in sorted(other.items())))
    changes = [(t, bb, dv) for (t, bb, dv) in devices if start - 1 <= t <= end + 30]
    if changes:
        w("  FT601 USB state (devices.log) around the gap: %s" % "; ".join(
            "%s %s" % (fmt_t(t), "absent" if dv is None else "bus %d device %d" % (bb, dv)) for t, bb, dv in changes))
    last = a
    w("  the last data before the gap: %s, %d bytes, first bytes %s" % (
        fmt_t(last.t), last.length, last.data[:16].hex() or "(not captured)"))

    # Interpretation.
    w("")
    w("WHAT IT SAYS:")
    gap_errors = [e for e in during if e.kind in ("C", "E") and e.status in ERRORS and not open_probe(e)]
    if gap_errors:
        kinds = Counter(e.status for e in gap_errors)
        w("  USB errors during the gap: %s. %s" % (
            ", ".join("%s x%d" % (status_name(s), n) for s, n in kinds.most_common()),
            "An endpoint halt (EPIPE) means the FT601 itself refused the endpoint."
            if -32 in kinds else "Protocol/CRC errors point at the USB link (cable, port, hub) or a device "
            "that stopped answering at the USB level."))
    if kept_asking(first_run, end - start):
        cancelled = sum(n for (s, l), n in in_done.items() if s in CANCELLED)
        w("  The PC kept asking for data: %d read(s) waiting when the data stopped, %d more submitted during the "
          "gap, at least one waiting without a break for the first %.1f s (%.0f %% of the gap: the app gives up "
          "after a few seconds)%s. The FT601 answered none of them with data, so the PC side was not what "
          "stopped. "
          "The stuck part is the FT601 (or the FPGA not giving it data: the FPGA's stall record says which)." % (
              len(outstanding), len(in_sub), first_run, 100 * asked_fraction,
              (", %d ended by the PC (FTDI's library ends idle reads every ~100 ms)" % cancelled) if cancelled else ""))
    elif asked_fraction <= 0.1:
        w("  The PC stopped asking for data: it had no read waiting on 0x82 for %.0f %% of the gap. The host "
          "software stopped reading; look at the app/library, not the FT601." % (100 - 100 * asked_fraction))
    else:
        w("  Mixed: the PC had a read waiting for only %.0f %% of the gap (it stopped and restarted reading). "
          "Look at when reads were waiting (the listing below) against when the app was closed or the probe "
          "ran." % (100 * asked_fraction))
    if out_done.get(0):
        w("  The FT601 accepted %d PC-to-FPGA transfer(s) during the gap: its OUT direction kept working." % out_done[0])

    # Detail around the start.
    w("")
    w("Transfers around the start of the gap (time relative to the last data):")
    idx = max(i for i, e in enumerate(ev) if e.t <= start)
    for e in ev[max(0, idx - 40):idx + 31]:
        w("  " + describe(e, start))
    if b:
        w("")
        w("Transfers around the end of the gap (data again at %s):" % fmt_t(b.t))
        idx = max(i for i, e in enumerate(ev) if e.t <= b.t)
        for e in ev[max(0, idx - 15):idx + 6]:
            w("  " + describe(e, b.t))
    if trace:
        near = [(t, text) for (t, text) in trace if start - 2 <= t <= start + 2]
        w("")
        w("Dantagger USB trace within 2 s of the gap's start (%d events; the last 60):" % len(near))
        for t, text in near[-60:]:
            w("  %+10.3f ms  %s" % ((t - start) * 1000, text))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("capture_dir")
    ap.add_argument("--trace", default=None, help="DANTAGGER_USB_TRACE directory or file")
    ap.add_argument("--out", default=None, help="report file (default CAPTURE_DIR/summary.txt)")
    ap.add_argument("--at", default=None,
                    help="time of the stall (HH:MM:SS today, or epoch seconds) when the capture holds several gaps")
    ap.add_argument("--max-mb", type=int, default=300,
                    help="read only the newest capture files, this many MB in all (default 300)")
    args = ap.parse_args()
    d = os.path.abspath(os.path.expanduser(args.capture_dir))
    meta = {}
    if os.path.exists(os.path.join(d, "meta.json")):
        with open(os.path.join(d, "meta.json")) as f:
            meta = json.load(f)
    events, files, skipped = load_capture(d, args.max_mb)
    trace, trace_gaps = load_trace(args.trace) if args.trace else ([], [])
    at = None
    if args.at:
        if ":" in args.at:
            import time as _time
            h, m, sec = (args.at.split(":") + ["0"])[:3]
            lt = list(_time.localtime(events[-1].t if events else _time.time()))
            lt[3], lt[4], lt[5] = int(h), int(m), int(float(sec))
            at = _time.mktime(tuple(lt))
        else:
            at = float(args.at)
    report = ["usb_capture_summary: %s (%d capture file(s) read%s)" % (
        d, len(files), ", %d older one(s) skipped: --max-mb to read more" % skipped if skipped else "")]
    notes = getattr(load_trace, "notes", []) if args.trace else []
    if notes:
        report.append("Dantagger trace: read mode and read statistics per streaming session (last 12):")
        report.extend("  " + n for n in notes[-12:])
    analyse(events, load_devices(d), meta, trace, report, at, trace_gaps)
    text = "\n".join(report) + "\n"
    sys.stdout.write(text)
    out = args.out or os.path.join(d, "summary.txt")
    with open(out, "w") as f:
        f.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
