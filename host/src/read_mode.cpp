#include "read_mode.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace au2ft601 {

ReadMode parse_read_mode(const char* text) {
    if (text == nullptr || *text == '\0' || std::strcmp(text, "default") == 0) return ReadMode::nocancel;
    if (std::strcmp(text, "legacy") == 0) return ReadMode::legacy;
    if (std::strcmp(text, "stress") == 0) return ReadMode::stress;
    if (std::strcmp(text, "nocancel") == 0) return ReadMode::nocancel;
    throw std::invalid_argument(std::string("DANTAGGER_READ_MODE must be default, legacy, stress or nocancel, not '") + text +
                                "'");
}

ReadMode read_mode_from_environment() { return parse_read_mode(std::getenv("DANTAGGER_READ_MODE")); }

const char* read_mode_name(ReadMode mode) {
    switch (mode) {
    case ReadMode::stress: return "stress";
    case ReadMode::nocancel: return "nocancel";
    case ReadMode::legacy: return "legacy";
    default: return "unknown";
    }
}

unsigned read_mode_min_urb_count(ReadMode mode) {
    if (mode == ReadMode::nocancel) return kNocancelDepth;
    return mode == ReadMode::stress ? kStressDepth : 0U;
}

ReadPlan plan_reads(ReadMode mode, std::size_t requested_bytes, unsigned requested_depth, unsigned urb_count,
                    std::size_t frame_bytes) {
    ReadPlan p;
    p.mode = mode;
    p.min_urb_count = read_mode_min_urb_count(mode);
    switch (mode) {
    case ReadMode::legacy:
        p.read_bytes = requested_bytes;
        p.depth = std::min(requested_depth, urb_count);
        break;
    case ReadMode::stress:
        p.read_bytes = requested_bytes;
        p.depth = std::min(kStressDepth, urb_count);
        p.pipe_timeout_ms = kStressPipeTimeoutMs;
        p.stagger_us = p.depth > 1 ? kD3xxExpiryUs / p.depth : 0;
        break;
    case ReadMode::nocancel:
        p.read_bytes = frame_bytes;
        p.depth = std::min(kNocancelDepth, urb_count);
        p.pipe_timeout_ms = 0;
        p.poll = true;
        break;
    }
    return p;
}

namespace {
std::string kib(std::size_t bytes) {
    char b[32];
    if (bytes % 1024 == 0) std::snprintf(b, sizeof b, "%zu KiB", bytes / 1024);
    else std::snprintf(b, sizeof b, "%zu B", bytes);
    return b;
}
}  // namespace

std::string describe_read_mode(ReadMode mode, unsigned urb_count, std::size_t session_bytes, unsigned session_depth,
                               std::size_t frame_bytes) {
    const auto p = plan_reads(mode, session_bytes, session_depth, urb_count, frame_bytes);
    std::string s = std::string("read mode ") + read_mode_name(mode) + ": up to " + std::to_string(p.depth) + " x " +
                    kib(p.read_bytes) + " streaming reads";
    switch (mode) {
    case ReadMode::legacy:
        s += ", D3XX's own expiry (~100 ms)";
        break;
    case ReadMode::stress:
        s += ", submitted " + std::to_string(p.stagger_us) + " us apart, pipe timeout " +
             std::to_string(p.pipe_timeout_ms) + " ms (stall trigger test: many reads ended part-filled)";
        break;
    case ReadMode::nocancel:
        s += " (one frame each), pipe timeout 0 (none), polled";
        break;
    }
    return s;
}

void ReadStats::add(bool ok, bool timeout, std::size_t got, std::size_t requested, double lifetime_ms, double now_s) {
    if (reads() == 0) first_s = now_s;
    last_s = now_s;
    bytes += got;
    if (ok && got >= requested && requested != 0) {
        ++full;
    } else if ((ok || timeout) && got != 0) {
        ++part;
        if (part_lifetimes_ms.size() < 20000) part_lifetimes_ms.push_back(static_cast<float>(lifetime_ms));
    } else if (ok || timeout) {
        ++empty;
        if (empty_lifetimes_ms.size() < 20000) empty_lifetimes_ms.push_back(static_cast<float>(lifetime_ms));
    } else {
        ++errors;
    }
}

double median_ms(std::vector<float> values) {
    if (values.empty()) return 0.0;
    const auto mid = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), mid, values.end());
    return *mid;
}

std::string ReadStats::text() const {
    const double span = last_s - first_s;
    char b[512];
    std::snprintf(b, sizeof b,
                  "reads: %llu full, %llu ended part-filled (%.1f/s), %llu ended empty (%.1f/s), %llu errors; %.1f MB",
                  static_cast<unsigned long long>(full), static_cast<unsigned long long>(part),
                  span > 0 ? static_cast<double>(part) / span : 0.0, static_cast<unsigned long long>(empty),
                  span > 0 ? static_cast<double>(empty) / span : 0.0, static_cast<unsigned long long>(errors),
                  static_cast<double>(bytes) / 1e6);
    std::string s = b;
    if (filled_at_end) s += "; " + std::to_string(filled_at_end) + " ended at the teardown by frames asked for";
    if (stuck_at_end) s += "; " + std::to_string(stuck_at_end) + " never ended (left to close)";
    if (cleanup_failed) s += "; USB read cleanup failed";
    if (!empty_lifetimes_ms.empty()) {
        std::snprintf(b, sizeof b, "; empty reads lived %.1f ms (median)", median_ms(empty_lifetimes_ms));
        s += b;
    }
    if (!part_lifetimes_ms.empty()) {
        std::snprintf(b, sizeof b, ", part-filled %.1f ms (median)", median_ms(part_lifetimes_ms));
        s += b;
    }
    return s;
}

}  // namespace au2ft601
