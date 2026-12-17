#include "tdc_backend.hpp"

#include "engine.hpp"

#include "d3xx_common.hpp"
#include "d3xx_transport.hpp"
#include "tdcctl/fake_fpga.hpp"
#include "tdcctl/tdc_session.hpp"

#include <algorithm>
#include <atomic>
#include <pthread.h>
#include <thread>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

namespace dt {

namespace {

using tdcctl::Status;

constexpr std::uint32_t kFtFlagsOpened = 1;   // FT_FLAGS_OPENED: another process has the device open

// The simulated board of this process; open backends share its ownership, so
// it outlives them also at process exit.
std::shared_ptr<tdcctl::FakeFpga>& shared_fake() {
    static std::shared_ptr<tdcctl::FakeFpga> fake;
    return fake;
}

struct LvdsCache {
    bool valid{false};
    int phase{0}, divider{0}, bit_phase{0};
    bool ddr{true};                    // capture format of that calibration (absent in older files: DDR)
    std::array<int, kNumChannels> sdo{}, frame{};
};

std::string join(const std::array<int, kNumChannels>& v) {
    std::ostringstream o;
    for (int i = 0; i < kNumChannels; ++i) o << (i ? ", " : "") << v[static_cast<std::size_t>(i)];
    return o.str();
}

LvdsCache read_cache(const std::string& path) {
    LvdsCache c;
    std::ifstream in(path);
    if (!in) return c;
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    auto get_int = [&](const char* key, int& out) {
        std::smatch m;
        if (!std::regex_search(text, m, std::regex(std::string("\"") + key + "\"\\s*:\\s*(-?\\d+)"))) return false;
        out = std::stoi(m[1]);
        return true;
    };
    auto get_arr = [&](const char* key, std::array<int, kNumChannels>& out) {
        std::smatch m;
        if (!std::regex_search(text, m, std::regex(std::string("\"") + key + "\"\\s*:\\s*\\[([^\\]]*)\\]"))) return false;
        std::stringstream items(m[1].str());
        std::string item;
        int i = 0;
        while (std::getline(items, item, ',') && i < kNumChannels) out[static_cast<std::size_t>(i++)] = std::stoi(item);
        return i == kNumChannels;
    };
    c.valid = get_int("phase_step", c.phase) && get_int("divider_code", c.divider) && get_int("bit_phase", c.bit_phase) &&
              get_arr("sdo_taps", c.sdo) && get_arr("frame_taps", c.frame);
    int ddr = 1;
    if (get_int("ddr", ddr)) c.ddr = ddr != 0;
    return c;
}

std::array<int, kNumChannels> taps(const std::array<std::uint8_t, kNumChannels>& t) {
    std::array<int, kNumChannels> out{};
    for (int i = 0; i < kNumChannels; ++i) out[static_cast<std::size_t>(i)] = t[static_cast<std::size_t>(i)];
    return out;
}

void write_cache(const std::string& path, const tdcctl::LvdsState& lv, const std::string& note) {
    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp);
        out << "{\n  \"phase_step\": " << lv.phase_step() << ",\n  \"divider_code\": " << lv.divider_code()
            << ",\n  \"bit_phase\": " << lv.bit_phase() << ",\n  \"sdo_taps\": [" << join(taps(lv.sdo_taps))
            << "],\n  \"frame_taps\": [" << join(taps(lv.frame_taps)) << "],\n  \"ddr\": " << (lv.ddr ? 1 : 0)
            << ",\n  \"design_version\": " << lv.timing.design
            << ",\n  \"note\": \"" << note << "\"\n}\n";
    }
    std::filesystem::rename(tmp, path);
}

std::string now_text() {
    const auto t = std::time(nullptr);
    char buf[64];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", std::localtime(&t));
    return buf;
}

void require_ok(const tdcctl::Response& r, const std::string& what) {
    if (r.status != Status::ok) throw DeviceError(what + " failed: " + tdcctl::status_name(r.status));
}

bool calibrated_per_cache(const tdcctl::Response& st, const LvdsCache& cache) {
    const auto& lv = st.lvds;
    return cache.valid && lv.mmcm_locked() && lv.idelay_ready() && lv.phase_step() == cache.phase &&
           lv.divider_code() == cache.divider && lv.bit_phase() == cache.bit_phase && taps(lv.sdo_taps) == cache.sdo &&
           taps(lv.frame_taps) == cache.frame && (cache.phase != 0 || st.gpx.configured());
}

int resolution_factor(int code) { return code == 1 ? 2 : code == 2 ? 4 : 1; }

}  // namespace

// ---------------------------------------------------------------------------
// The receive -> decode queue: blocks of raw records, bounded in bytes.
// ---------------------------------------------------------------------------
RecordQueue::RecordQueue(std::size_t budget_bytes) : budget_(budget_bytes) {}

void RecordQueue::push(std::vector<std::uint64_t>&& block) {
    const std::size_t bytes = block.size() * sizeof(std::uint64_t);
    std::unique_lock<std::mutex> lock(mu_);
    space_.wait(lock, [&] { return closed_ || bytes_ < budget_ || blocks_.empty(); });
    if (closed_) return;
    bytes_ += bytes;
    peak_ = std::max(peak_, bytes_);
    blocks_.push_back(std::move(block));
    ready_.notify_one();
}

bool RecordQueue::pop(std::vector<std::uint64_t>& block) {
    std::unique_lock<std::mutex> lock(mu_);
    ready_.wait(lock, [&] { return closed_ || !blocks_.empty(); });
    if (blocks_.empty()) return false;   // closed and drained
    block = std::move(blocks_.front());
    blocks_.pop_front();
    bytes_ -= block.size() * sizeof(std::uint64_t);
    space_.notify_one();
    return true;
}

void RecordQueue::close() {
    std::lock_guard<std::mutex> lock(mu_);
    closed_ = true;
    ready_.notify_all();
    space_.notify_all();
}

