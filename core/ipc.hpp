#pragma once

// The wire between dantagger-server and its clients (same machine only):
//
// * Control: a Unix stream socket ($XDG_RUNTIME_DIR/dantagger/board.sock).
//   Messages are [u32 length][u8 kind][u32 id][u16 op][payload]; a request
//   gets one reply with the same id; events (id 0) come from the server at
//   any time.  The hello reply passes the ring's memfd (SCM_RIGHTS).
// * Tags: a shared-memory ring (RingWriter in the server, one RingReader per
//   client).  One writer, any number of readers; the writer never waits: a
//   reader that falls a whole ring behind sees `lapped` and resumes at the
//   newest message (its tagger then has a gap in the timeline).
//
// Both ends are built from this repository, so payloads are plain
// little-endian values; the hello checks kProtocolVersion.

#include "common.hpp"
#include "rate_monitor.hpp"
#include "recorder.hpp"

#include "tdcctl/tdc_protocol.hpp"

#include <array>
#include <atomic>
#include <mutex>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace dt::ipc {

constexpr std::uint32_t kProtocolVersion = 1;

class ProtocolError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// ---- serialization ---------------------------------------------------------------
class Writer {
public:
    template <class T>
    Writer& put(const T& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
        buf_.insert(buf_.end(), p, p + sizeof(T));
        return *this;
    }
    Writer& str(const std::string& s) {
        put(static_cast<std::uint32_t>(s.size()));
        buf_.insert(buf_.end(), s.begin(), s.end());
        return *this;
    }
    Writer& bytes(const void* data, std::size_t n) {
        put(static_cast<std::uint64_t>(n));
        const auto* p = static_cast<const std::uint8_t*>(data);
        buf_.insert(buf_.end(), p, p + n);
        return *this;
    }
    Writer& strings(const std::vector<std::string>& v) {
        put(static_cast<std::uint32_t>(v.size()));
        for (const auto& s : v) str(s);
        return *this;
    }
    const std::vector<std::uint8_t>& data() const { return buf_; }
    std::vector<std::uint8_t>& data() { return buf_; }

private:
    std::vector<std::uint8_t> buf_;
};

class Reader {
public:
    Reader() = default;
    Reader(const std::uint8_t* p, std::size_t n) : p_(p), n_(n) {}
    explicit Reader(const std::vector<std::uint8_t>& v) : p_(v.data()), n_(v.size()) {}
    template <class T>
    T get() {
        static_assert(std::is_trivially_copyable_v<T>);
        need(sizeof(T));
        T v;
        std::memcpy(&v, p_ + pos_, sizeof(T));
        pos_ += sizeof(T);
        return v;
    }
    std::string str() {
        const auto n = get<std::uint32_t>();
        need(n);
        std::string s(reinterpret_cast<const char*>(p_ + pos_), n);
        pos_ += n;
        return s;
    }
    std::vector<std::uint8_t> bytes() {
        const auto n = get<std::uint64_t>();
        need(n);
        std::vector<std::uint8_t> v(p_ + pos_, p_ + pos_ + n);
        pos_ += n;
        return v;
    }
    std::vector<std::string> strings() {
        const auto n = get<std::uint32_t>();
        std::vector<std::string> v;
        for (std::uint32_t i = 0; i < n; ++i) v.push_back(str());
        return v;
    }
    std::size_t remaining() const { return n_ - pos_; }

private:
    void need(std::size_t k) const {
        if (k > n_ - pos_) throw ProtocolError("truncated message from the Dantagger server / client");
    }
    const std::uint8_t* p_{nullptr};
    std::size_t n_{0};
    std::size_t pos_{0};
};

// ---- control messages -------------------------------------------------------------
enum class Kind : std::uint8_t { request = 0, reply = 1, event = 2 };

