"""Several Python programs on one board through dantagger-server.

The server runs as its own process on the simulated FPGA (`dantagger-server
--simulate`: a 1 MHz laser on channel 4, detectors on 1 and 2 about 31.55 ns
later, 50 kHz on 3).  This process and a second Python process measure at
the same time: board settings are shared (trigger levels, board delays) and
announced, input delays are each program's own.
"""

import json
import os
import signal
import subprocess
import sys
import textwrap
import time
from pathlib import Path

import numpy as np
import pytest

import Dantagger as TT

ROOT = Path(__file__).resolve().parents[1]
SERVER = ROOT / "build" / "dantagger-server"

pytestmark = pytest.mark.skipif(not SERVER.exists(), reason="build/dantagger-server not built (build.py)")


@pytest.fixture
def server(tmp_path):
    sock = tmp_path / "board.sock"
    proc = subprocess.Popen([str(SERVER), "--simulate", "--socket", str(sock), "--state-dir", str(tmp_path / "state"),
                             "--quiet"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    deadline = time.time() + 20
    while not sock.exists():
        assert proc.poll() is None, proc.stdout.read().decode()
        assert time.time() < deadline, "the server did not listen"
        time.sleep(0.05)
    yield str(sock), proc
    if proc.poll() is None:
        subprocess.run([str(SERVER), "--socket", str(sock), "--stop"], timeout=20, capture_output=True)
        try:
            proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


def peak_ps(hist):
    data = np.asarray(hist.getData(), dtype=float)
    x = np.asarray(hist.getIndex(), dtype=float) + 5.0
    i = int(np.argmax(data))
    sl = slice(max(0, i - 8), i + 9)
    return float(np.sum(data[sl] * x[sl]) / np.sum(data[sl]))


# The second program: opens the same board, keeps its own input delay on
# channel 1, measures 1.5 s and reports what it saw.
OTHER = textwrap.dedent("""
    import json, sys
    import numpy as np
    import Dantagger as TT
    t = TT.createTimeTagger(server=sys.argv[1])
    out = {"setup": t._t.setup_action(), "board_delay_1": t.getDelayHardware(1)}
    t.setInputDelay(1, 2000)
    h = TT.Histogram(t, click_channel=1, start_channel=4, binwidth=10, n_bins=6000)
    c = TT.Countrate(t, [1, 2, 3, 4])
    h.startFor(int(1.5e12))
    c.startFor(int(1.5e12))
    print("measuring", flush=True)
    h.waitUntilFinished()
    c.waitUntilFinished()
    data = np.asarray(h.getData(), dtype=float)
    x = np.asarray(h.getIndex(), dtype=float) + 5.0
    i = int(np.argmax(data))
    sl = slice(max(0, i - 8), i + 9)
    out["peak"] = float(np.sum(data[sl] * x[sl]) / np.sum(data[sl]))
    out["rates"] = [float(r) for r in c.getData()]
    out["trigger_3"] = t.getTriggerLevel(3)
    out["clients"] = len(t.getServerClients())
    TT.freeTimeTagger(t)
    print(json.dumps(out), flush=True)
""")


def test_two_programs_share_the_board(server, capfd):
    sock, _ = server
    t = TT.createTimeTagger(server=sock)
    try:
        assert t._t.setup_action() == "calibrated"          # the first client sets the board up
        assert t.getSerial() == "SIMULATED-FPGA"
        t.setDelayHardware(1, 1000)                          # a board delay: every program sees it
        assert t.getDelayHardware(1) == 1000
        t.setTriggerLevel(3, -0.1)

        env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", PYTHONPATH=str(ROOT / "python"))
        other = subprocess.Popen([sys.executable, "-c", OTHER, sock], stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, text=True, env=env)
        line = other.stdout.readline()
        assert line.strip() == "measuring", line + other.stderr.read()
        assert len(t.getServerClients()) == 2

        # Measure here while the other program measures too.
        h = TT.Histogram(t, click_channel=1, start_channel=4, binwidth=10, n_bins=6000)
        h.startFor(int(0.3e12))
        h.waitUntilFinished()
        mine = peak_ps(h)
        # A board setting changed while the other program measures.
        t.setTriggerLevel(3, 0.3)

        out, err = other.communicate(timeout=60)
        assert other.returncode == 0, err
        theirs = json.loads(out.strip().splitlines()[-1])
    finally:
        TT.freeTimeTagger(t)

    assert theirs["setup"] == "skipped"                     # a set-up board is left as it is
    assert theirs["board_delay_1"] == 1000
    assert theirs["clients"] == 2
    assert mine == pytest.approx(31550 + 1000, abs=30)       # board delay
    assert theirs["peak"] == pytest.approx(31550 + 1000 + 2000, abs=30)   # board delay + its own input delay
    assert theirs["trigger_3"] == pytest.approx(0.3, abs=0.002)
    rates = theirs["rates"]
    assert rates[3] == pytest.approx(1e6, rel=0.02)          # the laser
    assert rates[0] == pytest.approx(1e5, rel=0.1)
    assert "ANOTHER PROGRAM CHANGED THE BOARD" in err        # the other program was told
    assert "trigger level 3" in err


def test_server_gone(server):
    sock, proc = server
    t = TT.createTimeTagger(server=sock)
    try:
        c = TT.Countrate(t, [1, 2, 3, 4])
        c.start()
        time.sleep(0.3)
        proc.send_signal(signal.SIGKILL)
        proc.wait()
        with pytest.raises(RuntimeError):     # DeviceError (a RuntimeError), not a hang
            c.waitUntilFinished(5000)
            t.setTriggerLevel(1, 0.1)
    finally:
        TT.freeTimeTagger(t)