// ---------------------------------------------------------------------------
// Frame policy and descriptions
// ---------------------------------------------------------------------------
tdcctl::GpxConfig policy_gpx_config(const tdcctl::LinkTiming& timing, double refclk_hz, int high_resolution,
                                    int ref_bits_override, int stop_bits_override, bool ddr, int channel_combine) {
    tdcctl::GpxConfig c;
    c.channel_mask = 0xF;   // pulse-width mode too: channels 3 and 4 time the falling edges (HIT_ENA 3, 4)
    c.lvds_out = true;
    c.high_resolution = high_resolution;
    c.channel_combine = channel_combine;
    c.refclk_divisions = tdcctl::GpxConfig::divisions_for(refclk_hz, 1.0);
    if (timing.release2()) {
        c.ddr = ddr;
        c.stop_bits = stop_bits_override ? stop_bits_override : tdcctl::min_stop_bits(c.refclk_divisions);
        c.ref_index_bits = ref_bits_override ? ref_bits_override : 24;
        if (c.stop_bits == 0) throw tdcctl::ArgumentError("the LSB is too fine for 20 stop bits");
    } else {
        c.ddr = false;
        c.ref_index_bits = ref_bits_override ? ref_bits_override : 24;
        c.stop_bits = stop_bits_override ? stop_bits_override : 20;
    }
    (void)c.bytes();   // validates
    return c;
}

std::string pulse_width_problem(const tdcctl::Response& st, double refclk_hz, timestamp_t max_width_ps) {
    const auto& l = st.lvds;
    if (((st.gpx.written[1] >> 4U) & 3U) != kPulseWidthCombine || !l.format_valid) return {};
    const double wrap_us = std::ldexp(1.0, l.ref_bits) / refclk_hz * 1e6;
    const double hold_us = static_cast<double>(max_width_ps) * 1e-6;
    const double latency_us = tdcctl::max_result_latency_us(l.timing, l.divider_code(), l.ddr, l.ref_bits + l.stop_bits,
                                                            st.gpx.written[1] >> 6U);
    // The decoder unwraps the index safely while the prediction error stays
    // below 0.45 wrap; a factor 4 keeps well inside that (as min_ref_index_bits).
    if (wrap_us >= 4.0 * (latency_us + hold_us)) return {};
    char buf[300];
    std::snprintf(buf, sizeof buf,
                  "pulse-width mode: the %d-bit reference index wraps every %.4g us, too short for pulses up to %.4g us "
                  "(the GPX2 holds a rising edge until its falling edge is in): use a longer reference index (the "
                  "default 24-bit frame wraps every 2.1 s) or a shorter max pulse width",
                  l.ref_bits, wrap_us, hold_us);
    return buf;
}

std::string release_name(std::uint32_t design_version) {
    char buf[96];
    if (design_version == tdcctl::kDesignVersionR6) std::snprintf(buf, sizeof buf, "Release 6 (design 0x%08X, FT601 at 50 MHz)", design_version);
    else if (design_version == tdcctl::kDesignVersionR5) std::snprintf(buf, sizeof buf, "Release 5 (design 0x%08X)", design_version);
    else if (design_version == tdcctl::kDesignVersionR4) std::snprintf(buf, sizeof buf, "Release 4 (design 0x%08X)", design_version);
    else if (design_version == tdcctl::kDesignVersionR3) std::snprintf(buf, sizeof buf, "Release 3 (design 0x%08X)", design_version);
    else if (design_version == tdcctl::kDesignVersionR2) std::snprintf(buf, sizeof buf, "Release 2 (design 0x%08X)", design_version);
    else if (design_version == tdcctl::kDesignVersionR1) std::snprintf(buf, sizeof buf, "Release 1 (design 0x%08X)", design_version);
    else std::snprintf(buf, sizeof buf, "unknown design 0x%08X", design_version);
    return buf;
}

bool run_uses_compact(const tdcctl::Response& st, int compact_mode) {
    if (compact_mode == 0) return false;
    const std::string problem = tdcctl::compact_problem(st);
    if (problem.empty()) return true;
    if (compact_mode == 1) throw DeviceError("compact records were required (DANTAGGER_COMPACT=1), but " + problem);
    return false;
}

std::string describe_records(const tdcctl::Response& st, int compact_mode) {
    if (!st.lvds.timing.compact_supported()) return "64-bit records (the image has no compact records)";
    if (compact_mode == 0) return "64-bit records (compact records turned off)";
    const std::string problem = tdcctl::compact_problem(st);
    if (problem.empty()) return "compact 4-byte records (about twice the USB throughput of 64-bit records)";
    return "64-bit records (" + problem + ")";
}

double readout_limit_of(const tdcctl::Response& st) {
    const auto& l = st.lvds;
    if (!l.format_valid || l.ref_bits + l.stop_bits <= 0) return 0.0;
    return 1e9 / ((l.ref_bits + l.stop_bits) * l.timing.bit_ns(l.divider_code(), l.ddr));
}

std::string describe_capture(const tdcctl::Response& st) {
    const auto& l = st.lvds;
    if (!l.format_valid) return "GPX2 not configured (no capture format)";
    char buf[200];
    std::snprintf(buf, sizeof buf, "%d + %d-bit frames (%d bits), %s at LCLKIN %.4g MHz: at most %.2f M events/s per channel",
                  l.ref_bits, l.stop_bits, l.ref_bits + l.stop_bits, l.ddr ? "DDR" : "SDR", l.lclkin_mhz(),
                  readout_limit_of(st) * 1e-6);
    return buf;
}

// ---------------------------------------------------------------------------
// Open / close
// ---------------------------------------------------------------------------
std::vector<std::string> TdcBackend::list_serials() {
    std::vector<std::string> out;
    for (const auto& d : au2ft601::d3xx::enumerate_devices()) out.push_back(d.serial);
    return out;
}

void TdcBackend::simulate_unplug() { shared_fake().reset(); }

tdcctl::FakeFpga& TdcBackend::simulated_fpga() {
    auto& f = shared_fake();
    if (!f) f = std::make_shared<tdcctl::FakeFpga>();
    return *f;
}

