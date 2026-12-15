#include "tdcctl/stall_probe.hpp"

#include <exception>

namespace tdcctl {

const std::vector<std::string>& stall_probe_step_names() {
    static const std::vector<std::string> names{
        "open the FT601",
        "step 1: reopen and listen (nothing sent)",
        "step 2: cancel the PC's outstanding reads (FT_AbortPipe 0x82), listen",
        "step 3: flush the FT601's IN pipe (FT_FlushPipe 0x82, a request to the chip), listen",
        "step 4: USB port reset from the PC (USBDEVFS_RESET), reopen, listen",
        "step 5: RESET_USB (the FPGA pulses the FT601's reset pin), reopen, listen",
    };
    return names;
}

std::string stall_probe_meaning(int step) {
    switch (step) {
        case -1:
            return "The FT601 could not be opened, so no remedy could be tried. If it is missing from USB "
                   "(lsusb), the USB connection itself was lost; otherwise another program still has it open "
                   "(close the app) or the FT601 refuses to be opened.";
        case 1:
            return "Data flowed again as soon as a fresh program opened the FT601 and read, with nothing sent. "
                   "The FT601 and the FPGA were able to send; the earlier session on the PC (the app's reader, "
                   "or FTDI's library in that process) had stopped taking data. Look at the host software, "
                   "not the FT601 or the firmware.";
        case 2:
            return "Data flowed only after FTDI's outstanding reads on the PC were cancelled (FT_AbortPipe). "
                   "The stuck state was in FTDI's library or the PC's USB stack (a read the PC would not "
                   "complete or resubmit); the FT601 was able to send.";
        case 3:
            return "Data flowed only after FT_FlushPipe, a request sent to the FT601 for its IN pipe. The "
                   "FT601's IN pipe state was stuck, and a pipe-level request to the chip cleared it; the "
                   "FPGA side was fine.";
        case 4:
            return "Data flowed only after a USB port reset from the PC. The stuck state was on the USB side "
                   "of the FT601 (its endpoint/link state with the PC), not on its FPGA side: a USB-level "
                   "reset clears it without touching the chip's FIFO interface.";
        case 5:
            return "Only resetting the FT601 chip (RESET_USB) brought data back: no PC-side or USB-level "
                   "remedy did. The stuck state is inside the FT601 beyond what USB can reset, most likely "
                   "on its FIFO (FPGA-facing) side. Next: a firmware release with a recorder of the FT601 bus "
                   "before the stall.";
        default:
            return "Nothing brought data back, not even RESET_USB. Either the FPGA has nothing to send (the "
                   "board was not stalled: check the stall record below), or the FT601 or the FPGA is in a "
                   "state RESET_USB does not clear (replug the Ft+ cable, then power-cycle).";
    }
}

namespace {

std::string what(const std::exception& e) { return e.what(); }

}  // namespace

ProbeResult run_stall_probe(ProbeLink& link, const ProbeOptions& options,
                            const std::function<void(const std::string&)>& log) {
    ProbeResult result;
    const auto& names = stall_probe_step_names();
    const auto say = [&](const std::string& line) {
        result.lines.push_back(line);
        if (log) log(line);
    };

    say(std::string(options.rehearse ? "REHEARSAL (the link must be healthy and idle)"
                                     : "STALL PROBE (run it while the board is stalled, with the app closed)"));
    say(names[0]);
    try {
        say("  opened: " + link.open());
    } catch (const std::exception& e) {
        say("  could not open: " + what(e));
        result.recovered_step = -1;
        result.step_name = names[0];
        result.verdict = stall_probe_meaning(-1);
        say("VERDICT: " + result.verdict);
        return result;
    }

    // The remedies of steps 2-5.
    const std::vector<std::function<std::string()>> remedies{
        [&] { return link.abort_in(); },
        [&] { return link.flush_in(); },
        [&] { return link.port_reset(); },
        [&] { return link.reset_usb(); },
    };

    if (options.rehearse) {
        bool ok = true;
        const auto exchange = [&](const std::string& label) {
            try {
                say("  " + label + ": " + link.status_exchange());
            } catch (const std::exception& e) {
                say("  " + label + ": FAILED: " + what(e));
                ok = false;
            }
        };
        exchange("STATUS before any step");
        for (int step = 1; step <= 5; ++step) {
            say(names[static_cast<std::size_t>(step)]);
            try {
                if (step == 1) {
                    link.close();
                    say("  reopened: " + link.open());
                } else {
                    say("  " + remedies[static_cast<std::size_t>(step - 2)]());
                }
                std::string first;
                const auto bytes = link.listen(500, first);
                say("  listened 0.5 s: " + std::to_string(bytes) + " bytes" + (bytes ? " (" + first + ")" : ""));
            } catch (const std::exception& e) {
                say("  FAILED: " + what(e));
                ok = false;
                // A failed port reset or RESET_USB may leave the link closed.
                try {
                    link.close();
                    say("  reopened after the failure: " + link.open());
                } catch (const std::exception& again) {
                    say("  could not reopen: " + what(again));
                    break;
                }
            }
            exchange("STATUS after step " + std::to_string(step));
        }
        result.rehearsal_ok = ok;
        result.verdict = ok ? "every step worked on a healthy link and STATUS answered after each one: the "
                              "probe is ready for a stall"
                            : "a step failed on a healthy link (see above): fix that before relying on the probe";
        say(std::string("REHEARSAL ") + (ok ? "PASS" : "FAIL") + ": " + result.verdict);
        return result;
    }

    for (int step = 1; step <= 5; ++step) {
        const auto& name = names[static_cast<std::size_t>(step)];
        say(name);
        try {
            if (step >= 2) say("  " + remedies[static_cast<std::size_t>(step - 2)]());
            std::string first;
            const auto bytes = link.listen(options.listen_ms, first);
            say("  listened " + std::to_string(options.listen_ms / 1000.0).substr(0, 3) + " s: " +
                std::to_string(bytes) + " bytes" + (bytes ? " (first: " + first + ")" : ""));
            if (bytes != 0) {
                result.recovered_step = step;
                result.step_name = name;
                break;
            }
            // Silence alone does not mean still stalled: the FPGA may have
            // nothing left to send (a STOP during the stall discards the run's
            // data), and D3XX drops bytes that land in a read it is cancelling
            // (lab PC 2026-12-15: recovered at step 2, reported at step 5).  Ask:
            // during a stall the FPGA reads STATUS and drops it (release 5/6),
            // so an answer means data moves again.
            try {
                say("  STATUS: " + link.status_exchange());
                result.recovered_step = step;
                result.step_name = name;
                break;
            } catch (const std::exception& e) {
                say("  STATUS: no answer (" + what(e) + ")");
                if (step >= 4) {
                    try {   // a failed exchange may leave the link closed
                        link.close();
                        say("  reopened: " + link.open());
                    } catch (const std::exception& again) {
                        say("  could not reopen: " + what(again));
                        break;
                    }
                }
            }
        } catch (const std::exception& e) {
            say("  FAILED: " + what(e));
            if (step >= 4) {
                // The link may be closed after a failed reset: try to reopen for the next step.
                try {
                    link.close();
                    say("  reopened: " + link.open());
                } catch (const std::exception& again) {
                    say("  could not reopen: " + what(again));
                    break;
                }
            }
        }
    }
    result.verdict = stall_probe_meaning(result.recovered_step);
    if (result.recovered_step > 0) {
        say("RECOVERED at " + result.step_name);
    } else {
        say("NOT RECOVERED by any step");
    }
    say("VERDICT: " + result.verdict);
    return result;
}

}  // namespace tdcctl
