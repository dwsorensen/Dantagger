"""Dantagger: a drop-in replacement for the parts of the Swabian ``TimeTagger``
library that the SDE measurement scripts use, running on the TDC board
(TDC_Firmware: Alchitry Au V2 + FT601 + comparator board + TDC-GPX2).

    import Dantagger as TimeTagger
    tagger = TimeTagger.createTimeTagger()          # configures + calibrates on the first open after plug-in
    tagger.setTriggerLevel(1, 0.05)
    sync = TimeTagger.SynchronizedMeasurements(tagger)
    cr = TimeTagger.Countrate(sync.getTagger(), [1])
    sync.startFor(int(1e12)); sync.waitUntilFinished()
    print(cr.getData())
    TimeTagger.freeTimeTagger(tagger)

The board is shared: ``createTimeTagger()`` connects to dantagger-server (and
starts it if it is not running), which keeps the board open for the Dantagger
app and any number of scripts at once.  Each script has its own measurements,
input delays, dead times and virtual channels; trigger levels, hysteresis,
resolution, pulse-width mode and the board delays (``setDelayHardware``) are
the board's and apply to everyone.  A change another program makes while a
measurement runs is announced with a banner.

Differences from Swabian (see README.md): channels are 1-4; falling edges
(channels -1 and -2) exist in pulse-width mode (``tagger.setPulseWidthMode(True)``,
which turns inputs 3 and 4 off); otherwise negative channel numbers are mapped to
the positive channel with a warning; trigger levels must be within -0.100 .. +1.500 V; settings cannot
change while a started measurement runs; the board streams only while a
measurement runs; overflows are announced with banners that cannot be missed.
Virtual channels: ``Coincidence`` / ``Coincidences`` (channels 5-31, the time of
the last tag only).
Dantagger-only: ``setHysteresis``, ``setHighResolution``, ``setPulseWidthMode``,
``PulseWidth`` (mean and spread of pulse widths), ``createSimulatedTagger``,
``createReplayTagger``.
"""

import atexit
import enum
import json
import math
import os
import sys
import threading
import time
import weakref

import numpy as np

from . import _dantagger as _core
from ._dantagger import DeviceError, SettingsBusyError

__all__ = [
    "createTimeTagger", "createSimulatedTagger", "createReplayTagger", "freeTimeTagger", "scanTimeTagger",
    "TimeTagger", "SynchronizedMeasurements", "Countrate", "Counter", "Correlation", "Histogram", "HistogramND",
    "TimeTagStream", "TimeTagStreamBuffer", "Coincidence", "Coincidences", "CoincidenceTimestamp", "Resolution", "ChannelEdge", "CHANNEL_UNUSED", "setHysteresis",
    "setHighResolution", "setPulseWidthMode", "PulseWidth", "DeviceError", "SettingsBusyError", "setLogger", "getVersion",
]

__version__ = "0.1.0"
CHANNEL_UNUSED = -134217728
CHANNEL_UNUSED_OLD = -1   # name exists in old Swabian releases; never treated as a channel here
NUM_CHANNELS = 4
MAX_CHANNEL = 31          # virtual channels (Coincidence) are 5 .. 31
# Pulse-width mode: the falling edges of inputs 1 and 2 (channels -1, -2) are
# timed by the GPX2 channels of inputs 3 and 4, which the core numbers 3 and 4.
_FALLING_SLOT = {-1: 3, -2: 4}
_SLOT_NAME = {3: -1, 4: -2}
DEFAULT_MAX_PULSE_WIDTH = 1_000_000_000   # ps (1 ms)

# Swabian logger constants (setLogger is accepted; Dantagger prints its own warnings).
LOGGER_ERROR, LOGGER_WARNING, LOGGER_INFO = 40, 30, 10
# Swabian test-signal / level names some scripts import.
UNKNOWN, LOW, HIGH = 0, 1, 2


class Resolution(enum.IntEnum):
    """Accepted for compatibility; Dantagger's resolution is set with
    ``tagger.setHighResolution(1|2|4)`` (TDC-GPX2 HIGH_RESOLUTION)."""
    Standard = 0
    HighResA = 1
    HighResB = 2
    HighResC = 3


class ChannelEdge(enum.IntFlag):
    All = 0
    Rising = 1
    Falling = 2
    HighResAll = 4
    HighResRising = 8
    HighResFalling = 16
    StandardAll = 32
    StandardRising = 64
    StandardFalling = 128


class CoincidenceTimestamp(enum.IntEnum):
    """Time of a coincidence tag (Swabian values).  Dantagger implements Last
    (the default): the time of the tag that completes the coincidence."""
    Last = 0
    Average = 1
    First = 2
    ListedFirst = 3


CoincidenceTimestamp_Last = CoincidenceTimestamp.Last
CoincidenceTimestamp_Average = CoincidenceTimestamp.Average
CoincidenceTimestamp_First = CoincidenceTimestamp.First
CoincidenceTimestamp_ListedFirst = CoincidenceTimestamp.ListedFirst


class TagType(enum.IntEnum):
    TimeTag = 0
    Error = 1
    OverflowBegin = 2
    OverflowEnd = 3
    MissedEvents = 4


def getVersion():
    return f"Dantagger {__version__}"


_logger = None


def setLogger(callback):
    """Accepted for compatibility. Dantagger's warnings also go to `callback(level, message)` if given."""
    global _logger
    _logger = callback


# ---------------------------------------------------------------------------
# Warnings that cannot be missed
# ---------------------------------------------------------------------------
_print_lock = threading.Lock()


