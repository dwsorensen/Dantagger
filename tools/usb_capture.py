#!/usr/bin/env python3
"""Capture the FT601's USB traffic with Linux usbmon (TDC link-stall diagnosis).

Run as root (sudo), before streaming; stop it with Ctrl-C after the stall
(after `tdcctl stall-probe`).  It records the header of every USB transfer on
the FT601's bus (and the first 32 data bytes) into a ring of files, so only
the last FILES x FILE_MB megabytes are kept: the minutes before the stall.

    sudo python3 tools/usb_capture.py --out ~/stall-20261215
    ... stream until the stall, close the app, run tdcctl stall-probe ...
    Ctrl-C
    python3 tools/usb_capture_summary.py ~/stall-20261215

Writes into OUT:
    usbmon*.pcap (dumpcap or tcpdump) or usbmon-text-*.txt (no capture tool
    installed: the kernel's text interface, times converted to wall clock),
    devices.log  the FT601's USB bus/device number over time (a port reset or
                 RESET_USB gives it a new device number),
    capture.log  what this script did, the capture tool's own messages,
    meta.json    settings, start and end times.
The files are handed back to the user who ran sudo.  Nothing is sent to any
device: usbmon only watches.  Works with Python 3.6 and later.
"""

import argparse
import glob
import json
import os
import shutil
import signal
import subprocess
import sys
import threading
import time

FT601_VID = "0403"
FT601_PID = "601f"
SYSFS = "/sys/bus/usb/devices"
TEXT_WRAP_US = 4096 * 1000000  # the text interface's timestamps wrap every 4096 s (CLOCK_MONOTONIC)


