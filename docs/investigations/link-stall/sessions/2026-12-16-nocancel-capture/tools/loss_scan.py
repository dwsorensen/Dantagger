#!/usr/bin/env python3
"""Find lost DATA frames in a usbmon pcap of the FT601 (nocancel runs).

Reads pcap (linktype 220/189, 64- or 48-byte usbmon headers), keeps the
FT601's device, and for every IN (0x82) completion reads the frame header in
its first 32 data bytes (magic, type, run id, sequence).  Reports sequence
gaps in DATA frames and short/empty IN completions, with the USB events
around each.

usage: loss_scan.py PCAP DEVNUM [--context N]
"""
import struct
import sys
import time

MAGIC = b"AU2FT601"


def records(path):
    with open(path, "rb") as f:
        gh = f.read(24)
        magic = struct.unpack("<I", gh[:4])[0]
        if magic in (0xA1B2C3D4, 0xA1B23C4D):
            endian = "<"
        else:
            endian = ">"
        nano = magic in (0xA1B23C4D, 0x4D3CB2A1)
        linktype = struct.unpack(endian + "I", gh[20:24])[0]
        hlen = 64 if linktype == 220 else 48
        while True:
            rh = f.read(16)
            if len(rh) < 16:
                return
            ts_sec, ts_frac, incl, orig = struct.unpack(endian + "IIII", rh)
            data = f.read(incl)
            if len(data) < hlen:
                return
            (urb_id, typ, xfer, ep, dev, bus, fsetup, fdata, s_sec, s_usec, status, length, len_cap) = struct.unpack(
                "<QcBBBHccqiiII", data[:40])
            t = ts_sec + ts_frac / (1e9 if nano else 1e6)
            yield dict(t=t, id=urb_id, typ=typ.decode(), xfer=xfer, ep=ep, dev=dev, status=status, length=length,
                       payload=data[hlen:])


def local(t):
    return time.strftime("%H:%M:%S", time.localtime(t)) + ("%.6f" % (t % 1))[1:]


def describe(r):
    p = r["payload"]
    extra = ""
    if r["ep"] == 0x82 and r["typ"] == "C" and len(p) >= 32 and p[:8] == MAGIC:
        ftype, = struct.unpack("<H", p[10:12])
        seq, = struct.unpack("<Q", p[24:32])
        extra = " frame type %d seq %d" % (ftype, seq)
    elif r["ep"] == 0x01 and r["typ"] == "S" and len(p) >= 20:
        extra = " session cmd " + p[:20].hex()
    elif r["ep"] == 0x02 and r["typ"] == "S" and len(p) >= 32 and p[:8] == MAGIC:
        ftype, = struct.unpack("<H", p[10:12])
        extra = " command frame type %d" % ftype
    return "%s %s ep 0x%02x %-2s status %4d len %6d%s" % (local(r["t"]), r["typ"], r["ep"], "", r["status"],
                                                            r["length"], extra)


def main():
    path, dev = sys.argv[1], int(sys.argv[2])
    ctx = int(sys.argv[sys.argv.index("--context") + 1]) if "--context" in sys.argv else 12
    rows = [r for r in records(path) if r["dev"] == dev]
    print("%d records of device %d, %s to %s" % (len(rows), dev, local(rows[0]["t"]), local(rows[-1]["t"])))
    last = {}   # run id -> (seq, index)
    marks = []
    counts = {}
    for i, r in enumerate(rows):
        key = (r["ep"], r["typ"])
        counts[key] = counts.get(key, 0) + 1
        if r["ep"] != 0x82 or r["typ"] != "C":
            continue
        p = r["payload"]
        if r["length"] != 4096:
            marks.append((i, "IN completion with %d bytes, status %d" % (r["length"], r["status"])))
        if len(p) >= 32 and p[:8] == MAGIC and struct.unpack("<H", p[10:12])[0] == 1:
            run, seq = struct.unpack("<QQ", p[16:32])
            if run in last and seq != last[run][0] + 1:
                marks.append((i, "DATA sequence %d after %d (run %d): %d frame(s) missing" %
                              (seq, last[run][0], run, seq - last[run][0] - 1)))
            last[run] = (seq, i)
    for key in sorted(counts):
        print("  ep 0x%02x %s: %d" % (key[0], key[1], counts[key]))
    status_counts = {}
    for r in rows:
        if r["ep"] == 0x82 and r["typ"] == "C":
            k = (r["status"], r["length"] == 4096)
            status_counts[k] = status_counts.get(k, 0) + 1
    print("  IN completions by (status, full):", status_counts)
    print("%d marks" % len(marks))
    shown = set()
    for i, what in marks[:20]:
        print("\n=== %s at %s" % (what, local(rows[i]["t"])))
        for j in range(max(0, i - ctx), min(len(rows), i + ctx + 1)):
            print(("> " if j == i else "  ") + describe(rows[j]))


if __name__ == "__main__":
    main()