def _banner(title, text, char="#"):
    width = 100
    color = sys.stderr.isatty()
    red, reset = ("\033[1;31m", "\033[0m") if color else ("", "")
    lines = [char * width, f"{char*3}  {title}  ".ljust(width - 3) + char * 3]
    words, line = text.split(), ""
    for w in words:
        if len(line) + len(w) + 1 > width - 10:
            lines.append(f"{char*3}  {line}".ljust(width - 3) + char * 3)
            line = w
        else:
            line = f"{line} {w}" if line else w
    if line:
        lines.append(f"{char*3}  {line}".ljust(width - 3) + char * 3)
    lines.append(char * width)
    with _print_lock:
        sys.stderr.write(red + "\n".join(lines) + reset + "\n")
        sys.stderr.flush()
    if _logger is not None:
        try:
            _logger(LOGGER_WARNING, f"{title}: {text}")
        except Exception:
            pass


def _note(text):
    with _print_lock:
        sys.stderr.write(f"[Dantagger] {text}\n")
        sys.stderr.flush()


_TITLES = {
    "overflow": "DANTAGGER OVERFLOW !!! EVENTS LOST !!! DANTAGGER OVERFLOW !!! EVENTS LOST",
    "saturation": "DANTAGGER: TDC CHIP READOUT LIMIT !!! EVENTS PROBABLY LOST INSIDE THE GPX2",
    "device": "DANTAGGER DEVICE FAILURE",
    "stream_full": "DANTAGGER: TimeTagStream BUFFER FULL, TAGS DISCARDED",
    "late": "DANTAGGER: TAGS ARRIVED LATE, THEIR TIMES WERE MOVED",
    "shared": "DANTAGGER: ANOTHER PROGRAM CHANGED THE BOARD DURING A MEASUREMENT",
}

_open_taggers = weakref.WeakSet()


def _pump(tagger):
    try:
        items = tagger._t.take_warnings()
    except Exception:
        return
    for kind, text in items:
        if kind in _TITLES:
            _banner(_TITLES[kind], text, "!" if kind in ("overflow", "saturation", "device", "late", "shared") else "#")
        else:
            _note(text)


def _pump_all():
    for t in list(_open_taggers):
        _pump(t)


def _pump_thread():
    while True:
        time.sleep(0.25)
        try:
            _pump_all()
        except Exception:
            pass


threading.Thread(target=_pump_thread, name="dantagger-warnings", daemon=True).start()


def _summary(tagger):
    t = tagger._t
    dropped = t.dropped_total()
    sat = t.warning_count("saturation")
    if dropped or sat:
        parts = []
        if dropped:
            parts.append(f"{dropped} EVENTS WERE LOST IN {t.overflow_intervals()} FPGA OVERFLOW INTERVAL(S)")
        if sat:
            parts.append(f"{sat} TDC-CHIP READOUT-LIMIT WARNING(S)")
        _banner("DANTAGGER SESSION SUMMARY: DATA WAS LOST",
                "; ".join(parts) + ". Count rates and histograms from the affected intervals are incomplete. "
                "See the OVERFLOW banners above for the times.", "!")


@atexit.register
def _close_all():
    for t in list(_open_taggers):
        try:
            freeTimeTagger(t)
        except Exception:
            pass


# ---------------------------------------------------------------------------
# Argument helpers
# ---------------------------------------------------------------------------
def _ps(value, what="time"):
    """Swabian takes integer picoseconds; scripts often pass floats (t*1e12)."""
    try:
        v = float(value)
    except (TypeError, ValueError):
        raise TypeError(f"{what} must be a number of picoseconds, not {value!r}") from None
    if not math.isfinite(v):
        raise ValueError(f"{what} must be finite")
    return int(round(v))


def _int(value, what):
    try:
        v = float(value)
    except (TypeError, ValueError):
        raise TypeError(f"{what} must be a number, not {value!r}") from None
    if not math.isfinite(v) or v != round(v):
        raise ValueError(f"{what} must be an integer, not {value!r}")
    return int(v)


_falling_warned = {}


def _pulse_width_mode(tagger):
    return tagger is not None and bool(tagger._t.pulse_width())


def _channel(ch, what="channel", tagger=None):
    """The core channel of a Swabian channel number: inputs 1..4, plus the
    virtual channels (5..31) that exist on `tagger`.  In pulse-width mode
    -1 and -2 (the falling edges of inputs 1 and 2) are core channels 3 and 4,
    and inputs 3 and 4 do not exist.  Otherwise negative (falling-edge)
    channels map to the positive channel with a warning."""
    c = _int(ch, what)
    if c == CHANNEL_UNUSED:
        raise ValueError(f"{what}: CHANNEL_UNUSED is not a channel here")
    if NUM_CHANNELS < c <= MAX_CHANNEL and tagger is not None and tagger._t.has_channel(c):
        return c
    if c < -NUM_CHANNELS:
        raise ValueError(f"{what} {ch}: a virtual channel has no falling edge")
    if _pulse_width_mode(tagger):
        if c in _FALLING_SLOT:
            return _FALLING_SLOT[c]
        if abs(c) in (3, 4):
            raise ValueError(f"{what} {ch}: input {abs(c)} is off in pulse-width mode (its GPX2 channel times the "
                             f"falling edges of input {abs(c) - 2}, channel {-(abs(c) - 2)}); "
                             "tagger.setPulseWidthMode(False) turns it back on")
    if c < 0:
        now = time.monotonic()
        last = _falling_warned.get(c)
        if last is None:
            _banner(f"FALLING EDGES NEED PULSE-WIDTH MODE, SETTING CHANNEL {-c}",
                    f"{what} {c} asks for the falling edge of input {-c}. Outside pulse-width mode the TDC board "
                    f"time-tags one edge per input, so Dantagger uses channel {-c} (its normal edge) instead. "
                    f"tagger.setPulseWidthMode(True) times both edges of inputs 1 and 2 (channels -1 and -2; "
                    f"inputs 3 and 4 are then off). Note: input 3 is wired inverted on the board, so channel 3 is "
                    f"the opposite edge of input 3.", "!")
            _falling_warned[c] = now
        elif now - last > 30:
            _note(f"FALLING EDGES NEED PULSE-WIDTH MODE: channel {c} used as channel {-c}")
            _falling_warned[c] = now
        c = -c
    if NUM_CHANNELS < c <= MAX_CHANNEL:
        raise ValueError(f"{what} {ch} is not a virtual channel that exists (anymore): the TDC board has channels "
                         f"1-{NUM_CHANNELS}, and virtual channels exist while their Coincidence object does")
    if not 1 <= c <= NUM_CHANNELS:
        raise ValueError(f"{what} {ch} does not exist: the TDC board has channels 1-{NUM_CHANNELS}")
    return c


