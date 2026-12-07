"""Pulse-width mode (TDC-GPX2 CHANNEL_COMBINE "pulse width") and PulseWidth.

The simulated signals give exact pulse widths; the simulated FPGA runs the
real backend (GPX2 configuration, decoding with the rising-edge hold).  The
C++ tests (tests/cpp) check the decoding end to end against known widths.
"""

import math

import numpy as np
import pytest

import Dantagger as TT
from Dantagger import _dantagger as core

SIGNALS = {
    1: dict(kind="periodic", rate=1_000_000, width=20_000, width_jitter=25),
    2: dict(kind="poisson", rate=200_000, width=7_500),
    3: dict(kind="poisson", rate=100_000),
    4: dict(kind="periodic", rate=500_000),
}


@pytest.fixture
def sim():
    t = TT.createSimulatedTagger(SIGNALS, speed=-1)
    yield t
    TT.freeTimeTagger(t)


def test_channels_and_refusals(sim):
    assert sim.getChannelList() == [1, 2, 3, 4]
    assert not sim.getPulseWidthMode()
    with pytest.raises(ValueError, match="pulse-width mode"):
        TT.PulseWidth(sim, 1)
    sim.setPulseWidthMode(True)
    assert sim.getPulseWidthMode() and sim.getMaxPulseWidth() == TT.DEFAULT_MAX_PULSE_WIDTH
    assert sim.getChannelList() == [1, 2, -1, -2]
    for bad in (3, 4, -3, -4):
        with pytest.raises(ValueError, match="off in pulse-width mode"):
            TT.Countrate(sim, [bad])
    # Trigger level and hysteresis belong to the input: -1 is input 1.
    sim.setTriggerLevel(-1, 0.2)
    assert sim.getTriggerLevel(1) == pytest.approx(0.2)
    # A measurement on -1 holds the mode; so does a coincidence on -2.
    h = TT.Histogram(sim, -1, 1, 1, 1000)
    with pytest.raises(TT.SettingsBusyError, match="-1 or -2"):
        sim.setPulseWidthMode(False)
    del h
    c = TT.Coincidence(sim, [2, -2], 1000)
    with pytest.raises(TT.SettingsBusyError):
        sim.setPulseWidthMode(False)
    del c
    sim.setPulseWidthMode(False)
    assert sim.getChannelList() == [1, 2, 3, 4]
    cr = TT.Countrate(sim, [3])                 # input 3 is back; it now holds the mode the other way
    with pytest.raises(TT.SettingsBusyError, match="3 or 4"):
        sim.setPulseWidthMode(True)
    del cr
    sim.setPulseWidthMode(True)
    cfg = sim.getConfiguration()
    assert '"pulse_width_mode": true' in cfg and '"-1"' in cfg
    sim.reset()
    assert not sim.getPulseWidthMode()


def test_widths_on_simulated_signals(sim):
    sim.setPulseWidthMode(True)
    sync = TT.SynchronizedMeasurements(sim)
    p = sync.getTagger()
    pw1 = TT.PulseWidth(p, 1, binwidth=1, n_bins=40_000)
    pw2 = TT.PulseWidth(p, 2, -2, binwidth=10, n_bins=2_000)
    hist = TT.Histogram(p, -1, 1, binwidth=1, n_bins=40_000)
    cr = TT.Countrate(p, [1, 2, -1, -2])
    stream = TT.TimeTagStream(p, 1_000_000, [1, -1])
    sync.startFor(int(5e9))                     # 5 ms
    assert sync.waitUntilFinished(20000)

    s1 = pw1.getStats()
    assert 4_900 <= s1["count"] <= 5_001 and s1["unpaired"] == 0 and s1["replaced"] == 0
    assert pw1.getMean() == pytest.approx(20_000, abs=2.0)          # 25 ps / sqrt(5000) = 0.35 ps
    assert pw1.getStd() == pytest.approx(25, abs=3.0)
    assert pw1.getMin() >= 20_000 - 8 * 25 and pw1.getMax() <= 20_000 + 8 * 25
    assert int(pw1.getData().sum()) == pw1.getCount()                 # every width inside the bins
    assert (pw1.getIndex()[:3] == [0, 1, 2]).all()
    # The Swabian way gives the same: Histogram(click=-1, start=1), one rising edge per 40 ns.
    d = hist.getData().astype(np.float64)
    assert d.sum() == pw1.getCount()
    assert float((d * hist.getIndex()).sum() / d.sum()) == pytest.approx(pw1.getMean(), abs=1.0)

    assert pw2.getCount() > 500 and pw2.getMean() == 7_500.0 and pw2.getStd() == 0.0
    rates = cr.getData()
    assert rates[0] == pytest.approx(rates[2], rel=0.01) and rates[1] == pytest.approx(rates[3], rel=0.02)
    buf = stream.getData()
    assert set(np.unique(buf.getChannels())) == {1, -1}
    ch = buf.getChannels()
    assert (ch[:-1:2] == 1).all() and (ch[1::2] == -1).all()           # rising, falling, rising, ...


def test_edge_delay_moves_width(sim):
    sim.setPulseWidthMode(True)
    sim.setInputDelay(-1, 300)                  # the falling edge only (Swabian: one delay per edge channel)
    assert sim.getInputDelay(-1) == 300 and sim.getInputDelay(1) == 0
    pw = TT.PulseWidth(sim, 1, binwidth=1, n_bins=40_000)
    pw.startFor(int(2e9))
    assert pw.waitUntilFinished(20000)
    assert pw.getMean() == pytest.approx(20_300, abs=3.0)


def test_falling_without_mode_warns_and_maps(sim, capsys):
    TT._falling_warned.clear()                  # the banner shows once per channel and process
    cr = TT.Countrate(sim, [-2])                # outside pulse-width mode: input 2 with a banner
    assert cr._config["channels"] == [2]
    assert "FALLING EDGES NEED PULSE-WIDTH MODE" in capsys.readouterr().err


def test_replay_has_no_mode():
    t = TT.createReplayTagger(np.array([10, 20], dtype=np.int64), np.array([1, 2], dtype=np.int8))
    try:
        with pytest.raises(ValueError, match="no pulse-width mode"):
            t.setPulseWidthMode(True)
        assert not t.getPulseWidthMode()
    finally:
        TT.freeTimeTagger(t)


def test_simulated_fpga(tmp_path):
    core.sim_fpga_unplug()
    core.sim_fpga_set(event_rate_hz=20000.0)
    try:
        t = TT.createTimeTagger(simulate="fpga", state_dir=str(tmp_path))
        # Independent Poisson edges at 20 kHz: a rising edge can wait a while for a falling one.
        TT.setPulseWidthMode(True, 2e9, tagger=t)   # max pulse width 2 ms
        assert t.getPulseWidthMode() and t.getMaxPulseWidth() == 2_000_000_000
        assert "pulse-width mode" in t.info()
        cr = TT.Countrate(t, [1, 2, -1, -2])
        cr.startFor(int(2e9))
        assert cr.waitUntilFinished(20000)
        assert all(r > 0 for r in cr.getData())
        del cr
        with pytest.raises(ValueError, match="at most 100 ms"):
            t.setPulseWidthMode(True, 1e12)
        TT.freeTimeTagger(t)
        t = TT.createTimeTagger(simulate="fpga", state_dir=str(tmp_path))
        assert not t.getPulseWidthMode()          # an automatic open applies the default configuration
        TT.freeTimeTagger(t)
    finally:
        core.sim_fpga_unplug()
