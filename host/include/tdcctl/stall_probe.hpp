#pragma once

// The USB link stall's recovery ladder (tdcctl stall-probe, 2026-12-14).
//
// The TDC board's link stall: the FT601 refuses data from the FPGA (TXE_N
// high) for ever, while PC-to-FPGA commands still get through; only a reset
// of the FT601 chip (RESET_USB, or replugging) has cleared it.  This ladder,
// run while the board is stalled (the app closed), tries one remedy at a
// time, from the PC's software outwards to the chip, and after each one only
// listens: a stalled board has a frame waiting, so bytes arrive the moment
// the FT601 takes data again.  The first remedy after which bytes arrive
// says where the stuck state was.  Nothing is sent to the FPGA before the
// last step (RESET_USB).
//
// --rehearse (a healthy, idle board): every remedy is applied in turn and a
// STATUS exchange must work after each, so the remedies are known to work
// before a stall.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace tdcctl {

// What the ladder needs from the link (D3XX in tdcctl; a fake in the tests).
// Methods throw std::exception on failure.
class ProbeLink {
public:
    virtual ~ProbeLink() = default;
    // Opens the FT601; returns where it is ("USB bus-device, speed, clock").
    virtual std::string open() = 0;
    virtual void close() = 0;
    // Reads for `ms` without sending anything; returns the bytes received and
    // the first few as hex in `first`.
    virtual std::size_t listen(std::uint32_t ms, std::string& first) = 0;
    // STATUS to the FPGA and its answer (rehearsal, and the last step).
    virtual std::string status_exchange() = 0;
    // The remedies, in ladder order.  port_reset and reset_usb leave the link
    // open again (or throw).
    virtual std::string abort_in() = 0;
    virtual std::string flush_in() = 0;
    virtual std::string port_reset() = 0;
    virtual std::string reset_usb() = 0;
};

struct ProbeOptions {
    bool rehearse{false};
    std::uint32_t listen_ms{3000};
};

struct ProbeResult {
    // Stall mode: the step after which bytes arrived (1 reopen, 2 abort,
    // 3 flush, 4 USB port reset, 5 RESET_USB), 0 if none, -1 if the FT601
    // could not be opened.
    int recovered_step{0};
    std::string step_name;
    std::string verdict;          // one paragraph: what it means
    bool rehearsal_ok{false};     // rehearsal: every step's STATUS exchange worked
    std::vector<std::string> lines;
};

ProbeResult run_stall_probe(ProbeLink& link, const ProbeOptions& options,
                            const std::function<void(const std::string&)>& log);

// The step names and their meanings (used in the verdict and the docs).
const std::vector<std::string>& stall_probe_step_names();
std::string stall_probe_meaning(int step);

}  // namespace tdcctl