def _channels(chs, what="channel", tagger=None):
    if isinstance(chs, (int, np.integer)):
        chs = [chs]
    return [_channel(c, what, tagger) for c in chs]


def _input(ch, what="channel"):
    """The comparator input (1..4) of a channel: trigger level and hysteresis
    belong to the input, so -1 is input 1 (both edges use one comparator)."""
    c = _int(ch, what)
    if c == CHANNEL_UNUSED or not 1 <= abs(c) <= NUM_CHANNELS:
        raise ValueError(f"{what} {ch} is not an input: the TDC board has inputs 1-{NUM_CHANNELS}")
    return abs(c)


def _channel_name(tagger, slot):
    """The Swabian channel number of a core channel (3 -> -1, 4 -> -2 in pulse-width mode)."""
    return _SLOT_NAME.get(slot, slot) if _pulse_width_mode(tagger) else slot


# ---------------------------------------------------------------------------
# The time tagger
# ---------------------------------------------------------------------------
class TimeTagger:
    """The board. Create with createTimeTagger() (or the simulated/replay factories)."""

    def __init__(self, core):
        self._t = core
        self._sw_delay = {c: 0 for c in range(1, NUM_CHANNELS + 1)}
        self._hw_delay = {c: 0 for c in range(1, NUM_CHANNELS + 1)}
        self._users = weakref.WeakSet()   # measurements and virtual channels (their core channels in ._slots)
        _open_taggers.add(self)

    # -- input settings ------------------------------------------------------
    def setTriggerLevel(self, channel, voltage):
        """Comparator threshold in volts; must be within -0.100 .. +1.500 V (board safety window).
        A falling-edge channel (-1) names its input (1): both edges use the input's comparator."""
        self._t.set_trigger_level(_input(channel), float(voltage))

    def getTriggerLevel(self, channel):
        return self._t.trigger_level(_input(channel))

    def setDeadtime(self, channel, deadtime):
        """Software dead time in ps (the GPX2 itself cannot resolve pulses closer than 20 ns).
        Returns the effective dead time."""
        return int(self._t.set_deadtime(_channel(channel, "channel", self), _ps(deadtime, "deadtime")))

    def getDeadtime(self, channel):
        return int(self._t.deadtime(_channel(channel, "channel", self)))

    def _apply_delay(self, c):
        hw = 0 if self._t.has_board_delays() else self._hw_delay[c]
        self._t.set_delay(c, self._sw_delay[c] + hw)

    def setInputDelay(self, channel, delay):
        """Input delay in ps (applied in software, exactly; any sign), for this script only.  In
        pulse-width mode each edge (1 and -1) has its own delay, as in the Swabian library.
        On the shared board a board delay (setDelayHardware) comes on top of it."""
        c = _channel(channel, "channel", self)
        self._sw_delay[c] = _ps(delay, "delay")
        if not self._t.has_board_delays():
            self._hw_delay[c] = 0
        self._apply_delay(c)

    def getInputDelay(self, channel):
        c = _channel(channel, "channel", self)
        return self._sw_delay[c] + (0 if self._t.has_board_delays() else self._hw_delay[c])

    def setDelaySoftware(self, channel, delay):
        c = _channel(channel, "channel", self)
        self._sw_delay[c] = _ps(delay, "delay")
        self._apply_delay(c)

    def getDelaySoftware(self, channel):
        return self._sw_delay[_channel(channel, "channel", self)]

    def setDelayHardware(self, channel, delay):
        """Board delay in ps: on the shared board (createTimeTagger) dantagger-server adds it to every
        tag of the channel, for EVERY program using the board (the FPGA has no delay line; nothing
        changes in the firmware).  Simulated and replay taggers add it to this tagger's software delay."""
        c = _channel(channel, "channel", self)
        d = _ps(delay, "delay")
        if self._t.has_board_delays():
            self._t.set_board_delay(c, d)
        else:
            self._hw_delay[c] = d
            self._apply_delay(c)

    def getDelayHardware(self, channel):
        c = _channel(channel, "channel", self)
        return int(self._t.board_delay(c)) if self._t.has_board_delays() else self._hw_delay[c]

    # -- Dantagger-only ------------------------------------------------------
    def setHysteresis(self, channel, value):
        """Comparator hysteresis setting (TLV3901 HYS resistance) in ohms. LOWER resistance = MORE hysteresis
        (~0 ohm: 47 mV, 800 ohm: 17 mV, >= 4 kohm: 1 mV). Values outside 75 .. 5075 ohm are clamped.
        Returns the applied resistance."""
        v = float(value)
        applied = self._t.set_hysteresis(_input(channel), v)
        if abs(applied - v) > 25:
            _note(f"hysteresis {v:g} ohm on input {_input(channel)} applied as {applied:.0f} ohm "
                  f"(hardware range 75 .. 5075 ohm, 256 steps)")
        return applied

    def getHysteresis(self, channel):
        return self._t.hysteresis(_input(channel))

    def setHighResolution(self, factor):
        """TDC-GPX2 HIGH_RESOLUTION: 1 = off (default, ~20 ps rms, 20 ns pulse spacing), 2 = 2x (~15 ps rms,
        50 ns), 4 = 4x (~10 ps rms, 100 ns). Reconfigures the chip (no recalibration)."""
        self._t.set_resolution(_int(factor, "resolution factor"))

    def getHighResolution(self):
        return self._t.resolution()

    def setPulseWidthMode(self, enabled, max_pulse_width=DEFAULT_MAX_PULSE_WIDTH):
        """TDC-GPX2 pulse-width mode (CHANNEL_COMBINE "pulse width"): inputs 1 and 2 are timed on both
        edges, rising as channels 1 and 2 and falling as channels -1 and -2 (Swabian's falling-edge
        numbers); inputs 3 and 4 are off (their GPX2 channels time the falling edges).  Reconfigures the
        chip (no recalibration).  ``PulseWidth(tagger, 1)`` then gives the mean and spread of the widths.

        The GPX2 reads a rising edge out only together with its falling edge, so a rising-edge tag can
        reach the PC one pulse width late; Dantagger waits ``max_pulse_width`` ps (default 1 ms) for such
        tags before it hands tags to measurements.  Pulses longer than that are flagged with a warning
        (their tags were moved).  Change the mode before creating measurements: it cannot change while
        a measurement or virtual channel uses channels 3, 4, -1 or -2."""
        on = bool(enabled)
        if on != self._t.pulse_width():
            users = [m for m in list(self._users) if getattr(m, "_slots", set()) & {3, 4}]
            if users:
                names = ", ".join(sorted({type(m).__name__ for m in users}))
                raise SettingsBusyError(
                    f"cannot {'enable' if on else 'disable'} pulse-width mode while measurements use channel "
                    f"{'3 or 4' if on else '-1 or -2'} ({names}): their channel would change meaning. Delete them "
                    "(or create them after setPulseWidthMode)")
        self._t.set_pulse_width(on, _ps(max_pulse_width, "max_pulse_width"))

    def getPulseWidthMode(self):
        return bool(self._t.pulse_width())

    def getMaxPulseWidth(self):
        return int(self._t.max_pulse_width())

    def reset(self):
        """Every setting back to its default (trigger 0.010 V, hysteresis 1000 ohm, no delay/deadtime, standard
        resolution, pulse-width mode off)."""
        self._t.reset()
        for c in self._sw_delay:
            self._sw_delay[c] = self._hw_delay[c] = 0

    # -- information ------------------------------------------------------------
    def getSerial(self):
        return self._t.serial()

    def getModel(self):
        return self._t.model()

    def getChannelList(self, *args, **kwargs):
        if self.getPulseWidthMode():
            return [1, 2, -1, -2]
        return list(range(1, NUM_CHANNELS + 1))

    def info(self):
        return self._t.info()

    def getConfiguration(self):
        return json.dumps({
            "serial": self.getSerial(), "model": self.getModel(),
            "channels": {c: {"trigger_level": self._t.trigger_level(abs(c)), "hysteresis_ohm": self._t.hysteresis(abs(c)),
                             "deadtime": self.getDeadtime(c), "delay": self.getInputDelay(c),
                             "board_delay": self.getDelayHardware(c)}
                         for c in self.getChannelList()},
            "shared_by": self._t.server_socket(),
            "high_resolution": self._t.resolution(),
            "pulse_width_mode": self.getPulseWidthMode(),
            "max_pulse_width": self.getMaxPulseWidth(),
        })

    def getServerClients(self):
        """Dantagger: the programs connected to dantagger-server (dicts: id, name, pid, measuring, me);
        [] for a tagger that does not use the server."""
        return list(self._t.server_clients())

    def getOverflows(self):
        """Dantagger: events lost in FPGA overflows since the board was opened."""
        return int(self._t.dropped_total())

    def __repr__(self):
        return f"<Dantagger.TimeTagger {self.getSerial()}>"