TdcBackend::TdcBackend(const TdcOptions& options)
    : refclk_hz_(options.refclk_hz), ref_override_(options.ref_index_bits), stop_override_(options.stop_bits),
      compact_mode_(options.compact) {
    if (const char* env = std::getenv("DANTAGGER_COMPACT"); env && *env) {
        const std::string v = env;
        if (v != "0" && v != "1") throw DeviceError("DANTAGGER_COMPACT must be 0 (64-bit records) or 1 (compact), not " + v);
        compact_mode_ = v == "1" ? 1 : 0;
    }
    if (!options.state_dir.empty()) {
        state_dir_ = options.state_dir;
    } else if (const char* x = std::getenv("XDG_STATE_HOME"); x && *x) {
        state_dir_ = std::string(x) + "/dantagger";
    } else {
        const char* home = std::getenv("HOME");
        state_dir_ = std::string(home ? home : ".") + "/.local/state/dantagger";
    }

    const auto first_txn = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                          std::chrono::system_clock::now().time_since_epoch())
                                                          .count())
                           << 8U;
    if (options.simulate_fpga) {
        simulated_fpga();
        fake_owner_ = shared_fake();
        fake_ = fake_owner_.get();
        serial_ = "SIMULATED-FPGA";
        usb_speed_ = "simulated";
        session_ = std::make_unique<tdcctl::Session>(*fake_, tdcctl::SessionOptions{}, first_txn);
    } else {
        const auto devices = au2ft601::d3xx::enumerate_devices();
        if (options.serial.empty()) {
            if (devices.empty()) throw DeviceError("no TDC board found (no FT601 on USB); is the Ft+ USB cable connected?");
            if (devices.size() > 1) throw DeviceError("more than one FT601 found; pass the serial of the TDC board");
            serial_ = devices[0].serial;
        } else {
            serial_ = options.serial;
        }
        const std::string busy_hint =
            ". Only one program can use the TDC board at a time: close the other one (the Dantagger app, or a Python "
            "script using Dantagger) and try again.";
        for (const auto& d : devices)
            if (d.serial == serial_ && (d.flags & kFtFlagsOpened) != 0)
                throw DeviceError("the TDC board (FT601 " + serial_ + ") is busy: another program has it open" + busy_hint);
        usb_urbs_ = options.usb_urb_count;
        usb_queue_ = options.usb_queue_buffers;
        if (const char* env = std::getenv("DANTAGGER_USB"); env && *env) {
            if (std::sscanf(env, "%d,%d", &usb_urbs_, &usb_queue_) != 2)
                throw DeviceError(std::string("DANTAGGER_USB must be URBS,QUEUE (e.g. 64,4096; 0,0 = the library defaults), not ") + env);
        }
        open_d3xx();
        session_ = std::make_unique<tdcctl::Session>(*d3xx_, tdcctl::SessionOptions{}, first_txn);
    }
    try {
        std::string reset_note;
        tdcctl::SyncReport sync;
        try {
            sync = session_->sync();   // ends a run an earlier process left behind
        } catch (const tdcctl::SessionError& e) {
            if (!e.silent()) throw;
            // Release 6 runs the FT601 at 50 MHz, releases 1-5 at 66.67 MHz:
            // an image paired with the other clock stays silent.
            const std::string clock_note = d3xx_ ? ". " + tdcctl::ft601_clock_note(d3xx_->fifo_clock()) : "";
            // DANTAGGER_NO_AUTO_USB_RESET=1 keeps a wedged link wedged for
            // tdcctl stall-probe (docs/investigations/link-stall/runbooks/STALL_DIAGNOSIS.md).
            const char* no_reset = std::getenv("DANTAGGER_NO_AUTO_USB_RESET");
            const bool reset_allowed = options.reset_usb_if_silent && !(no_reset && *no_reset && *no_reset != '0');
            if (!reset_allowed) {
                throw tdcctl::SessionError(e.what() + clock_note +
                                               (options.reset_usb_if_silent
                                                    ? ". Not reset automatically (DANTAGGER_NO_AUTO_USB_RESET is set): "
                                                      "run tdcctl stall-probe now (docs/investigations/link-stall/runbooks/STALL_DIAGNOSIS.md)"
                                                    : ""),
                                           true);
            }
            // Nothing at all came back: the USB link may be wedged (2026-12-10).
            // Release 5 still reads commands then and resets the FT601.
            const std::string first = e.what();
            try {
                reset_note = reset_and_reopen();
                sync = session_->sync();
            } catch (const std::exception& r) {
                throw DeviceError(first + ". Dantagger then sent RESET_USB (TDC firmware release 5 and later "
                                  "resets the FT601), but: " + r.what() + clock_note);
            }
            reset_note = "the board did not answer at first (its USB link may have been wedged): " + reset_note +
                         ", and the board answered after it";
        }
        note_response(sync.status);
        open_notes_.clear();
        if (!reset_note.empty()) open_notes_.push_back(reset_note);
        if (sync.status.fault_bits != 0)
            open_notes_.push_back("the FPGA reports, since its last reset: " + tdcctl::describe_faults(sync.status.fault_bits));
        if (sync.stale_frames != 0)
            open_notes_.push_back(std::to_string(sync.stale_frames) + " frames were waiting from before (a run still "
                                  "streaming, or late answers) and were discarded; the STOP ended any run");
        if (sync.discarded_bytes != 0)
            open_notes_.push_back(std::to_string(sync.discarded_bytes) + " bytes that were not frames were discarded");
        if (sync.attempts > 1)
            open_notes_.push_back("the board answered STOP only at attempt " + std::to_string(sync.attempts));
        if (const auto stalls = tdcctl::describe_stalls(sync.status.stall); !stalls.empty())
            open_notes_.push_back(stalls);
        if (const auto recovery = tdcctl::describe_stall_recovery(sync.status.stall); !recovery.empty())
            open_notes_.push_back(recovery);
        lifecycle(options);
    } catch (...) {
        session_.reset();
        if (d3xx_) d3xx_->close();
        throw;
    }
    open_ = true;
}

