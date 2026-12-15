"""Tests for tools/usb_capture.py (dry run) and tools/usb_capture_summary.py
(synthetic usbmon captures, pcap and text).  No root, no device.

    python3 tests/test_usb_capture.py        (or pytest tests/test_usb_capture.py)
"""

import os
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CAPTURE = os.path.join(ROOT, "tools", "usb_capture.py")
SUMMARY = os.path.join(ROOT, "tools", "usb_capture_summary.py")
T0 = 1765800000.0
BUS = 4


def scenario(kind="nak"):
    """Events (t, urb, 'S'|'C', xfer, ep, dev, status, length, data) and devices.log lines.

    3 s of streaming (8 reads of 4096 B in flight), then a 20 s gap, then a
    port reset (new device number) and data again.  kind:
      nak      the PC keeps 8 reads waiting; FTDI ends one every 100 ms (-2)
               and submits another; a command (0x02 OUT) completes during it
      stopped  the PC has no read waiting during the gap
      epipe    as nak, plus an EPIPE ending on 0x82
    """
    ev = []
    urb = [0x1000]

    def new_urb():
        urb[0] += 0x40
        return urb[0]

    dev = 7
    pending = []
    t = T0
    for _ in range(8):
        u = new_urb()
        ev.append((t, u, "S", 3, 0x82, dev, -115, 4096, b""))
        pending.append(u)
    for i in range(3000):            # 3 s, a frame every ms
        t = T0 + 0.001 * (i + 1)
        u = pending.pop(0)
        # "cancelled": as on the lab PC 2026-12-15, D3XX ends the reads early:
        # the data arrives in completions with status ENOENT and bytes.
        ev.append((t, u, "C", 3, 0x82, dev, -2 if kind == "cancelled" else 0, 4096 if kind != "cancelled" else 2048,
                   bytes([0xA5, 0x5A, 0, 0x10]) * 8))
        u2 = new_urb()
        ev.append((t + 0.00001, u2, "S", 3, 0x82, dev, -115, 4096, b""))
        pending.append(u2)
        if i == 1000:
            c = new_urb()
            ev.append((t + 0.0002, c, "S", 3, 0x02, dev, -115, 64, b"\x01" * 32))
            ev.append((t + 0.0004, c, "C", 3, 0x02, dev, 0, 64, b""))
    last_data = t
    gap_end = last_data + 20.0
    if kind == "stopped":
        for u in pending:
            ev.append((last_data + 0.01, u, "C", 3, 0x82, dev, -2, 0, b""))
        pending = []
    else:
        k = 0
        tt = last_data + 0.1
        while tt < gap_end - 0.6:
            u = pending.pop(0)
            status = -32 if (kind == "epipe" and k == 5) else -2
            ev.append((tt, u, "C", 3, 0x82, dev, status, 0, b""))
            u2 = new_urb()
            ev.append((tt + 0.00001, u2, "S", 3, 0x82, dev, -115, 4096, b""))
            pending.append(u2)
            if k == 20:
                c = new_urb()
                ev.append((tt + 0.001, c, "S", 3, 0x02, dev, -115, 64, b"\x02" * 32))
                ev.append((tt + 0.002, c, "C", 3, 0x02, dev, 0, 64, b""))
            k += 1
            tt += 0.1
    # Port reset: the device leaves and comes back as device 8; data again.
    devices = ["# epoch bus dev speed", "%.6f %d %d 480" % (T0, BUS, 7),
               "%.6f absent" % (gap_end - 0.5), "%.6f %d %d 480" % (gap_end - 0.2, BUS, 8)]
    dev = 8
    for i in range(10):
        u = new_urb()
        ev.append((gap_end + 0.001 * i, u, "S", 3, 0x82, dev, -115, 4096, b""))
        ev.append((gap_end + 0.001 * i + 0.0005, u, "C", 3, 0x82, dev, 0, 4096, bytes([0xA5, 0x5A, 0, 0x20]) * 8))
    if kind == "epipe":
        # D3XX's control probes at open, refused by the FT601 (normal), also inside the gap.
        for t_open in (T0 - 0.01, last_data + 5.0):
            for i in range(6):
                ev.append((t_open + 0.0001 * i, 0x7000 + i, "C", 2, 0x80, 7, -32, 0, b""))
    # An unrelated device on the same bus (a mouse) must be ignored.
    for i in range(50):
        ev.append((T0 + 0.5 * i, 0x9000 + i, "C", 1, 0x81, 3, 0, 4, b"\x00\x01\x00\x00"))
    ev.sort(key=lambda e: e[0])
    return ev, devices