def _resolve_simulate(simulate):
    if simulate is None:
        simulate = os.environ.get("DANTAGGER_SIMULATE", "").strip().lower() or False
    if simulate in (False, "0", "no", "false", ""):
        return None
    if simulate in (True, "1", "yes", "true", "sim", "signals"):
        return "signals"
    if simulate == "fpga":
        return "fpga"
    raise ValueError(f"unknown simulate mode {simulate!r} (use True/'signals' or 'fpga')")


def _frame():
    env = os.environ.get("DANTAGGER_FRAME")
    if env:
        a, b = (int(x) for x in env.split(","))
        return a, b
    return 0, 0   # the frame policy of the loaded firmware release


def createTimeTagger(serial="", resolution=Resolution.Standard, *, simulate=None, recalibrate=False,
                     frame=None, state_dir="", server=None, direct=None):
    """Opens the TDC board through dantagger-server, which keeps it open and
    shares it with the Dantagger app and other scripts (started here if it is
    not running; its log: ~/.local/state/dantagger/server.log).  The first open
    after the board is plugged in configures the TDC-GPX2 and calibrates the
    LVDS link (~1-2 s); later opens find it configured and calibrated and skip
    that.  While other programs use the board, a board that is set up is left
    exactly as it is (their resolution / pulse-width mode stay).  Opening
    changes no comparator setting: trigger levels and hysteresis are read back
    from the board (``reset()`` applies the defaults, 0.010 V and 1000 ohm).

    server: the server's socket (default: env DANTAGGER_SERVER, else
    $XDG_RUNTIME_DIR/dantagger/board.sock).
    direct: True opens the board in this process without the server (nobody
    else can use it meanwhile; also env DANTAGGER_DIRECT=1).

    simulate: None (env DANTAGGER_SIMULATE), True/'signals' (synthetic signals,
    no hardware) or 'fpga' (the protocol-level simulated FPGA).
    recalibrate: force the configure + calibrate step (also env DANTAGGER_RECALIBRATE=1).
    frame: (reference-index bits, stop bits) of the GPX2 LVDS frame; default: the
    firmware release's policy (releases 2 and 3: DDR, 24 + 18 bits at 250 MHz;
    release 1: 24 + 20 bits).  Also env DANTAGGER_FRAME=REF,STOP.
    Release 3 sends compact 4-byte records whenever the frame allows them (12 to
    24 reference-index bits, at most 18 stop bits): about twice the events over
    USB.  Env DANTAGGER_COMPACT=0 turns them off, =1 requires them.
    """
    mode = _resolve_simulate(simulate)
    if mode == "signals":
        return createSimulatedTagger()
    if int(resolution) != Resolution.Standard:
        _note("Swabian Resolution modes do not apply to the TDC board; using standard resolution. "
              "Use tagger.setHighResolution(2) or (4) for the GPX2 high-resolution modes.")
    for other in list(_open_taggers):
        if not other._t.closed() and other._t.setup_action() != "none":
            raise RuntimeError(f"the TDC board {other.getSerial()} is already open in this process; "
                               "call freeTimeTagger() on it first")
    recalibrate = recalibrate or os.environ.get("DANTAGGER_RECALIBRATE", "") == "1"
    if direct is None:
        direct = os.environ.get("DANTAGGER_DIRECT", "") == "1"
    ref_bits, stop_bits = frame or _frame()
    script = os.path.basename(sys.argv[0]) if sys.argv and sys.argv[0] else "interactive"
    core = _core.open_tdc(serial=str(serial or ""), simulate_fpga=(mode == "fpga"), recalibrate=recalibrate,
                          ref_bits=ref_bits, stop_bits=stop_bits, state_dir=state_dir, direct=bool(direct),
                          socket=str(server or ""), client_name=f"Python {script}")
    tagger = TimeTagger(core)
    via = f" (shared through dantagger-server, {core.server_socket()})" if core.shared() and mode != "fpga" else ""
    _note(f"TDC board {core.serial()}{via}: {core.setup_message()}")
    return tagger