void TdcBackend::open_d3xx() {
    const std::string busy_hint =
        ". Only one program can use the TDC board at a time: close the other one (the Dantagger app, or a Python "
        "script using Dantagger) and try again.";
    const int urbs = usb_urbs_, queue = usb_queue_;
    usb_note_.clear();
    auto open_with = [&](int u, int q) {
        au2ft601::D3xxTransportOptions transport_options;
        // Refuses an FT601 that is not in the recorded 245-mode, one-channel
        // configuration at 66.67 MHz (releases 1-5) or 50 MHz (release 6)
        // before any byte is sent (as tdcctl).
        transport_options.allowed_fifo_clocks = {au2ft601::FifoClock::mhz66, au2ft601::FifoClock::mhz50};
        transport_options.in_urb_buffer_size = static_cast<std::uint32_t>(au2ft601::kFrameSize);
        transport_options.in_urb_count = static_cast<std::uint8_t>(std::clamp(u, 0, 255));
        transport_options.in_urb_buffer_count = static_cast<std::uint16_t>(std::clamp(q, 0, 65535));
        d3xx_ = std::make_unique<au2ft601::D3xxTransport>(transport_options);
        d3xx_->open_by_serial(serial_);
    };
    try {
        try {
            open_with(urbs, queue);
        } catch (const std::exception& e) {
            const std::string why = e.what();
            if ((urbs == 0 && queue == 0) || (why.find("URB") == std::string::npos && why.find("TransferParams") == std::string::npos))
                throw;
            d3xx_.reset();
            usb_note_ = "the driver refused " + std::to_string(urbs) + " URBs / " + std::to_string(queue) +
                        " queue buffers (" + why + "); using the library defaults";
            open_with(0, 0);
        }
    } catch (const std::exception& e) {
        d3xx_.reset();
        throw DeviceError(std::string("cannot open the TDC board (FT601 ") + serial_ + "): " + e.what() +
                          ". If another program has it open, that is the reason" + busy_hint);
    }
    {   // what is in effect, from the transport's report
        const std::string& info = d3xx_->session_info();
        std::smatch m;
        std::string effect = "USB buffering unknown";
        // Streaming uses Dantagger's own overlapped reads (the read mode); the
        // URB settings are FTDI's queue for the synchronous reads in between.
        if (std::regex_search(info, m, std::regex(R"(URB buffer (\d+) B, URB count (\d+), URB buffer count (\d+))")))
            effect = d3xx_->read_mode_text() + "; synchronous reads: " + m[2].str() + " x " +
                     std::to_string(std::stoi(m[1].str()) / 1024) + " KiB URBs, " + m[3].str() + " x " +
                     std::to_string(std::stoi(m[1].str()) / 1024) + " KiB library queue";
        usb_note_ = usb_note_.empty() ? effect : effect + " (" + usb_note_ + ")";
    }
    const auto speed = au2ft601::d3xx::usb_speed_for_serial(serial_);
    // The FT601's FIFO clock decides which TDC firmware can talk (releases
    // 1-5: 66.67 MHz, release 6: 50 MHz), so it is shown with the speed.
    usb_speed_ = (speed ? *speed + " Mb/s" : "unknown speed") + ", FT601 FIFO clock " +
                 au2ft601::fifo_clock_name(d3xx_->fifo_clock());
}

std::string TdcBackend::reset_and_reopen() {
    using Clock = std::chrono::steady_clock;
    if (fake_) {
        session_->reset_usb();
        const auto next = session_->next_transaction();
        if (fake_->wedged) throw DeviceError("the simulated FT601 was not reset: the simulated image is older than release 5");
        session_ = std::make_unique<tdcctl::Session>(*fake_, tdcctl::SessionOptions{}, next);
        return "RESET_USB reset the (simulated) FT601";
    }
    // The FT601 leaves USB about 1 ms after the FPGA reads RESET_USB (10 ms
    // reset pulse) and enumerates again as a new USB device: a new sysfs
    // device number tells that it really happened.
    const auto id_before = au2ft601::d3xx::usb_device_id_for_serial(serial_);
    session_->reset_usb();
    const auto next = session_->next_transaction();
    const std::uint8_t fifo_clock = d3xx_ ? d3xx_->fifo_clock() : 0xFF;
    session_.reset();
    if (d3xx_) d3xx_->close();
    d3xx_.reset();
    const auto start = Clock::now();
    const auto waited = [&] { return std::chrono::duration<double>(Clock::now() - start).count(); };
    constexpr double kComeBackSeconds = 10.0;
    bool back = false;
    while (waited() < kComeBackSeconds) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const auto id = au2ft601::d3xx::usb_device_id_for_serial(serial_);
        if (!id) continue;                                    // gone (or not yet back)
        if (id_before && *id == *id_before) continue;         // still the old device: not reset (yet)
        if (!id_before && waited() < 3.0) continue;           // no sysfs id before: give it time
        back = true;
        break;
    }
    if (!back) {
        if (id_before && au2ft601::d3xx::usb_device_id_for_serial(serial_) == id_before)
            throw DeviceError("the FT601 did not reset (it stayed on USB for " + std::to_string(int(kComeBackSeconds)) +
                              " s after RESET_USB): the FPGA image is older than TDC firmware release 5, or the FPGA is "
                              "not reading commands. Unplug and replug the Ft+ USB cable. " +
                              tdcctl::ft601_clock_note(fifo_clock));
        throw DeviceError("the FT601 did not come back on USB within " + std::to_string(int(kComeBackSeconds)) +
                          " s of RESET_USB; unplug and replug the Ft+ USB cable");
    }
    // The D3XX driver may need a moment after enumeration.
    std::string last_error;
    for (int attempt = 0; attempt < 10; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(attempt == 0 ? 200 : 500));
        try {
            open_d3xx();
            last_error.clear();
            break;
        } catch (const std::exception& e) {
            last_error = e.what();
        }
    }
    if (!last_error.empty()) throw DeviceError("after RESET_USB the FT601 came back on USB but " + last_error);
    session_ = std::make_unique<tdcctl::Session>(*d3xx_, tdcctl::SessionOptions{}, next);
    char buf[96];
    std::snprintf(buf, sizeof buf, "RESET_USB reset the FT601 (back on USB after %.1f s, %s)", waited(), usb_speed_.c_str());
    return buf;
}