def write_pcap(path, events, linktype=220):
    hlen = 64 if linktype == 220 else 48
    with open(path, "wb") as f:
        f.write(struct.pack("<IHHiIII", 0xA1B2C3D4, 2, 4, 0, 0, 96, linktype))
        for (t, urb, kind, xfer, ep, dev, status, length, data) in events:
            sec = int(t)
            usec = int(round((t - sec) * 1e6))
            head = struct.pack("<QBBBBHbbqiiII", urb, ord(kind), xfer, ep, dev, BUS, 0, 0 if data else 1,
                               sec, usec, status, length, len(data))
            head += b"\x00" * 8                      # setup
            if linktype == 220:
                head += b"\x00" * 16                 # interval, start_frame, xfer_flags, ndesc
            assert len(head) == hlen
            pkt = head + data
            f.write(struct.pack("<IIII", sec, usec, len(pkt), len(pkt)))
            f.write(pkt)


def write_text(path, events):
    letters = {3: "B", 2: "C", 1: "I", 0: "Z"}
    with open(path, "w") as f:
        for (t, urb, kind, xfer, ep, dev, status, length, data) in events:
            addr = "%s%s:%d:%03d:%d" % (letters[xfer], "i" if ep & 0x80 else "o", BUS, dev, ep & 0x0F)
            stamp = int((t % 4096) * 1e6)
            tail = ("= " + " ".join(data[i:i + 4].hex() for i in range(0, len(data), 4))) if data else ("<" if ep & 0x80 else ">")
            f.write("%.6f %x %d %s %s %d %d %s\n" % (t, urb, stamp, kind, addr, status, length, tail))


def run_summary(d):
    out = subprocess.run([sys.executable, SUMMARY, d], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                         universal_newlines=True)
    assert out.returncode == 0, out.stdout
    return out.stdout


def make_dir(kind, fmt):
    d = tempfile.mkdtemp(prefix="usbcap_test_")
    events, devices = scenario(kind)
    if fmt == "pcap":
        write_pcap(os.path.join(d, "usbmon.pcap0"), events)
    elif fmt == "pcap48":
        write_pcap(os.path.join(d, "usbmon.pcap0"), events, linktype=189)
    else:
        write_text(os.path.join(d, "usbmon-text-000001.txt"), events)
    with open(os.path.join(d, "devices.log"), "w") as f:
        f.write("\n".join(devices) + "\n")
    with open(os.path.join(d, "meta.json"), "w") as f:
        f.write('{"bus": %d, "method": "test", "serial": "000000000001", "speed": "480"}' % BUS)
    return d


def test_summary_nak_all_formats():
    for fmt in ("pcap", "pcap48", "text"):
        d = make_dir("nak", fmt)
        text = run_summary(d)
        assert "THE STALL" in text, (fmt, text)
        assert "for 20.0 s" in text, (fmt, text)
        # 7: the read that brought the last data has completed; its replacement comes 10 us later.
        assert "reads the PC had waiting on 0x82 when the data stopped: 7" in text, (fmt, text)
        assert "at least one read waiting for 100 % of the gap" in text, (fmt, text)
        assert "The PC kept asking for data" in text, (fmt, text)
        assert "accepted 1 PC-to-FPGA transfer" in text, (fmt, text)
        assert "absent" in text and "bus 4 device 8" in text, (fmt, text)
        assert "a5 5a 00 10" in text, (fmt, text)          # the last frame's first bytes
        assert "ep 0x81" not in text.split("Per endpoint")[1].split("Data from")[0], (fmt, "other device leaked")
        assert os.path.exists(os.path.join(d, "summary.txt"))