DEFAULT_SIM_SIGNALS = {
    1: dict(kind="detector", ref=4, efficiency=0.02, delay=31_550, jitter=20, dark_rate=200),
    2: dict(kind="detector", ref=4, efficiency=0.02, delay=31_750, jitter=20, dark_rate=200),
    3: dict(kind="poisson", rate=50_000),
    4: dict(kind="periodic", rate=1_000_000, jitter=2),
}


def createSimulatedTagger(signals=None, speed=1.0, seed=1):
    """A tagger with synthetic signals and no hardware (Dantagger only).

    signals: {channel: dict(kind=..., ...)} with kind 'poisson' (rate Hz),
    'periodic' (rate Hz, jitter ps, phase ps), 'detector' (ref channel,
    efficiency, delay ps, jitter ps, dark_rate Hz) or 'none'; every kind takes
    amplitude (V, default 1.0): no tags while the trigger level is above it,
    and width / width_jitter (ps, default 5000 / 0): the pulse width, seen on
    the falling-edge channels -1, -2 in pulse-width mode.
    speed: tag time per wall time (1 = real time, <= 0 = as fast as possible).
    """
    sig = dict(DEFAULT_SIM_SIGNALS if signals is None else {})
    if signals is not None:
        sig.update({int(k): v for k, v in signals.items()})
    lst = [dict(sig.get(c, {"kind": "none"})) for c in range(1, NUM_CHANNELS + 1)]
    return TimeTagger(_core.open_sim(lst, float(speed), int(seed)))


def createReplayTagger(times, channels, speed=-1.0):
    """A tagger that replays the given tags (time-ordered ps, channels 1-4) from time 0 (Dantagger only;
    used by the conformance tests).  The tags stay in memory; nothing is written anywhere."""
    times = np.ascontiguousarray(times, dtype=np.int64)
    channels = np.ascontiguousarray(channels, dtype=np.int8)
    return TimeTagger(_core.open_replay(times, channels, float(speed)))


def freeTimeTagger(tagger):
    """Stops streaming, switches the LVDS clock off and releases the board.
    The board stays configured and calibrated for the next script."""
    if isinstance(tagger, _SyncProxy):
        tagger = tagger._sync._tagger
    if not isinstance(tagger, TimeTagger):
        raise TypeError("freeTimeTagger expects a Dantagger TimeTagger")
    if tagger._t.closed():
        return True
    tagger._t.close()
    _pump(tagger)
    _summary(tagger)
    _open_taggers.discard(tagger)
    return True


def scanTimeTagger():
    """Serial numbers of the attached TDC boards (FT601 devices)."""
    try:
        return tuple(_core.list_devices())
    except Exception:
        return ()


def _current_tagger(tagger):
    if tagger is not None:
        return tagger
    open_ = [t for t in _open_taggers if not t._t.closed()]
    if len(open_) != 1:
        raise RuntimeError("pass the tagger: there is not exactly one open Dantagger tagger")
    return open_[0]


def setHysteresis(channel, value, tagger=None):
    """Dantagger.setHysteresis(channel, ohms): comparator hysteresis of the open board (see TimeTagger.setHysteresis)."""
    return _current_tagger(tagger).setHysteresis(channel, value)


def setHighResolution(factor, tagger=None):
    """Dantagger.setHighResolution(1|2|4): TDC-GPX2 HIGH_RESOLUTION mode of the open board."""
    return _current_tagger(tagger).setHighResolution(factor)


def setPulseWidthMode(enabled, max_pulse_width=DEFAULT_MAX_PULSE_WIDTH, tagger=None):
    """Dantagger.setPulseWidthMode(True): TDC-GPX2 pulse-width mode of the open board (see
    TimeTagger.setPulseWidthMode)."""
    return _current_tagger(tagger).setPulseWidthMode(enabled, max_pulse_width)


# ---------------------------------------------------------------------------
# Synchronized measurements
# ---------------------------------------------------------------------------
class _SyncProxy:
    """What SynchronizedMeasurements.getTagger() returns: pass it to measurement
    constructors; tagger methods are forwarded to the real tagger."""

    def __init__(self, sync):
        self._sync = sync

    def __getattr__(self, name):
        return getattr(self._sync._tagger, name)

    def __repr__(self):
        return f"<Dantagger synchronized proxy of {self._sync._tagger!r}>"