enum class Op : std::uint16_t {
    hello = 1,            // u32 protocol, str client name, i32 pid -> u64 client id, u64 ring bytes, BoardState (+ ring fd)
    bye = 2,              // -> (the server forgets the client before replying)
    open_board = 3,       // u8 reopen -> BoardState
    auto_setup = 4,       // u8 recalibrate, i32 ref bits, i32 stop bits -> str action, str message, BoardState
    setup = 5,            // u8 force calibrate -> str message, BoardState
    set_trigger = 6,      // i32 channel, f64 volts -> f64 applied
    set_hysteresis = 7,   // i32 channel, f64 ohms -> f64 applied
    set_resolution = 8,   // i32 factor
    set_pulse_width = 9,  // u8 on, i64 max width ps
    set_board_delay = 10, // i32 channel, i64 ps
    status = 11,          // u8 refresh -> BoardState
    demand = 12,          // u8 on
    exclusive_begin = 13, // str what, u8 allow while others stream
    exclusive_end = 14,   // -> BoardState
    xfer_write = 15,      // u32 timeout ms, bytes -> IoResult
    xfer_read = 16,       // u64 capacity, u32 timeout ms -> IoResult, bytes
    xfer_pipe_begin = 17, // u64 read bytes, u32 depth -> u32 depth used
    xfer_pipe_end = 18,   // -> bytes
    record_calibration = 19,  // str note -> BoardState
    info = 20,            // -> str
    record_start = 21,    // RecordingOptions -> u64 id
    record_progress = 22, // u64 id -> RecordingProgress
    record_finish = 23,   // u64 id -> RecordingProgress
    clients = 24,         // -> u32 n, n x (u64 id, str name, i32 pid, u8 demand)
    shutdown = 25,        // -> (the server exits)
};
const char* op_name(Op op);

// Events (id 0, kind event).
enum class Event : std::uint16_t {
    board_state = 1,      // u64 origin client, str what changed, BoardState
    log = 2,              // u8 level (0 info, 1 ok, 2 warn, 3 error), str text
};

// Error replies: u8 0 = ok (payload follows), else an error class and text,
// rethrown on the client as the same exception type.
enum class ErrorClass : std::uint8_t { none = 0, runtime = 1, device = 2, busy = 3, argument = 4 };
ErrorClass classify(const std::exception& e);
[[noreturn]] void rethrow(ErrorClass c, const std::string& text);

// One control message on a stream socket: [u32 length][body]; with `fd` >= 0
// the descriptor travels along (SCM_RIGHTS).  send() returns false if the peer
// is gone; recv() returns false at EOF or on error (and sets `fd_out` if one came).
bool send_message(int sock, const std::vector<std::uint8_t>& body, int fd = -1);
bool recv_message(int sock, std::vector<std::uint8_t>& body, int* fd_out = nullptr);

// Message head (after the length).
struct Head {
    Kind kind{Kind::request};
    std::uint32_t id{0};
    std::uint16_t op{0};
};
Writer begin(Kind kind, std::uint32_t id, std::uint16_t op);
Head read_head(Reader& r);

// ---- addresses --------------------------------------------------------------------
// $DANTAGGER_SERVER, else $XDG_RUNTIME_DIR/dantagger/<name>.sock, else
// /tmp/dantagger-<uid>/<name>.sock (the directory is created, mode 0700).
std::string default_socket_path(const std::string& name = "board");
std::string runtime_dir();
int listen_unix(const std::string& path);    // throws std::runtime_error
int connect_unix(const std::string& path);   // -1 (errno set) if nobody listens