def test_summary_data_in_cancelled_reads():
    text = run_summary(make_dir("cancelled", "pcap"))
    assert "for 20.0 s" in text and "The PC kept asking" in text, text      # dated from the last bytes, not the last ok
    assert "no stall" not in text and text.count(" s, the PC asking") == 1, text   # no false gaps during the run
    assert "ended early WITH bytes (part-filled): 3000 (600.0 per second of streaming)" in text, text
    assert "read sizes asked: 4096 B x" in text, text
    assert "lifetime from submit to early end" in text, text


def test_summary_host_stopped():
    text = run_summary(make_dir("stopped", "pcap"))
    assert "The PC stopped asking for data" in text and "waiting for 0 % of the gap" in text, text
    assert "The PC kept asking" not in text, text


def test_summary_usb_error():
    text = run_summary(make_dir("epipe", "pcap"))
    assert "USB ERRORS (1)" in text and "EPIPE" in text, text   # the bulk one, not the 12 control probes
    assert "Control requests refused (EPIPE on endpoint 0) at device opens: 12" in text, text
    assert "USB errors during the gap: EPIPE (endpoint halted: the device answered STALL) x1." in text, text
    assert "An endpoint halt (EPIPE)" in text, text


def test_summary_no_stall():
    d = tempfile.mkdtemp(prefix="usbcap_test_")
    events, _ = scenario("nak")
    write_pcap(os.path.join(d, "usbmon.pcap0"), [e for e in events if e[0] < T0 + 2.5])
    text = run_summary(d)
    assert "no stall in this capture" in text, text


def test_summary_trace_merge():
    d = make_dir("nak", "pcap")
    trace = os.path.join(d, "trace")
    os.makedirs(trace)
    last = T0 + 3.0
    with open(os.path.join(trace, "usbtrace-x-no-data-1s.txt"), "w") as f:
        f.write("# Dantagger USB transfer trace\n")
        f.write("%.6f 2026-12-15 10:00:03.000000 C 3 FT_OK 4096 4096\n" % (last - 0.0005))
        f.write("%.6f 2026-12-15 10:00:03.100000 C 4 FT_TIMEOUT 0 4096\n" % (last + 0.1))
    out = subprocess.run([sys.executable, SUMMARY, d, "--trace", trace], stdout=subprocess.PIPE,
                         universal_newlines=True)
    assert out.returncode == 0
    assert "Dantagger USB trace within 2 s" in out.stdout and "FT_TIMEOUT" in out.stdout, out.stdout


def with_idle_gap(events):
    """A short measurement 40 s before the scenario, then 37 s of idle (no read
    waiting): a gap longer than the stall that is not the stall."""
    extra = []
    for i in range(100):
        t = T0 - 40.0 + 0.001 * i
        extra.append((t, 0x500000 + i, "S", 3, 0x82, 7, -115, 4096, b""))
        extra.append((t + 0.0005, 0x500000 + i, "C", 3, 0x82, 7, 0, 4096, bytes([0xA5, 0x5A, 0, 0x01]) * 8))
    return sorted(extra + events, key=lambda e: e[0])


