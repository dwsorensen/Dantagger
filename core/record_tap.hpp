#pragma once

// Raw FPGA records as they arrive from the board, for consumers that need
// the unprocessed stream (the app's tag-stream recorder and its rate bar).
// The TDC backend calls every registered tap on its reader thread, so a tap
// must be quick (queue the work elsewhere).  The Python layer never registers
// one: Dantagger itself never saves tags (user, 2026-10-21).

#include "common.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace dt {

// What a run's records need to be interpreted (also written to a saved
// stream's .json sidecar).
struct RunInfo {
    std::uint32_t design_version{0};
    double refclk_hz{8.0e6};
    std::uint32_t divisions{125000};
    int ref_bits{24};
    int stop_bits{20};
    bool ddr{false};
    int high_resolution{0};            // GPX2 HIGH_RESOLUTION code (0 off, 1 2x, 2 4x)
    double coarse_tick_ns{10.0};
    double lclkin_mhz{100.0};
    int bit_phase{0};
    int lvds_phase{0};
    std::array<std::uint8_t, 17> gpx_registers{};
    std::array<double, kNumChannels> trigger_v{};
    std::array<double, kNumChannels> hysteresis_ohm{};
    std::uint64_t run_id{0};
    // How the board sent the run: 1 = 64-bit records, 2 = compact words
    // (release 3; the taps still get 64-bit records, each event with the
    // coarse time of the last marker, up to coarse_uncertainty_ticks early).
    int record_format{1};
    std::uint64_t coarse_uncertainty_ticks{0};
    // Pulse-width mode (GPX2 CHANNEL_COMBINE 2): channels 3 and 4 hold the
    // falling edges of inputs 1 and 2; rising edges may arrive up to
    // max_pulse_width_ps late (DecoderConfig::hold_ps).
    int channel_combine{0};
    std::int64_t max_pulse_width_ps{0};
};

struct RunEnd {
    bool pass{false};
    std::string failure;
    std::uint64_t records{0};
    std::uint64_t fpga_dropped{0};     // from the final response (0 if none)
};

class RecordTap {
public:
    virtual ~RecordTap() = default;
    virtual void run_started(const RunInfo& info) = 0;
    virtual void records(const std::uint64_t* raw, std::size_t n) = 0;
    virtual void run_ended(const RunEnd& end) = 0;
};

}  // namespace dt
