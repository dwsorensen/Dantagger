#pragma once

// The simulated board's signals (the app's --simulate, dantagger-server
// --simulate): an event source for tdcctl's FakeFpga.

#include "common.hpp"

#include "tdcctl/fake_fpga.hpp"
#include "tdcctl/tdc_protocol.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <random>
#include <utility>
#include <vector>

namespace dt {

// Signals of the simulated board (--simulate): a 1 MHz pulsed laser on
// channel 4, two detectors clicking on 10 % and 8 % of its pulses 31.55 and
// 31.75 ns later (25 / 35 ps jitter, 300 /s dark counts) on channels 1 and 2,
// 50 kHz Poisson on channel 3.  A channel's comparator matters: no pulses
// above the trigger once it exceeds the pulse height, and noise chatter when
// the trigger sits within a few mV of the baseline (so a trigger scan looks
// like one on the bench).  In pulse-width mode (GPX2 CHANNEL_COMBINE 2)
// inputs 1 and 2 also give their falling edges, 12.5 ns (+-15 ps) and 8 ns
// (+-20 ps) after the rising ones, on GPX2 channels 3 and 4; inputs 3 and 4
// are off (the simulated FPGA holds each rising edge until its fall is in).
struct SimSignals {
    tdcctl::FakeFpga* fake;
    std::shared_ptr<std::mt19937_64> rng{std::make_shared<std::mt19937_64>(2026)};

    void operator()(std::uint64_t t0, std::uint64_t t1, std::vector<std::pair<std::uint64_t, int>>& out) const {
        static const double amplitude[4] = {0.6, 0.6, 1.0, 0.8};
        double trig[4];
        for (int c = 0; c < 4; ++c) trig[c] = tdcctl::threshold_volts(fake->dac[static_cast<std::size_t>(c)]);
        auto armed = [&](int c) { return trig[c] < amplitude[c]; };
        std::normal_distribution<double> gauss(0.0, 1.0);
        std::uniform_real_distribution<double> uni(0.0, 1.0);
        auto& r = *rng;
        const std::uint64_t period = 1'000'000;
        for (std::uint64_t k = (t0 + period - 1) / period; k * period < t1; ++k) {
            const double laser = static_cast<double>(k * period) + 3.0 * gauss(r);
            if (armed(3)) out.emplace_back(static_cast<std::uint64_t>(laser), 3);
            if (armed(0) && uni(r) < 0.10) out.emplace_back(static_cast<std::uint64_t>(laser + 31'550 + 25.0 * gauss(r)), 0);
            if (armed(1) && uni(r) < 0.08) out.emplace_back(static_cast<std::uint64_t>(laser + 31'750 + 35.0 * gauss(r)), 1);
        }
        auto poisson = [&](int c, double hz) {
            std::exponential_distribution<double> gap(hz * 1e-12);
            for (double t = static_cast<double>(t0) + gap(r); t < static_cast<double>(t1); t += gap(r))
                out.emplace_back(static_cast<std::uint64_t>(t), c);
        };
        if (armed(2)) poisson(2, 50'000);
        for (int c = 0; c < 2; ++c)
            if (armed(c)) poisson(c, 300);
        for (int c = 0; c < 4; ++c)
            if (std::fabs(trig[c]) < 0.004) poisson(c, 200'000);   // chatter on the baseline noise
        if (((fake->gpx_written[1] >> 4U) & 3U) == static_cast<unsigned>(kPulseWidthCombine)) {
            static const double width[2] = {12'500, 8'000}, spread[2] = {15, 20};
            std::vector<std::pair<std::uint64_t, int>> edges;
            for (const auto& [t, c] : out) {
                if (c >= 2) continue;   // inputs 3 and 4 are off
                edges.emplace_back(t, c);
                edges.emplace_back(t + static_cast<std::uint64_t>(std::max(0.0, width[c] + spread[c] * gauss(r))), c + 2);
            }
            out.swap(edges);
        }
    }
};

// The shared simulated FPGA (TdcBackend::simulated_fpga()) in real time with
// these signals.
inline void use_simulated_signals(tdcctl::FakeFpga& f) {
    f.realtime = true;
    f.latency_jitter_ps = 300'000;
    f.event_source = SimSignals{&f};
}

}  // namespace dt