std::string TdcBackend::reset_usb() {
    const auto design = last_status().design_version;
    if (design != 0 && design != tdcctl::kDesignVersionR5 && design != tdcctl::kDesignVersionR6)
        throw DeviceError(release_name(design) + " has no RESET_USB (TDC firmware release 5 and later): unplug and replug "
                          "the Ft+ USB cable to reset the FT601");
    if (!open_) throw DeviceError("the TDC board is not open");
    std::string text;
    try {
        text = reset_and_reopen();
        const auto sync = session_->sync();
        note_response(sync.status);
    } catch (...) {
        // Unusable now: close() must not talk to it.
        open_ = false;
        session_.reset();
        if (d3xx_) d3xx_->close();
        d3xx_.reset();
        throw;
    }
    if (const auto recovery = tdcctl::describe_stall_recovery(last_status().stall); !recovery.empty())
        text += "; " + recovery;
    return text;
}

TdcBackend::~TdcBackend() { close(); }

void TdcBackend::close() {
    if (!open_) return;
    open_ = false;
    try {
        lclkin_off();
    } catch (...) {
    }
    session_.reset();
    if (d3xx_) d3xx_->close();
    d3xx_.reset();
}

std::string TdcBackend::model() const {
    return "Dantagger TDC (TDC-GPX2, " + release_name(last_status().design_version) + ")";
}

// One state file per firmware release (power cycles bring back release 1 from
// flash while release 2 is tested from RAM: neither may overwrite the other's
// calibration).  Release 1 keeps SDE/Dantagger's name.
std::string TdcBackend::state_path() const {
    // One file per LVDS receive path: release 1, and releases 2 and 3 (release
    // 3 adds compact records only; its calibration is release 2's).
    const bool r2 = last_status().lvds.timing.release2();
    return state_dir_ + "/" + serial_ + (r2 ? ".release2.json" : ".json");
}

tdcctl::Response TdcBackend::last_status() const {
    std::lock_guard<std::mutex> lock(state_mu_);
    return last_;
}

void TdcBackend::note_response(const tdcctl::Response& r) {
    std::lock_guard<std::mutex> lock(state_mu_);
    last_ = r;
}

tdcctl::Response TdcBackend::refresh() {
    const auto r = session_->status();
    note_response(r);
    return r;
}

tdcctl::GpxConfig TdcBackend::policy_config() {
    const auto st = last_status();
    const auto cache = read_cache(state_path());   // release 2: SDR or DDR as the last calibration
    try {
        return policy_gpx_config(st.lvds.timing, refclk_hz_, high_resolution_, ref_override_, stop_override_,
                                 cache.valid ? cache.ddr : true, channel_combine_);
    } catch (const std::exception& e) {
        throw DeviceError(std::string("GPX2 frame: ") + e.what());
    }
}

void TdcBackend::configure_gpx(const tdcctl::GpxConfig& config) {
    const auto r = session_->gpx_configure(config.bytes());
    note_response(r);
    if (r.status != Status::ok)
        throw DeviceError("GPX_CONFIGURE failed: " + tdcctl::status_name(r.status) + ", " +
                          tdcctl::describe_gpx_error(r.gpx.last_error));
    if (!r.gpx.verified() || !r.gpx.measuring()) throw DeviceError("the GPX2 configuration did not verify");
}

void TdcBackend::lclkin_off() {
    const auto st = refresh();
    if (!st.lvds.lclkin_enabled()) return;
    const auto r = session_->lvds_set(false, st.lvds.divider_code(), st.lvds.bit_phase(), st.lvds.sdo_taps, st.lvds.frame_taps);
    note_response(r);
    require_ok(r, "LVDS_SET (LCLKIN off)");
}

bool TdcBackend::set_up() {
    const auto st = last_status();
    return calibrated_per_cache(st, read_cache(state_path())) && st.gpx.verified() && st.gpx.measuring() &&
           !st.gpx.test_pattern() && st.lvds.format_valid && tdcctl::capture_problem(st, refclk_hz_).empty();
}

void TdcBackend::record_calibration(const std::string& note) {
    const auto st = refresh();
    write_cache(state_path(), st.lvds, note + " " + now_text());
}

std::string TdcBackend::run_setup(bool force_calibrate) {
    const auto st = refresh();
    const auto cache = read_cache(state_path());
    const bool calibrated = !force_calibrate && calibrated_per_cache(st, cache);
    const auto config = policy_config();
    const auto wanted = config.bytes();
    const bool configured = st.gpx.configured() && st.gpx.verified() && st.gpx.measuring() && !st.gpx.test_pattern() &&
                            st.gpx.written == wanted && st.lvds.format_valid;
    std::string message;
    if (!calibrated) {
        tdcctl::CalibrationOptions co;
        // The LCLKIN rate of the last successful calibration (a fallback chosen in the app stays chosen).
        co.divider_code = cache.valid && st.lvds.timing.release2() ? std::clamp(cache.divider, 0, 3) : 0;
        const auto result = session_->calibrate(config, co);
        refresh();
        if (!result.success) throw DeviceError("LVDS calibration of the TDC board failed: " + result.message);
        record_calibration("calibrated by Dantagger");
        setup_action_ = "calibrated";
        char buf[200];
        std::snprintf(buf, sizeof buf, "LCLKIN %.4g MHz, bit phase %d, phase step %d, error-free window %.0f ps of %.0f ps",
                      st.lvds.timing.lclkin_mhz(co.divider_code), result.chosen_bit_phase, result.chosen_phase,
                      result.good_width_ps, result.bit_ps);
        message = "TDC-GPX2 configured (" + tdcctl::describe_gpx_config(wanted) + "), LVDS calibrated (" + buf + ")";
    } else if (!configured) {
        configure_gpx(config);
        setup_action_ = "configured";
        message = "board still calibrated (phase step " + std::to_string(st.lvds.phase_step()) +
                  "); TDC-GPX2 configuration applied";
    } else {
        setup_action_ = "skipped";
        message = "board already configured and calibrated (phase step " + std::to_string(st.lvds.phase_step()) +
                  "): setup skipped";
    }
    lclkin_off();
    return message;
}