def _tagger_of(tagger):
    if isinstance(tagger, _SyncProxy):
        return tagger._sync._tagger, tagger._sync
    if isinstance(tagger, TimeTagger):
        return tagger, None
    raise TypeError("expected a Dantagger TimeTagger (or SynchronizedMeasurements.getTagger())")


def _real(tagger):
    return _tagger_of(tagger)[0]


def _wait(fn, timeout):
    """fn(slice_ms) -> bool; waits in slices so Ctrl+C works and warnings print."""
    timeout = -1 if timeout is None else float(timeout)
    deadline = None if timeout < 0 else time.monotonic() + timeout / 1000.0
    while True:
        if deadline is None:
            slice_ms = 50
        else:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return bool(fn(0))
            slice_ms = max(0, min(50, int(remaining * 1000)))
        if fn(slice_ms):
            return True


class SynchronizedMeasurements:
    def __init__(self, tagger):
        self._tagger, sync = _tagger_of(tagger)
        if sync is not None:
            raise TypeError("SynchronizedMeasurements needs the TimeTagger itself, not a proxy")
        self._members = []   # weak references to measurements

    def getTagger(self):
        return _SyncProxy(self)

    def _handles(self):
        alive = []
        for r in self._members:
            m = r()
            if m is not None and m._h is not None:
                alive.append(m)
        self._members = [weakref.ref(m) for m in alive]
        return [m._h for m in alive]

    def registerMeasurement(self, measurement):
        if all(r() is not measurement for r in self._members):
            self._members.append(weakref.ref(measurement))

    def unregisterMeasurement(self, measurement):
        self._members = [r for r in self._members if r() is not measurement and r() is not None]

    def start(self):
        hs = self._handles()
        if hs:
            _core.group_start(hs, -1, False)

    def startFor(self, capture_duration, clear=True):
        d = _ps(capture_duration, "capture_duration")
        if d < 0:
            raise ValueError("capture_duration must be >= 0")
        hs = self._handles()
        if hs:
            _core.group_start(hs, d, bool(clear))

    def stop(self):
        hs = self._handles()
        if hs:
            _core.group_stop(hs)

    def clear(self):
        hs = self._handles()
        if hs:
            _core.group_clear(hs)

    def isRunning(self):
        hs = self._handles()
        return bool(hs) and _core.group_running(hs)

    def waitUntilFinished(self, timeout=-1):
        hs = self._handles()
        if not hs:
            return True
        return _wait(lambda ms: _core.group_wait(hs, ms), timeout)


# ---------------------------------------------------------------------------
# Measurements
# ---------------------------------------------------------------------------
class _Measurement:
    _kind = "Measurement"

    def _init(self, tagger, make, slots=()):
        real, sync = _tagger_of(tagger)
        if real._t.closed():
            raise RuntimeError("the time tagger has been freed")
        self._tagger = real
        self._slots = set(slots)
        self._h = make(real._t, sync is None)   # Swabian: measurements start at creation unless synchronized
        real._users.add(self)
        if sync is not None:
            sync.registerMeasurement(self)

    def start(self):
        self._h.start()

    def startFor(self, capture_duration, clear=True):
        d = _ps(capture_duration, "capture_duration")
        if d < 0:
            raise ValueError("capture_duration must be >= 0")
        self._h.start_for(d, bool(clear))

    def stop(self):
        self._h.stop()

    def clear(self):
        self._h.clear()

    def abort(self):
        self._h.stop()
        self._h.clear()

    def isRunning(self):
        return self._h.is_running()

    def waitUntilFinished(self, timeout=-1):
        return _wait(self._h.wait, timeout)

    def getCaptureDuration(self):
        return int(self._h.capture_duration())

    def getConfiguration(self):
        return json.dumps({"name": self._kind, **getattr(self, "_config", {})})

    def __del__(self):
        h = getattr(self, "_h", None)
        if h is not None:
            try:
                h.detach()
            except Exception:
                pass


class Countrate(_Measurement):
    """Average count rate per channel over the capture duration."""
    _kind = "Countrate"

    def __init__(self, tagger, channels):
        chs = _channels(channels, "channel", _real(tagger))
        self._config = {"channels": chs}
        self._init(tagger, lambda t, auto: _core.Countrate(t, chs, auto), chs)

    def getData(self):
        return self._h.data()

    def getCountsTotal(self):
        return self._h.counts_total()


class Counter(_Measurement):
    """Time trace of counts per channel in bins of `binwidth` (ps), n_values bins kept."""
    _kind = "Counter"

    def __init__(self, tagger, channels, binwidth=1000000000, n_values=1):
        chs = _channels(channels, "channel", _real(tagger))
        bw, n = _ps(binwidth, "binwidth"), _int(n_values, "n_values")
        self._config = {"channels": chs, "binwidth": bw, "n_values": n}
        self._init(tagger, lambda t, auto: _core.Counter(t, chs, bw, n, auto), chs)

    def getData(self, rolling=True):
        return self._h.data(bool(rolling))

    def getDataNormalized(self, rolling=True):
        return self._h.data_normalized(bool(rolling))

    def getIndex(self):
        return self._h.index()

    def getDataTotalCounts(self):
        return self._h.total_counts()


class Correlation(_Measurement):
    """Histogram of t(channel_1) - t(channel_2), both signs; bins are [index, index + binwidth)."""
    _kind = "Correlation"

    def __init__(self, tagger, channel_1, channel_2=CHANNEL_UNUSED, binwidth=1000, n_bins=1000):
        real = _real(tagger)
        c1 = _channel(channel_1, "channel_1", real)
        c2 = c1 if _int(channel_2, "channel_2") == CHANNEL_UNUSED else _channel(channel_2, "channel_2", real)
        bw, n = _ps(binwidth, "binwidth"), _int(n_bins, "n_bins")
        self._config = {"channel_1": c1, "channel_2": c2, "binwidth": bw, "n_bins": n}
        self._init(tagger, lambda t, auto: _core.Correlation(t, c1, c2, bw, n, auto), (c1, c2))

    def getData(self):
        return self._h.data()

    def getDataNormalized(self):
        return self._h.data_normalized()

    def getIndex(self):
        return self._h.index()


