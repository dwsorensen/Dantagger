#pragma once

// USB transfer trace for diagnosing the TDC link stall (2026-12-14).
//
// When the environment variable DANTAGGER_USB_TRACE names a directory, every
// D3xxTransport keeps the last `capacity` transfer events (FTDI D3XX calls and
// their results, with wall-clock times) in memory and writes them to a file
// in that directory:
//   - once per gap, when pipelined reads have returned no bytes for 1 s after
//     bytes had been flowing (the moment of a stall, or the end of a run);
//   - before nocancel teardown aborts outstanding reads (may clear a stall);
//   - when the transport is closed (the app disconnects or exits).
// Times are wall-clock (CLOCK_REALTIME), so they line up with a usbmon
// capture (tools/usb_capture.py).  Costs one clock read and a mutex per event.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace au2ft601 {

class UsbTrace {
public:
    using StatusNamer = std::function<std::string(std::uint32_t)>;

    // Event kinds (one letter in the file; the legend is written at its top).
    static constexpr char kOpen = 'O';        // device opened (bytes = 0)
    static constexpr char kClose = 'X';       // device closed
    static constexpr char kBegin = 'B';       // pipelined reads started: requested = read size, slot = depth
    static constexpr char kEnd = 'E';         // pipelined reads ended
    static constexpr char kSubmit = 'S';      // FT_ReadPipeAsync (status = its return)
    static constexpr char kComplete = 'C';    // FT_GetOverlappedResult of a pipelined read
    static constexpr char kRead = 'r';        // FT_ReadPipeEx (synchronous read)
    static constexpr char kWrite = 'w';       // FT_WritePipeEx (commands to the FPGA)
    static constexpr char kAbort = 'A';       // FT_AbortPipe
    static constexpr char kFlush = 'F';       // FT_FlushPipe
    static constexpr char kWait = 'W';        // a pipelined read() gave up waiting (requested = its timeout, ms)
    static constexpr char kPipeTimeout = 'T'; // FT_SetPipeTimeout(0x82) (requested = ms)
    static constexpr char kAsk = 'Q';         // nocancel teardown asked the board for frames (requested = reads waiting, bytes = frames asked)

    // `dir` is created when the first file is written.
    UsbTrace(std::string dir, StatusNamer namer, std::size_t capacity = 20000, std::int64_t gap_ns = 1000000000);

    // A trace for DANTAGGER_USB_TRACE, or nullptr when it is not set.
    static std::unique_ptr<UsbTrace> from_environment(StatusNamer namer);

    // Lines written at the top of every file (serial, USB speed, URB settings).
    void set_context(const std::string& text);

    // A line written at the top of every later file (the last 50 are kept):
    // read mode and read statistics of each pipelined session.
    void add_note(const std::string& text);

    // Records one event now (wall clock).  A completion with no bytes, or a
    // read() that gave up waiting (kWait: polled reads, which do not complete
    // while nothing arrives), 1 s or more after the last completion with
    // bytes, writes the gap file (once per gap).
    void record(char kind, std::uint32_t status, std::uint32_t bytes, std::uint32_t requested, std::uint32_t slot);
    // The same at a given time (tests).
    void record_at(std::int64_t real_ns, char kind, std::uint32_t status, std::uint32_t bytes,
                   std::uint32_t requested, std::uint32_t slot);

    // Writes the events held now to a new file; returns its path ("" if there
    // were none or the file could not be written).
    std::string dump(const std::string& reason);

    // Paths of the files written so far (tests, logs).
    std::vector<std::string> files() const;

    // At most this many files per trace (one transport), about 1.2 MB each.
    static constexpr std::size_t kMaxFiles = 100;

private:
    struct Event {
        std::int64_t real_ns;
        std::uint32_t status;
        std::uint32_t bytes;
        std::uint32_t requested;
        std::uint32_t slot;
        char kind;
    };
    std::string dump_locked(const std::string& reason, std::int64_t now_ns);

    std::string dir_;
    StatusNamer namer_;
    std::size_t capacity_;
    std::int64_t gap_ns_;
    mutable std::mutex mutex_;
    std::vector<Event> ring_;
    std::size_t next_{0};
    std::size_t count_{0};
    std::string context_;
    std::vector<std::string> notes_;
    std::int64_t last_data_ns_{0};
    bool gap_dumped_{false};
    unsigned serial_{0};
    std::vector<std::string> files_;
};

}  // namespace au2ft601