void TdcBackend::lifecycle(const TdcOptions& options) {
    if (options.setup == SetupMode::none) {
        lclkin_off();
        // Keep what the board does (a later "Set up the board" keeps the mode).
        if (current_pulse_width()) channel_combine_ = kPulseWidthCombine;
        setup_action_ = "none";
        setup_message_ = set_up() ? "board configured and calibrated" : "board not set up (configure and calibrate it)";
        return;
    }
    const auto first = run_setup(options.recalibrate);
    setup_message_ = setup_action_ == "calibrated" ? "first open since the board was plugged in: " + first : first;
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------
double TdcBackend::set_trigger(int channel, double volts) {
    std::uint16_t code;
    try {
        code = tdcctl::threshold_code(volts);
    } catch (const tdcctl::ArgumentError& e) {
        throw std::invalid_argument(e.what());
    }
    std::array<std::uint16_t, kNumChannels> codes{};
    codes[static_cast<std::size_t>(channel - 1)] = code;
    const auto r = session_->thresholds(1U << (channel - 1), codes);
    note_response(r);
    require_ok(r, "SET_THRESHOLDS");
    return tdcctl::threshold_volts(r.board.dac_codes[static_cast<std::size_t>(channel - 1)]);
}

double TdcBackend::set_hysteresis(int channel, double ohms) {
    std::uint16_t wiper;
    try {
        wiper = tdcctl::wiper_code(ohms);
    } catch (const tdcctl::ArgumentError& e) {
        throw std::invalid_argument(e.what());
    }
    std::array<std::uint16_t, kNumChannels> wipers{};
    wipers[static_cast<std::size_t>(channel - 1)] = wiper;
    const auto r = session_->hysteresis(1U << (channel - 1), wipers);
    note_response(r);
    require_ok(r, "SET_HYSTERESIS");
    return tdcctl::wiper_ohms(r.board.wiper(channel - 1));
}

double TdcBackend::current_trigger(int channel) {
    return tdcctl::threshold_volts(last_status().board.dac_codes[static_cast<std::size_t>(channel - 1)]);
}

double TdcBackend::current_hysteresis(int channel) { return tdcctl::wiper_ohms(last_status().board.wiper(channel - 1)); }

int TdcBackend::current_resolution() { return resolution_factor(last_status().gpx.written[1] >> 6U); }

void TdcBackend::set_resolution(int factor) {
    high_resolution_ = factor == 1 ? 0 : factor == 2 ? 1 : 2;
    configure_gpx(policy_config());
}

bool TdcBackend::current_pulse_width() {
    return ((last_status().gpx.written[1] >> 4U) & 3U) == kPulseWidthCombine;
}

void TdcBackend::set_pulse_width(bool on, timestamp_t max_width_ps) {
    if (max_width_ps <= 0 || max_width_ps > kMaxMaxPulseWidthPs)
        throw std::invalid_argument("the max pulse width must be > 0 and at most 100 ms");
    const int combine = on ? kPulseWidthCombine : 0;
    if (on) {   // refuse before touching the board if the frame cannot hold such pulses
        tdcctl::Response probe = last_status();
        const auto config = policy_gpx_config(probe.lvds.timing, refclk_hz_, high_resolution_, ref_override_, stop_override_,
                                              probe.lvds.format_valid ? probe.lvds.ddr : true, combine);
        probe.gpx.written = config.bytes();
        probe.lvds.format_valid = true;
        probe.lvds.ref_bits = config.ref_index_bits;
        probe.lvds.stop_bits = config.stop_bits;
        probe.lvds.ddr = config.ddr;
        if (const auto problem = pulse_width_problem(probe, refclk_hz_, max_width_ps); !problem.empty())
            throw std::invalid_argument(problem);
    }
    max_pulse_width_ps_ = max_width_ps;
    const int before = channel_combine_;
    channel_combine_ = combine;
    if (current_pulse_width() == on && before == combine) return;   // the board already has it
    try {
        configure_gpx(policy_config());
    } catch (...) {
        channel_combine_ = before;
        throw;
    }
}

timestamp_t TdcBackend::min_deadtime() const {
    // GPX2 minimum pulse-to-pulse spacing tPPS (datasheet v1-03).
    const int code = last_status().gpx.written[1] >> 6U;
    return code == 0 ? 20'000 : code == 1 ? 50'000 : 100'000;
}

double TdcBackend::readout_limit() const { return readout_limit_of(last_status()); }

std::string TdcBackend::info() {
    const auto st = last_status();
    std::ostringstream o;
    o << "TDC board " << serial_ << " (USB " << usb_speed_ << "), " << release_name(st.design_version) << "\n";
    if (d3xx_) o << "  USB: " << usb_note_ << "\n";
    o << "  setup: " << setup_message_ << "\n";
    o << "  GPX2: " << tdcctl::describe_gpx_config(st.gpx.written) << "\n";
    if (((st.gpx.written[1] >> 4U) & 3U) == kPulseWidthCombine)
        o << "  pulse-width mode: inputs 1 and 2 on both edges (channels 1, 2 rising; -1, -2 falling), inputs 3 and 4 "
             "off; pulses up to "
          << static_cast<double>(max_pulse_width_ps_) * 1e-6 << " us\n";
    o << "  capture: " << describe_capture(st) << "\n";
    o << "  records: " << describe_records(st, compact_mode_) << "\n";
    o << "  clock ratio " << decoder_.ratio() << " (+-" << decoder_.ratio_uncertainty() << ")\n";
    const auto& s = decoder_.stats();
    o << "  decoded " << s.events << " events, " << s.markers << " markers, FPGA dropped " << s.dropped
      << ", re-anchors " << s.reanchors << ", corrupt " << s.corrupt << "\n";
    return o.str();
}

// ---------------------------------------------------------------------------
// Taps
// ---------------------------------------------------------------------------
void TdcBackend::add_tap(const std::shared_ptr<RecordTap>& tap) {
    std::lock_guard<std::mutex> lock(tap_mu_);
    taps_.push_back({tap, false});
}

void TdcBackend::remove_tap(const RecordTap* tap) {
    std::lock_guard<std::mutex> lock(tap_mu_);
    taps_.erase(std::remove_if(taps_.begin(), taps_.end(), [&](const TapEntry& e) { return e.tap.get() == tap; }),
                taps_.end());
}

RunInfo TdcBackend::make_run_info(const tdcctl::Response& st) const {
    RunInfo i;
    i.design_version = st.design_version;
    i.refclk_hz = refclk_hz_;
    i.divisions = tdcctl::gpx_divisions(st.gpx.written);
    i.ref_bits = st.lvds.ref_bits;
    i.stop_bits = st.lvds.stop_bits;
    i.ddr = st.lvds.ddr;
    i.high_resolution = st.gpx.written[1] >> 6U;
    i.coarse_tick_ns = st.lvds.timing.coarse_tick_ns;
    i.lclkin_mhz = st.lvds.lclkin_mhz();
    i.bit_phase = st.lvds.bit_phase();
    i.lvds_phase = st.lvds.phase_step();
    i.gpx_registers = st.gpx.written;
    i.channel_combine = static_cast<int>((st.gpx.written[1] >> 4U) & 3U);
    i.max_pulse_width_ps = i.channel_combine == kPulseWidthCombine ? max_pulse_width_ps_ : 0;
    for (int c = 0; c < kNumChannels; ++c) {
        i.trigger_v[static_cast<std::size_t>(c)] = tdcctl::threshold_volts(st.board.dac_codes[static_cast<std::size_t>(c)]);
        i.hysteresis_ohm[static_cast<std::size_t>(c)] = tdcctl::wiper_ohms(st.board.wiper(c));
    }
    return i;
}

void TdcBackend::flush_taps(bool final_flush) {
    std::lock_guard<std::mutex> lock(tap_mu_);
    if (!tap_buf_.empty()) {
        const bool starts_run = (tap_buf_.front() >> 63) != 0 && ((tap_buf_.front() >> 60) & 7U) == 0;
        const std::uint64_t synthetic_start = (std::uint64_t{1} << 63) | (tap_buf_coarse_ & ((std::uint64_t{1} << 48) - 1));
        for (auto& e : taps_) {
            if (!e.joined) {
                e.tap->run_started(run_info_);
                if (!starts_run) e.tap->records(&synthetic_start, 1);
                e.joined = true;
            }
            e.tap->records(tap_buf_.data(), tap_buf_.size());
        }
        tap_buf_.clear();
    }
    (void)final_flush;
}

// ---------------------------------------------------------------------------
// Streaming
// ---------------------------------------------------------------------------
void TdcBackend::run(Engine& engine, const std::function<bool()>& should_stop) {
    if (!open_) throw DeviceError("the TDC board is closed");
    const auto st = refresh();
    if (!st.gpx.verified() || !st.gpx.measuring() || !st.lvds.format_valid)
        throw DeviceError("the TDC-GPX2 is not configured and calibrated: set the board up first (the app's Setup "
                          "button, or reopen it from Python)");
    if (st.gpx.test_pattern()) throw DeviceError("the TDC-GPX2 is sending its LVDS test pattern: configure it without");
    if (const auto problem = tdcctl::capture_problem(st, refclk_hz_); !problem.empty()) throw DeviceError(problem);
    if (const auto problem = pulse_width_problem(st, refclk_hz_, max_pulse_width_ps_); !problem.empty())
        throw DeviceError(problem);
    const bool pulse_width = ((st.gpx.written[1] >> 4U) & 3U) == kPulseWidthCombine;
    const bool compact = run_uses_compact(st, compact_mode_);
    {
        DecoderConfig dc;
        dc.divisions = tdcctl::gpx_divisions(st.gpx.written);
        const double lsb = 1e12 / (refclk_hz_ * static_cast<double>(dc.divisions));
        if (std::fabs(lsb - std::round(lsb)) > 1e-6 || lsb < 0.5)
            throw DeviceError("the GPX2 LSB is not a whole number of picoseconds (" + std::to_string(lsb) + " ps)");
        dc.lsb_ps = static_cast<timestamp_t>(std::llround(lsb));
        dc.ref_bits = st.lvds.ref_bits;
        dc.stop_bits = st.lvds.stop_bits;
        dc.coarse_ps = static_cast<timestamp_t>(std::llround(st.lvds.timing.coarse_tick_ns * 1000.0));
        dc.latency_spread_ps = static_cast<timestamp_t>(
            std::llround(tdcctl::max_result_latency_us(st.lvds.timing, st.lvds.divider_code(), st.lvds.ddr,
                                                       dc.ref_bits + dc.stop_bits, st.gpx.written[1] >> 6U) * 1e6));
        // Compact events carry the last marker's coarse time: up to one TIME
        // period plus the FPGA's 8-cycle hold early.
        if (compact) dc.coarse_uncertainty_ps = static_cast<timestamp_t>(tdcctl::kTimeMarkTicks + 16) * dc.coarse_ps;
        if (pulse_width) dc.hold_ps = max_pulse_width_ps_;
        decoder_.set_config(dc);
    }
    engine.set_saturation_limit(readout_limit_of(st));
    {
        std::lock_guard<std::mutex> lock(tap_mu_);
        run_info_ = make_run_info(st);
        run_info_.record_format = compact ? 2 : 1;
        run_info_.coarse_uncertainty_ticks = compact ? tdcctl::kTimeMarkTicks + 16 : 0;
        in_run_ = true;
        for (auto& e : taps_) e.joined = false;
    }
    tap_buf_.clear();

    tdcctl::LclkinScope lclk(*session_, true);
    decoder_.begin_run();
    const auto dropped_before = decoder_.stats().dropped;
    const auto late_before = decoder_.stats().late;
    const std::uint64_t push_ticks = static_cast<std::uint64_t>(1e6 / st.lvds.timing.coarse_tick_ns);   // 1 ms

    // Two threads (user, 2026-10-22): this one only receives (USB reads, frame
    // checks) and hands each read's records to the decode thread, which runs
    // the taps, the record decoder and the chunks for the engine (whose own
    // thread merges and measures).  A slow decoder fills the queue first; only
    // a full queue (256 MB) makes the receiver wait.
    RecordQueue queue(kRecordQueueBytes);
    std::atomic<bool> decode_failed{false};
    std::string decode_error;
    // Tags behind the watermark (pulse-width mode: a pulse longer than the
    // max pulse width) are reported while the run goes on, at most once a second.
    std::uint64_t late_reported = late_before;
    std::chrono::steady_clock::time_point late_warned{};
    auto report_late = [&](bool final_report) {
        const std::uint64_t late = decoder_.stats().late;
        if (late == late_reported) return;
        const auto now = std::chrono::steady_clock::now();
        if (!final_report && now - late_warned < std::chrono::seconds(1)) return;
        char why[300] = "";
        if (pulse_width)
            std::snprintf(why, sizeof why,
                          " (pulse-width mode: pulses longer than the max pulse width of %g us? Raise it: Python "
                          "setPulseWidthMode(True, max_pulse_width), app: longest pulse. Widths measured meanwhile are "
                          "too short)",
                          static_cast<double>(max_pulse_width_ps_) * 1e-6);
        engine.log().push("late", std::to_string(late - late_reported) +
                                      " tags arrived later than the decoder allowed and were moved forward in time" + why);
        late_reported = late;
        late_warned = now;
    };
    std::thread decode_thread([&] {
        set_thread_name("dt-decode");
        RawChunk chunk;
        std::size_t chunk_events = 0;
        std::uint64_t last_push_coarse = 0;
        bool have_taps = false;
        auto push = [&] {
            report_late(false);
            chunk.watermark = decoder_.watermark();
            engine.push(std::move(chunk));
            chunk = RawChunk{};
            chunk.watermark = decoder_.watermark();
            chunk_events = 0;
            last_push_coarse = decoder_.coarse();
            {
                std::lock_guard<std::mutex> lock(tap_mu_);
                have_taps = !taps_.empty();
            }
            if (!tap_buf_.empty()) flush_taps(false);
        };
        {
            std::lock_guard<std::mutex> lock(tap_mu_);
            have_taps = !taps_.empty();
        }
        std::vector<std::uint64_t> block;
        while (queue.pop(block)) {
            if (decode_failed.load(std::memory_order_relaxed)) continue;   // drain: the receiver is stopping the run
            for (const std::uint64_t raw : block) {
                if (have_taps) {
                    if (tap_buf_.empty()) tap_buf_coarse_ = decoder_.coarse();
                    tap_buf_.push_back(raw);
                }
                const auto before = decoder_.stats().events;
                try {
                    decoder_.feed(raw, chunk);
                } catch (const std::exception& e) {
                    decode_error = e.what();
                    decode_failed.store(true);
                    break;
                }
                chunk_events += decoder_.stats().events - before;
                if (chunk.run_begin || chunk_events >= 32768 || decoder_.coarse() - last_push_coarse >= push_ticks) push();
            }
        }
        if (decoder_.run_started()) {
            chunk.run_end = true;
            chunk.watermark = decoder_.watermark();
            engine.push(std::move(chunk));
        }
        flush_taps(true);
    });

    std::vector<std::uint64_t> block;
    auto sink = [&](const std::uint64_t* raw, std::size_t n) { block.insert(block.end(), raw, raw + n); };
    std::atomic<bool> abort{false};
    auto progress = [&](const tdcctl::StreamProgress&) {   // after every USB read
        if (!block.empty()) {
            queue.push(std::move(block));
            block = {};
        }
        if (should_stop() || decode_failed.load()) abort.store(true);
    };
    tdcctl::StreamRequest request;
    request.compact = compact;
    tdcctl::StreamResult result;
    try {
        result = session_->stream_batches(request, sink, progress, &abort);
    } catch (...) {
        queue.close();
        decode_thread.join();
        throw;
    }
    if (!block.empty()) queue.push(std::move(block));
    queue.close();
    decode_thread.join();
    RunEnd end;
    end.pass = result.pass;
    end.failure = result.failure;
    end.records = result.records;
    if (result.final_response) {
        note_response(*result.final_response);
        end.fpga_dropped = result.final_response->stream.dropped;
    }
    {
        std::lock_guard<std::mutex> lock(tap_mu_);
        for (auto& e : taps_)
            if (e.joined) {
                e.tap->run_ended(end);
                e.joined = false;
            }
        in_run_ = false;
    }
    const bool failed = !result.pass || !decode_error.empty();
    // After a failure the board may not answer these either; their error must
    // not replace the run's own (2026-12-08: a failed run was reported only as
    // "no response ... within 3000 ms" from the STATUS that switches LCLKIN off).
    std::string cleanup_error;
    try {
        lclk.off();
        refresh();
    } catch (const std::exception& e) {
        if (!failed) throw;
        cleanup_error = e.what();
    }
    if (result.final_response) {
        const std::uint64_t fpga_dropped = result.final_response->stream.dropped;
        const std::uint64_t marked = decoder_.stats().dropped - dropped_before;
        if (fpga_dropped > marked)
            engine.log().push("overflow", "the FPGA reports " + std::to_string(fpga_dropped) +
                                              " events dropped in this run, more than its OVERFLOW markers counted (" +
                                              std::to_string(marked) + "; markers saturate at 4095 each)");
    }
    report_late(true);
    if (result.compact_invalid > 0)
        engine.log().push("compact", std::to_string(result.compact_invalid) +
                                         " events had a stop result the compact format cannot carry (>= 258048) and "
                                         "were dropped by the FPGA: LVDS sampling errors? (recalibrate)");
    if (result.lost_frames > 0)
        engine.log().push("lost_frames",
                          std::to_string(result.lost_frames) + " DATA frame(s) (" + std::to_string(result.lost_records) +
                              " records) sent by the FPGA never reached this computer (DANTAGGER_READ_MODE=nocancel "
                              "experiment); the run went on, each gap marked as an overflow" +
                              (result.resync_dropped > 0 ? ", and " + std::to_string(result.resync_dropped) +
                                                               " events after the gaps were dropped until the time "
                                                               "context was restored"
                                                         : std::string()));
    if (failed) {
        char when[96];
        std::snprintf(when, sizeof when, " (after %.1f s, %llu DATA frames)", result.seconds,
                      static_cast<unsigned long long>(result.frames));
        std::string text = !decode_error.empty() ? "bad record stream from the TDC board" + std::string(when) + ": " + decode_error
                                                 : "streaming from the TDC board failed" + std::string(when) + ": " + result.failure;
        if (!decode_error.empty() && !result.failure.empty()) text += "; the run also failed: " + result.failure;
        if (!result.recovery.empty()) text += ". Then " + result.recovery;
        if (!cleanup_error.empty()) text += ". Then switching LCLKIN off failed: " + cleanup_error;
        throw DeviceError(text);
    }
}

}  // namespace dt