class Histogram(_Measurement):
    """Multiple-start multiple-stop histogram of t(click) - t(start) in [0, n_bins*binwidth)."""
    _kind = "Histogram"

    def __init__(self, tagger, click_channel, start_channel=CHANNEL_UNUSED, binwidth=1000, n_bins=1000):
        real = _real(tagger)
        click = _channel(click_channel, "click_channel", real)
        start = click if _int(start_channel, "start_channel") == CHANNEL_UNUSED else _channel(start_channel, "start_channel", real)
        bw, n = _ps(binwidth, "binwidth"), _int(n_bins, "n_bins")
        self._config = {"click_channel": click, "start_channel": start, "binwidth": bw, "n_bins": n}
        self._init(tagger, lambda t, auto: _core.Histogram(t, click, start, bw, n, auto), (click, start))

    def getData(self):
        return self._h.data()

    def getIndex(self):
        return self._h.index()


class HistogramND(_Measurement):
    """Single-start, first-stop-per-axis N-dimensional histogram; getData() is flat, row-major."""
    _kind = "HistogramND"

    def __init__(self, tagger, start_channel, stop_channels, binwidths, n_bins):
        real = _real(tagger)
        start = _channel(start_channel, "start_channel", real)
        stops = _channels(stop_channels, "stop_channels", real)
        bws = [_ps(b, "binwidths") for b in (binwidths if np.ndim(binwidths) else [binwidths])]
        ns = [_int(n, "n_bins") for n in (n_bins if np.ndim(n_bins) else [n_bins])]
        self._config = {"start_channel": start, "stop_channels": stops, "binwidths": bws, "n_bins": ns}
        self._init(tagger, lambda t, auto: _core.HistogramND(t, start, stops, bws, ns, auto), [start, *stops])

    def getData(self):
        return self._h.data()

    def getIndex(self, dim=0):
        return self._h.index(_int(dim, "dim"))


class TimeTagStreamBuffer:
    """What TimeTagStream.getData() returns (all arrays copies, in memory only)."""

    def __init__(self, buf, tagger=None):
        self._timestamps = buf.timestamps()
        self._channels = buf.channels()
        if _pulse_width_mode(tagger) and self._channels.size:   # core 3, 4 -> -1, -2 (falling edges of 1, 2)
            for slot, name in _SLOT_NAME.items():
                self._channels[self._channels == slot] = name
        self._types = buf.types()
        self._missed = buf.missed()
        self.size = int(buf.size())
        self.hasOverflows = bool(buf.has_overflows)
        self.tStart = int(buf.t_start)
        self.tGetData = int(buf.t_get_data)

    def getTimestamps(self):
        return self._timestamps

    def getChannels(self):
        return self._channels

    def getEventTypes(self):
        return self._types

    def getMissedEvents(self):
        return self._missed

    def getOverflows(self):
        return (self._types != 0).astype(np.uint8)


class TimeTagStream(_Measurement):
    """In-memory copy of the tags of `channels` (at most n_max_events between getData() calls)."""
    _kind = "TimeTagStream"

    def __init__(self, tagger, n_max_events, channels):
        n = _int(n_max_events, "n_max_events")
        chs = _channels(channels, "channel", _real(tagger))
        self._config = {"n_max_events": n, "channels": chs}
        self._init(tagger, lambda t, auto: _core.TimeTagStream(t, n, chs, auto), chs)

    def getData(self):
        buf = self._h.take()
        if buf.lost:
            _banner(_TITLES["stream_full"],
                    f"{buf.lost} tags were discarded because more than n_max_events="
                    f"{self._config['n_max_events']} arrived between getData() calls.")
        return TimeTagStreamBuffer(buf, self._tagger)

    def getCounts(self):
        return int(self._h.counts())


class PulseWidth(_Measurement):
    """Pulse widths (Dantagger only, not a Swabian class): start-stop pairs of a
    rising and a falling channel.  Made for pulse-width mode::

        tagger.setPulseWidthMode(True)
        pw = PulseWidth(tagger, 1, binwidth=10, n_bins=10000)   # widths of input-1 pulses, up to 100 ns
        pw.startFor(int(1e12)); pw.waitUntilFinished()
        print(pw.getMean(), pw.getStd(), pw.getCount())

    falling_channel defaults to -rising_channel (pulse-width mode).  Any other
    pair works too, e.g. ``PulseWidth(tagger, 1, 3)`` with one signal split
    into inputs 1 and 3 (input 3 is wired inverted on the board).

    Each falling tag pairs with the rising tag waiting before it; a second
    rising tag replaces a waiting one (getStats()["replaced"]), and a falling
    tag with none waiting is unpaired.  getData() is a histogram of the widths
    in bins [k*binwidth, (k+1)*binwidth); getMean() / getStd() (sample
    standard deviation) / getMin() / getMax() cover every pair, also those
    beyond the bins, exactly (no binning)."""
    _kind = "PulseWidth"

    def __init__(self, tagger, rising_channel=1, falling_channel=None, binwidth=10, n_bins=10000):
        real = _real(tagger)
        if falling_channel is None:
            r = _int(rising_channel, "rising_channel")
            if not _pulse_width_mode(real):
                raise ValueError("PulseWidth without falling_channel needs pulse-width mode "
                                 "(tagger.setPulseWidthMode(True)); or name the falling channel, e.g. 3 for a "
                                 "signal split into inputs 1 and 3 (input 3 is inverted on the board)")
            falling_channel = -r
        rise = _channel(rising_channel, "rising_channel", real)
        fall = _channel(falling_channel, "falling_channel", real)
        if rise == fall:
            raise ValueError("rising_channel and falling_channel must differ")
        bw, n = _ps(binwidth, "binwidth"), _int(n_bins, "n_bins")
        self._config = {"rising_channel": _channel_name(real, rise), "falling_channel": _channel_name(real, fall),
                        "binwidth": bw, "n_bins": n}
        self._init(tagger, lambda t, auto: _core.PulseWidth(t, rise, fall, bw, n, auto), (rise, fall))

    def getData(self):
        return self._h.data()

    def getIndex(self):
        return self._h.index()

    def getStats(self):
        """count, mean, std, min, max (ps) and the pairing counters (rising, falling, unpaired, replaced,
        out_of_range)."""
        return dict(self._h.stats())

    def getCount(self):
        return int(self._h.stats()["count"])

    def getMean(self):
        """Mean width in ps (NaN before the first pulse)."""
        return float(self._h.stats()["mean"])

    def getStd(self):
        """Sample standard deviation of the widths in ps (NaN below two pulses)."""
        return float(self._h.stats()["std"])

    def getMin(self):
        return int(self._h.stats()["min"])

    def getMax(self):
        return int(self._h.stats()["max"])