// ---- board state ------------------------------------------------------------------
// What a client knows about the board between commands: everything the app's
// device page and the Python layer read from the backend.
struct BoardState {
    std::uint64_t seq{0};               // increases with every new state the server sends
    bool open{false};                   // the server has the board open
    std::string error;                  // why not (when !open)
    std::string serial;
    bool simulated{false};
    std::string usb_speed;
    std::string usb_note;
    std::vector<std::string> open_notes;
    std::string setup_action;           // of the server's own open ("none")
    std::string setup_message;
    double refclk_hz{8.0e6};
    int compact_mode{-1};
    bool have_status{false};
    tdcctl::Response status;            // the last response the server saw
    bool set_up{false};                 // configured and calibrated as the state file says
    bool policy_ok{false};
    std::array<std::uint8_t, tdcctl::kGpxRegisters> policy_bytes{};
    std::string policy_text;            // the policy configuration, or why there is none
    timestamp_t max_pulse_width_ps{kDefaultMaxPulseWidthPs};
    double readout_limit{0};
    timestamp_t min_deadtime{20'000};
    std::array<timestamp_t, kNumChannels> board_delay{};
    bool streaming{false};
    std::uint32_t clients{0};
};
void put_state(Writer& w, const BoardState& s);
BoardState get_state(Reader& r);

// A response as the board sent it (re-encoded as its frame and decoded again
// on the other side, so the client decodes exactly what the server did).
void put_response(Writer& w, const tdcctl::Response& r);
tdcctl::Response get_response(Reader& r);

void put_recording_options(Writer& w, const RecordingOptions& o);
RecordingOptions get_recording_options(Reader& r);
void put_progress(Writer& w, const RecordingProgress& p);
RecordingProgress get_progress(Reader& r);

// ---- the tag ring -----------------------------------------------------------------
enum class RingMsg : std::uint32_t {
    chunk = 1,      // ChunkHead, then per channel count[c] x i64, then n_specials x WireSpecial
    warning = 2,    // str kind, str text
    failure = 3,    // str text: the run failed (the device error)
};

struct ChunkHead {
    std::uint64_t run_serial{0};        // the server's run number (since it started)
    std::uint32_t flags{0};             // 1 run_begin, 2 run_end
    std::uint32_t n_specials{0};
    std::uint32_t count[kNumChannels]{};
    timestamp_t run_base{0};
    timestamp_t prev_watermark{0};      // watermark of the run's previous chunk (run_base for the first)
    timestamp_t watermark{0};
    double saturation_limit{0};
};
static_assert(std::is_trivially_copyable_v<ChunkHead>);

struct WireSpecial {
    timestamp_t time;
    std::int32_t channel;
    std::uint32_t missed;
    std::uint8_t type;
    std::uint8_t pad[7];
};

// Live numbers the server keeps in the ring's header (seqlock): the rate bar
// and what the board is doing, readable by any client at any time.
struct StatusBlock {
    std::uint64_t board_state_seq{0};
    std::uint32_t streaming{0};
    std::uint32_t clients{0};
    std::uint32_t demand_clients{0};
    std::uint32_t board_open{0};
    std::uint32_t rate_active{0};
    std::uint32_t pad{0};
    double rate_hz[kNumChannels]{};
    double dropped_hz{0};
    std::uint64_t events[kNumChannels]{};
    std::uint64_t dropped{0};
    double fpga_seconds{0};
    std::uint64_t runs{0};
    std::uint64_t chunks{0};            // published since the server started
    std::uint64_t bytes{0};
};
static_assert(std::is_trivially_copyable_v<StatusBlock>);
RateMonitor::Snapshot to_snapshot(const StatusBlock& s);

struct RingHeader;   // in the shared mapping

class RingWriter {
public:
    explicit RingWriter(std::size_t capacity_bytes);   // rounded up to a power of two; throws
    ~RingWriter();
    RingWriter(const RingWriter&) = delete;
    RingWriter& operator=(const RingWriter&) = delete;
    int fd() const { return fd_; }
    std::size_t capacity() const { return capacity_; }
    // One message from several pieces (gathered); thread-safe.
    void publish(RingMsg type, const std::vector<std::pair<const void*, std::size_t>>& parts);
    void set_status(const StatusBlock& s);
    std::uint64_t position() const;

private:
    void copy_in(std::uint64_t pos, const void* src, std::size_t n);
    int fd_{-1};
    std::size_t capacity_{0};
    std::uint8_t* map_{nullptr};
    std::size_t map_bytes_{0};
    RingHeader* head_{nullptr};
    std::uint8_t* data_{nullptr};
    std::mutex mu_;
};

class RingReader {
public:
    explicit RingReader(int fd);   // takes ownership of fd; throws
    ~RingReader();
    RingReader(const RingReader&) = delete;
    RingReader& operator=(const RingReader&) = delete;
    // Starts reading at the newest message.
    void skip_to_end();
    // The next message: true with `type` and `body`; false after `timeout_ms`
    // without one.  `lapped` is set (and the reader moved to the newest
    // message) when the writer overwrote messages not yet read.
    bool next(RingMsg& type, std::vector<std::uint8_t>& body, int timeout_ms, bool& lapped);
    StatusBlock status() const;
    std::uint64_t position() const { return pos_; }

private:
    void copy_out(std::uint64_t pos, void* dst, std::size_t n) const;
    bool still_valid(std::uint64_t pos) const;
    int fd_{-1};
    std::size_t capacity_{0};
    std::uint8_t* map_{nullptr};
    std::size_t map_bytes_{0};
    const RingHeader* head_{nullptr};
    const std::uint8_t* data_{nullptr};
    std::uint64_t pos_{0};
};

// Serializes a chunk (with the server's board delays already applied) /
// rebuilds one.
void encode_chunk(const RawChunk& c, const ChunkHead& head, RingWriter& ring);
RawChunk decode_chunk(const std::vector<std::uint8_t>& body, ChunkHead& head);

}  // namespace dt::ipc
