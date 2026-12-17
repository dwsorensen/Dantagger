#pragma once

// Streaming read modes for the link-stall trigger test (2026-12-15).
//
// The lab PC diagnosis (TDC_Firmware project_1/results/2026-12-15-release6-stall)
// found the FT601's IN read session stuck, cleared by FT_AbortPipe, while D3XX
// ended a part-filled 256 KiB read about 33 times a second (78 reads ended
// early per second in all).  Hypothesis: one of those early endings eventually
// leaves the read session stuck.  DANTAGGER_READ_MODE chooses how streaming
// reads are made, to test it:
//
//   legacy    as before: up to 8 reads of 256 KiB, D3XX's own expiry (~100 ms);
//   stress    64 reads of 256 KiB, submitted staggered over 100 ms so one ends
//             about every 1.6 ms, pipe timeout 10 ms: many more part-filled
//             reads ended early (the stall should come much sooner);
//   nocancel  default: four one-frame reads, pipe timeout 0 (none), polled so the
//             session watchdog remains active. Verify on idle with read-test.
// Submit-to-reap times include blocking in the SDK and time spent waiting
// for older reads. They do not directly measure the USB timeout.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace au2ft601 {

enum class ReadMode { legacy, stress, nocancel };

// "default" (or unset / empty) -> nocancel, also "legacy", "stress", "nocancel"; anything else
// throws std::invalid_argument naming the accepted values.
ReadMode parse_read_mode(const char* text);
// DANTAGGER_READ_MODE.
ReadMode read_mode_from_environment();
const char* read_mode_name(ReadMode mode);

// What a mode does to the streaming reads a session asks for.
struct ReadPlan {
    ReadMode mode{ReadMode::nocancel};
    std::size_t read_bytes{0};
    unsigned depth{0};
    int pipe_timeout_ms{-1};          // -1: leave D3XX's setting alone
    bool poll{false};                 // FT_GetOverlappedResult(bWait = FALSE) + short sleeps
    std::uint32_t stagger_us{0};      // between the first submissions
    unsigned min_urb_count{0};        // bURBCount needed (set before FT_Create)
};

constexpr unsigned kStressDepth = 64;
// The bundled Linux D3XX 1.1.8 uses the OUT count (default 8) for its IN
// slot limit. With no expiry, exceeding it before START deadlocks submission.
constexpr unsigned kNocancelDepth = 4;
constexpr int kStressPipeTimeoutMs = 10;
constexpr std::uint32_t kD3xxExpiryUs = 100000;   // D3XX's own end of an overlapped read (2026-09-23)
// FTDI's documented default pipe timeout (AN_379), restored after streaming
// in the modes that change it (Linux D3XX has no FT_GetPipeTimeout).
constexpr int kDocumentedPipeTimeoutMs = 5000;

// The mode's minimum URB count (for FT_SetTransferParams before FT_Create).
unsigned read_mode_min_urb_count(ReadMode mode);
// requested_*: what the session asks (8 x 256 KiB); urb_count: effective
// bURBCount; frame_bytes: one frame (4096).
ReadPlan plan_reads(ReadMode mode, std::size_t requested_bytes, unsigned requested_depth, unsigned urb_count,
                    std::size_t frame_bytes);
// One line: "read mode stress: 64 x 256 KiB streaming reads, ...".
std::string describe_read_mode(ReadMode mode, unsigned urb_count, std::size_t session_bytes, unsigned session_depth,
                               std::size_t frame_bytes);

// How the overlapped reads of a streaming session ended (D3XX API view:
// FT_OK with all bytes, FT_OK with fewer = ended part-filled, FT_TIMEOUT with
// none = ended empty), and how long each lived from submit to reap.
struct ReadStats {
    std::uint64_t full{0};
    std::uint64_t part{0};      // ended early with some bytes
    std::uint64_t empty{0};     // ended early with none
    std::uint64_t errors{0};
    bool cleanup_failed{false};       // IN abort or timeout restoration failed
    std::uint64_t stuck_at_end{0};     // reads that never ended at the teardown (nocancel; left to close)
    std::uint64_t filled_at_end{0};    // reads ended by the frames asked for at the teardown (nocancel)
    std::uint64_t bytes{0};
    double first_s{0}, last_s{0};      // steady-clock seconds of the first / last reap
    std::vector<float> empty_lifetimes_ms;   // first 20000
    std::vector<float> part_lifetimes_ms;    // first 20000

    // ok: FT_OK; timeout: FT_TIMEOUT; else error.
    void add(bool ok, bool timeout, std::size_t bytes, std::size_t requested, double lifetime_ms, double now_s);
    std::uint64_t reads() const { return full + part + empty + errors; }
    // "reads: 120 full, 33 ended part-filled (3.3/s), ...; empty reads lived 100 ms (median)".
    std::string text() const;
};

// Median of a list (0 when empty).
double median_ms(std::vector<float> values);

}  // namespace au2ft601