# ---------------------------------------------------------------------------
# Virtual channels
# ---------------------------------------------------------------------------
class Coincidences:
    """Virtual channels, one per group of channels: a tag on a group channel
    makes a coincidence tag at its time when every other channel of the group
    has its latest tag less than ``coincidenceWindow`` ps before it (the same
    time included).  Count them with any measurement through
    ``getChannels()``, e.g. ``Countrate(tagger, coinc.getChannels())``.

    As Swabian (checked against Swabian 2.22.6): a group is the set of distinct
    channels given; tags are never used up (1, 2, 2 within the window makes two
    coincidences); window 0 never fires; inputs may be virtual channels.  The
    virtual channels exist while this object does, numbered 5-31 (at most 27
    at a time).  Dantagger differences: only ``CoincidenceTimestamp.Last``;
    virtual channels run from creation (start()/stop() switch one on and
    off; SynchronizedMeasurements does not start or stop them).  A coincidence
    tag follows the tag that made it in the stream (as Swabian)."""
    _kind = "Coincidences"

    def __init__(self, tagger, coincidenceGroups, coincidenceWindow=1000, timestamp=CoincidenceTimestamp.Last):
        real = _real(tagger)
        if real._t.closed():
            raise RuntimeError("the time tagger has been freed")
        ts = CoincidenceTimestamp(int(timestamp))
        if ts != CoincidenceTimestamp.Last:
            raise NotImplementedError(f"CoincidenceTimestamp.{ts.name} is not implemented in Dantagger: coincidence "
                                      "tags carry the time of the tag that completes them (CoincidenceTimestamp.Last)")
        w = _ps(coincidenceWindow, "coincidenceWindow")
        if w < 0:
            raise ValueError("coincidence window cannot be less than zero.")
        groups = [list(g) if np.ndim(g) else [g] for g in coincidenceGroups]
        if not groups or any(len(g) == 0 for g in groups):
            raise ValueError("one of the groups is empty")
        groups = [_channels(g, "coincidence channel", real) for g in groups]
        self._tagger = real
        self._slots = {c for g in groups for c in g}
        self._hs = []
        for g in groups:
            self._hs.append(_core.Coincidence(real._t, g, w))
        real._users.add(self)
        self._config = {"groups": groups, "coincidenceWindow": w, "timestamp": ts.name}

    def getChannels(self):
        return [h.channel() for h in self._hs]

    def setCoincidenceWindow(self, coincidenceWindow):
        w = _ps(coincidenceWindow, "coincidenceWindow")
        if w < 0:
            raise ValueError("coincidence window cannot be less than zero.")
        for h in self._hs:
            h.set_window(w)
        self._config["coincidenceWindow"] = w

    def start(self):
        for h in self._hs:
            h.set_enabled(True)

    def stop(self):
        for h in self._hs:
            h.set_enabled(False)

    def clear(self):
        """Forgets the tags seen so far (a coincidence then needs new tags on every channel)."""
        for h in self._hs:
            h.clear()

    def abort(self):
        self.stop()
        self.clear()

    def isRunning(self):
        return any(h.enabled() for h in self._hs)

    def getConfiguration(self):
        return json.dumps({"name": self._kind, **self._config, "channels": self.getChannels()})

    def __del__(self):
        for h in getattr(self, "_hs", []):
            try:
                h.detach()
            except Exception:
                pass


class Coincidence(Coincidences):
    """One virtual channel of coincidences between ``channels`` (see
    Coincidences): ``Countrate(tagger, [Coincidence(tagger, [1, 2], 1000).getChannel()])``
    counts the coincidences of channels 1 and 2 within 1 ns."""
    _kind = "Coincidence"

    def __init__(self, tagger, channels, coincidenceWindow=1000, timestamp=CoincidenceTimestamp.Last):
        super().__init__(tagger, [list(channels) if np.ndim(channels) else [channels]], coincidenceWindow, timestamp)

    def getChannel(self):
        return self._hs[0].channel()


# ---------------------------------------------------------------------------
# Swabian names that the scripts import but never use: present so the import
# lines work; constructing one says it is not implemented.
# ---------------------------------------------------------------------------
def _not_implemented(name):
    def __init__(self, *args, **kwargs):
        raise NotImplementedError(f"{name} is not implemented in Dantagger (only the measurements the SDE "
                                  f"scripts use are; see Dantagger/SWABIAN_API_USAGE.md)")
    return type(name, (), {"__init__": __init__, "__doc__": f"Not implemented in Dantagger."})


for _name in ("Combiner", "Combinations", "Scope", "Event", "TimeDifferences",
              "TimeDifferencesND", "HistogramLogBins", "Histogram2D", "StartStop", "DelayedChannel",
              "GatedChannel", "FileWriter", "FileReader", "Dump", "Flim", "FrequencyCounter", "CountBetweenMarkers",
              "ConstantFractionDiscriminator", "EventGenerator", "TriggerOnCountrate", "Sampler",
              "CustomMeasurement"):
    globals()[_name] = _not_implemented(_name)
del _name