def read(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return ""


def find_ft601(sysfs, serial=None):
    """FT601 devices in sysfs: list of dicts (serial, bus, dev, speed, path)."""
    found = []
    for path in sorted(glob.glob(os.path.join(sysfs, "*"))):
        if read(os.path.join(path, "idVendor")) != FT601_VID or read(os.path.join(path, "idProduct")) != FT601_PID:
            continue
        s = read(os.path.join(path, "serial"))
        if serial and s != serial:
            continue
        found.append({"serial": s, "bus": int(read(os.path.join(path, "busnum")) or 0),
                      "dev": int(read(os.path.join(path, "devnum")) or 0),
                      "speed": read(os.path.join(path, "speed")), "path": path})
    return found


class Log(object):
    def __init__(self, path):
        self.f = open(path, "a") if path else None

    def __call__(self, text):
        line = "%s  %s" % (time.strftime("%Y-%m-%d %H:%M:%S"), text)
        print(line, flush=True)
        if self.f:
            self.f.write(line + "\n")
            self.f.flush()


def device_poller(sysfs, serial, path, stop, log):
    """Appends 'epoch bus dev speed' (or 'epoch absent') to devices.log on every change, and every 30 s."""
    last = None
    last_write = 0.0
    with open(path, "a") as out:
        out.write("# epoch_seconds bus device speed_Mbps (FT601 serial %s); 'absent' = not on USB\n" % serial)
        while not stop.is_set():
            devs = find_ft601(sysfs, serial)
            state = "%d %d %s" % (devs[0]["bus"], devs[0]["dev"], devs[0]["speed"]) if len(devs) == 1 else "absent"
            now = time.time()
            if state != last or now - last_write >= 30.0:
                out.write("%.6f %s\n" % (now, state))
                out.flush()
                if state != last and last is not None:
                    log("FT601 USB state changed: %s -> %s" % (last, state))
                last, last_write = state, now
            stop.wait(0.2)


def text_capture(bus, out_dir, file_mb, files, stop, log):
    """Reads /sys/kernel/debug/usb/usbmon/<bus>u; each line gets a wall-clock epoch time in front."""
    src = "/sys/kernel/debug/usb/usbmon/%du" % bus
    # Text timestamps are CLOCK_MONOTONIC microseconds modulo 4096 s.
    mono_to_real = time.time() - time.monotonic()
    seq = 0
    written = 0
    out = None
    kept = []
    with open(src, "r") as f:
        while not stop.is_set():
            line = f.readline()
            if not line:
                continue
            if out is None or written >= file_mb * 1000000:
                if out:
                    out.close()
                seq += 1
                name = os.path.join(out_dir, "usbmon-text-%06d.txt" % seq)
                out = open(name, "w")
                written = 0
                kept.append(name)
                while len(kept) > files:
                    try:
                        os.remove(kept.pop(0))
                    except OSError:
                        pass
            parts = line.split(None, 2)
            try:
                stamp = int(parts[1])
            except (IndexError, ValueError):
                continue
            now_us = int(time.monotonic() * 1e6)
            full = now_us - (now_us % TEXT_WRAP_US) + stamp
            if full - now_us > TEXT_WRAP_US // 2:
                full -= TEXT_WRAP_US
            elif now_us - full > TEXT_WRAP_US // 2:
                full += TEXT_WRAP_US
            text = "%.6f %s" % (full / 1e6 + mono_to_real, line)
            out.write(text)
            written += len(text)
    if out:
        out.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True, help="output directory (created)")
    ap.add_argument("--serial", default=None, help="FT601 serial (default: the only FT601 attached)")
    ap.add_argument("--file-mb", type=int, default=100, help="size of each ring file in MB (default 100)")
    ap.add_argument("--files", type=int, default=20, help="ring files kept (default 20: the last 2 GB)")
    ap.add_argument("--snaplen", type=int, default=96, help="bytes kept per transfer: 64 header + 32 data")
    ap.add_argument("--method", choices=["auto", "dumpcap", "tcpdump", "text"], default="auto")
    ap.add_argument("--dry-run", action="store_true", help="show what would run, capture nothing")
    ap.add_argument("--sysfs", default=SYSFS, help=argparse.SUPPRESS)  # tests
    args = ap.parse_args()

    out_dir = os.path.abspath(os.path.expanduser(args.out))
    devs = find_ft601(args.sysfs, args.serial)
    if len(devs) != 1:
        sys.exit("expected exactly one FT601 (0403:601f)%s on USB, found %d: is the Ft+ cable in?" %
                 (" with serial " + args.serial if args.serial else "", len(devs)))
    dev = devs[0]
    method = args.method
    if method == "auto":
        method = "dumpcap" if shutil.which("dumpcap") else "tcpdump" if shutil.which("tcpdump") else "text"
    pcap = os.path.join(out_dir, "usbmon.pcap")
    if method == "dumpcap":
        cmd = ["dumpcap", "-q", "-P", "-i", "usbmon%d" % dev["bus"], "-s", str(args.snaplen),
               "-b", "filesize:%d" % (args.file_mb * 1000), "-b", "files:%d" % args.files, "-w", pcap]
    elif method == "tcpdump":
        cmd = ["tcpdump", "-i", "usbmon%d" % dev["bus"], "-s", str(args.snaplen), "-U", "-Z", "root",
               "-C", str(args.file_mb), "-W", str(args.files), "-w", pcap]
    else:
        cmd = ["(text interface) /sys/kernel/debug/usb/usbmon/%du" % dev["bus"]]

    if args.dry_run:
        print("FT601 %s on bus %d device %d (%s Mb/s)" % (dev["serial"], dev["bus"], dev["dev"], dev["speed"]))
        print("method: %s" % method)
        print("would run: %s" % " ".join(cmd))
        print("into: %s (ring of %d x %d MB)" % (out_dir, args.files, args.file_mb))
        return 0
    if os.geteuid() != 0:
        sys.exit("run it with sudo (usbmon needs root): sudo python3 %s --out %s" % (sys.argv[0], args.out))

    os.makedirs(out_dir, exist_ok=True)
    # The folder and its trace/ subfolder belong to the user who ran sudo from
    # the start, so the app (run as that user) can write its USB trace there
    # (DANTAGGER_USB_TRACE=OUT/trace; lab PC 2026-12-15: a root-owned folder
    # lost the trace's stall dump).
    trace_dir = os.path.join(out_dir, "trace")
    os.makedirs(trace_dir, exist_ok=True)
    owner_uid, owner_gid = os.environ.get("SUDO_UID"), os.environ.get("SUDO_GID")
    if owner_uid and owner_gid:
        for path in (out_dir, trace_dir):
            try:
                os.chown(path, int(owner_uid), int(owner_gid))
            except OSError:
                pass
    log = Log(os.path.join(out_dir, "capture.log"))
    free = shutil.disk_usage(out_dir).free
    need = args.files * args.file_mb * 1000000
    if free < need * 1.2:
        files = max(2, int(free / 1.2 / (args.file_mb * 1000000)))
        log("only %.1f GB free: keeping %d files instead of %d" % (free / 1e9, files, args.files))
        args.files = files
        if method == "dumpcap":
            cmd[cmd.index("-b", cmd.index("-b") + 1) + 1] = "files:%d" % files
        elif method == "tcpdump":
            cmd[cmd.index("-W") + 1] = str(files)

    # usbmon: the binary interface (/dev/usbmonN) for dumpcap/tcpdump, debugfs for text.
    if not os.path.exists("/dev/usbmon0"):
        subprocess.call(["modprobe", "usbmon"])
    if method == "text" and not os.path.exists("/sys/kernel/debug/usb/usbmon"):
        subprocess.call(["mount", "-t", "debugfs", "none", "/sys/kernel/debug"])
    if method != "text" and not os.path.exists("/dev/usbmon%d" % dev["bus"]):
        log("/dev/usbmon%d missing after modprobe usbmon: falling back to the text interface" % dev["bus"])
        method = "text"
        cmd = ["(text interface) /sys/kernel/debug/usb/usbmon/%du" % dev["bus"]]
        if not os.path.exists("/sys/kernel/debug/usb/usbmon"):
            subprocess.call(["mount", "-t", "debugfs", "none", "/sys/kernel/debug"])

    meta = {"serial": dev["serial"], "bus": dev["bus"], "device_at_start": dev["dev"], "speed": dev["speed"],
            "method": method, "command": cmd, "snaplen": args.snaplen, "file_mb": args.file_mb,
            "files": args.files, "start": time.time(), "start_local": time.strftime("%Y-%m-%d %H:%M:%S"),
            "host": os.uname()[1], "kernel": os.uname()[2]}
    with open(os.path.join(out_dir, "meta.json"), "w") as f:
        json.dump(meta, f, indent=1)
    log("capturing FT601 %s: bus %d, device %d, %s Mb/s; method %s; ring of %d x %d MB in %s" %
        (dev["serial"], dev["bus"], dev["dev"], dev["speed"], method, args.files, args.file_mb, out_dir))
    log("app trace folder (writable by you): DANTAGGER_USB_TRACE=%s" % trace_dir)
    log("stream as usual; after the stall: close the app, run tdcctl stall-probe, then press Ctrl-C here")

    stop = threading.Event()
    poller = threading.Thread(target=device_poller,
                              args=(args.sysfs, dev["serial"], os.path.join(out_dir, "devices.log"), stop, log))
    poller.daemon = True
    poller.start()

    proc = None
    reader = None
    if method == "text":
        reader = threading.Thread(target=text_capture, args=(dev["bus"], out_dir, args.file_mb, args.files, stop, log))
        reader.daemon = True
        reader.start()
    else:
        tool_log = open(os.path.join(out_dir, "capture.log"), "a")
        proc = subprocess.Popen(cmd, stdout=tool_log, stderr=subprocess.STDOUT)

    interrupted = [False]

    def on_signal(signum, frame):
        interrupted[0] = True
        stop.set()

    signal.signal(signal.SIGINT, on_signal)
    signal.signal(signal.SIGTERM, on_signal)
    last_report = time.time()
    while not stop.is_set():
        if proc is not None and proc.poll() is not None:
            log("the capture tool stopped by itself (exit %s): see capture.log" % proc.returncode)
            break
        if time.time() - last_report >= 60:
            last_report = time.time()
            size = sum(os.path.getsize(p) for p in glob.glob(os.path.join(out_dir, "usbmon*")))
            log("capturing: %.0f MB on disk" % (size / 1e6))
        stop.wait(1.0)
    stop.set()
    if proc is not None and proc.poll() is None:
        proc.send_signal(signal.SIGINT)
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
    if reader is not None:
        reader.join(timeout=5)
    poller.join(timeout=2)
    meta["end"] = time.time()
    meta["end_local"] = time.strftime("%Y-%m-%d %H:%M:%S")
    meta["stopped_by"] = "Ctrl-C" if interrupted[0] else "capture tool exit"
    with open(os.path.join(out_dir, "meta.json"), "w") as f:
        json.dump(meta, f, indent=1)
    uid, gid = os.environ.get("SUDO_UID"), os.environ.get("SUDO_GID")
    if uid and gid:
        for root, dirs, names in os.walk(out_dir):
            for name in dirs + names:
                try:
                    os.chown(os.path.join(root, name), int(uid), int(gid))
                except OSError:
                    pass
        os.chown(out_dir, int(uid), int(gid))
    log("capture stopped; files in %s. Next: python3 tools/usb_capture_summary.py %s" % (out_dir, out_dir))
    return 0


if __name__ == "__main__":
    sys.exit(main())