def test_summary_picks_the_stall_not_idle():
    events, devices = scenario("nak")
    d = tempfile.mkdtemp(prefix="usbcap_test_")
    write_pcap(os.path.join(d, "usbmon.pcap0"), with_idle_gap(events))
    with open(os.path.join(d, "devices.log"), "w") as f:
        f.write("\n".join(devices) + "\n")
    text = run_summary(d)
    # Without a time: the longest gap in which the PC kept asking (the 39.9 s idle gap is longer).
    assert "for 20.0 s; the longest gap in which the PC kept asking" in text, text
    assert "39.9 s, the PC asking   0 % of it" in text, text
    import time as _time
    at = _time.strftime("%H:%M:%S", _time.localtime(T0 + 8.0))
    out = subprocess.run([sys.executable, SUMMARY, d, "--at", at], stdout=subprocess.PIPE, universal_newlines=True)
    assert "for 20.0 s; picked by --at" in out.stdout and "The PC kept asking" in out.stdout, out.stdout
    trace = os.path.join(d, "trace")
    os.makedirs(trace)
    with open(os.path.join(trace, "usbtrace-20261215-100003-pid1-1-no-data-1s.txt"), "w") as f:
        f.write("# reason: no-data-1s\n# last pipelined read with bytes: %.6f 2026-12-15 10:00:03.000000\n" %
                (T0 + 3.0))
    out = subprocess.run([sys.executable, SUMMARY, d, "--trace", trace], stdout=subprocess.PIPE,
                         universal_newlines=True)
    assert "for 20.0 s; picked by the Dantagger trace" in out.stdout, out.stdout


def fake_sysfs(devices):
    root = tempfile.mkdtemp(prefix="usbcap_sysfs_")
    for i, (serial, bus, dev) in enumerate(devices):
        p = os.path.join(root, "%d-%d" % (bus, i + 1))
        os.makedirs(p)
        for name, value in (("idVendor", "0403"), ("idProduct", "601f"), ("serial", serial),
                            ("busnum", str(bus)), ("devnum", str(dev)), ("speed", "480")):
            with open(os.path.join(p, name), "w") as f:
                f.write(value + "\n")
    other = os.path.join(root, "1-1")
    os.makedirs(other)
    with open(os.path.join(other, "idVendor"), "w") as f:
        f.write("046d\n")
    return root


def test_capture_dry_run():
    sysfs = fake_sysfs([("000000000001", 4, 7)])
    for method, needle in (("tcpdump", "-i usbmon4"), ("dumpcap", "-i usbmon4"), ("text", "usbmon/4u")):
        out = subprocess.run([sys.executable, CAPTURE, "--out", "/tmp/x", "--dry-run", "--sysfs", sysfs,
                              "--method", method], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             universal_newlines=True)
        assert out.returncode == 0, out.stdout
        assert "bus 4 device 7" in out.stdout and needle in out.stdout, out.stdout
    out = subprocess.run([sys.executable, CAPTURE, "--out", "/tmp/x", "--dry-run", "--sysfs", sysfs,
                          "--method", "tcpdump"], stdout=subprocess.PIPE, universal_newlines=True)
    assert "-Z root" in out.stdout and "-W 20" in out.stdout and "-C 100" in out.stdout, out.stdout


def test_capture_needs_one_ft601():
    for devs in ([], [("000000000001", 4, 7), ("000000000002", 3, 2)]):
        out = subprocess.run([sys.executable, CAPTURE, "--out", "/tmp/x", "--dry-run", "--sysfs", fake_sysfs(devs)],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
        assert out.returncode != 0 and "expected exactly one FT601" in out.stdout, out.stdout
    out = subprocess.run([sys.executable, CAPTURE, "--out", "/tmp/x", "--dry-run", "--serial", "000000000002",
                          "--sysfs", fake_sysfs([("000000000001", 4, 7), ("000000000002", 3, 2)])],
                         stdout=subprocess.PIPE, universal_newlines=True)
    assert out.returncode == 0 and "bus 3 device 2" in out.stdout, out.stdout


if __name__ == "__main__":
    tests = [v for k, v in sorted(globals().items()) if k.startswith("test_") and callable(v)]
    for test in tests:
        test()
        print("PASS", test.__name__)
    print("%d tests PASS" % len(tests))
