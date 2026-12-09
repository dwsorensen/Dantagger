#pragma once

// A source of time tags: the TDC board (or its simulated FPGA), the signal
// simulator, or a replay of given tags.  The Tagger's device thread calls
// run() while measurements are running; settings are applied only between
// runs (the firmware refuses comparator commands while streaming).

#include "chunk_sink.hpp"
#include "common.hpp"

#include <functional>
#include <stdexcept>
#include <string>

namespace dt {

class Backend {
public:
    virtual ~Backend() = default;
    virtual std::string serial() const = 0;
    virtual std::string model() const = 0;

    // Streams one run into `sink` (the engine, or the server's publisher):
    // the first chunk has run_begin, the last run_end.  Returns when
    // should_stop() becomes true (polled every few ms).  Throws on a device
    // failure (after closing the run with a run_end chunk if it had begun).
    virtual void run(ChunkSink& sink, const std::function<bool()>& should_stop) = 0;

    // ---- between runs only ----------------------------------------------------
    virtual double set_trigger(int channel, double volts) = 0;        // returns the applied level
    virtual double set_hysteresis(int channel, double ohms) = 0;      // returns the applied value
    virtual void set_resolution(int factor) = 0;                      // 1, 2 or 4
    // What the comparator is set to now (read back from the board where it
    // has one).  Nothing is applied on open (user, 2026-10-22).
    virtual double current_trigger(int channel) = 0;
    virtual double current_hysteresis(int channel) = 0;
    virtual int current_resolution() { return 1; }
    // Pulse-width mode (common.hpp): on, inputs 1 and 2 are timed on both
    // edges (falling edges on core channels 3 and 4) and inputs 3 and 4 are
    // off.  `max_width_ps` bounds how long the hardware may hold a rising
    // edge back while it waits for the falling one.
    virtual void set_pulse_width(bool on, timestamp_t /*max_width_ps*/) {
        if (on) throw std::invalid_argument("this time tagger has no pulse-width mode");
    }
    virtual bool current_pulse_width() { return false; }
    virtual timestamp_t max_pulse_width() const { return 0; }
    // Shortest pulse-to-pulse spacing the hardware resolves (ps).
    virtual timestamp_t min_deadtime() const = 0;
    // Readout limit per channel in events/s (0: none), for the saturation warning.
    virtual double readout_limit() const = 0;
    // Multi-line description (configuration, calibration, link).
    virtual std::string info() = 0;
    virtual void close() {}

    // ---- shared boards (RemoteBackend: dantagger-server) ---------------------------
    // Runs `fn` while the backend has the board to itself (no run streaming
    // for anyone).  With `allow_while_others_stream` false it refuses
    // (SettingsBusyError) while another client of the board measures.
    virtual void exclusive(const char* /*what*/, bool /*allow_while_others_stream*/, const std::function<void()>& fn) {
        fn();
    }
    // True when other programs share the board: its settings (current_*) can
    // change without this process asking.
    virtual bool shared() const { return false; }
    // Board delays: per-channel delays the server adds to every tag of the
    // board, for every client (before each client's own software input
    // delays).  Between runs only.
    virtual bool has_board_delays() const { return false; }
    virtual void set_board_delay(int /*channel*/, timestamp_t /*ps*/) {
        throw std::invalid_argument("board delays exist only on a board shared through dantagger-server");
    }
    virtual timestamp_t board_delay(int /*channel*/) { return 0; }
};

}  // namespace dt
