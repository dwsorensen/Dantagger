#include "ipc.hpp"

#include "au2ft601/protocol.hpp"

#include <fcntl.h>
#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <thread>

namespace dt::ipc {

const char* op_name(Op op) {
    switch (op) {
    case Op::hello: return "hello";
    case Op::bye: return "bye";
    case Op::open_board: return "open board";
    case Op::auto_setup: return "automatic setup";
    case Op::setup: return "setup";
    case Op::set_trigger: return "set trigger level";
    case Op::set_hysteresis: return "set hysteresis";
    case Op::set_resolution: return "set resolution";
    case Op::set_pulse_width: return "set pulse-width mode";
    case Op::set_board_delay: return "set board delay";
    case Op::status: return "status";
    case Op::demand: return "demand";
    case Op::exclusive_begin: return "exclusive begin";
    case Op::exclusive_end: return "exclusive end";
    case Op::xfer_write: return "board write";
    case Op::xfer_read: return "board read";
    case Op::xfer_pipe_begin: return "pipelined reads begin";
    case Op::xfer_pipe_end: return "pipelined reads end";
    case Op::record_calibration: return "record calibration";
    case Op::info: return "info";
    case Op::record_start: return "recording start";
    case Op::record_progress: return "recording progress";
    case Op::record_finish: return "recording finish";
    case Op::clients: return "clients";
    case Op::shutdown: return "shutdown";
    }
    return "?";
}

ErrorClass classify(const std::exception& e) {
    if (dynamic_cast<const SettingsBusyError*>(&e)) return ErrorClass::busy;
    if (dynamic_cast<const DeviceError*>(&e)) return ErrorClass::device;
    if (dynamic_cast<const std::invalid_argument*>(&e)) return ErrorClass::argument;
    return ErrorClass::runtime;
}

void rethrow(ErrorClass c, const std::string& text) {
    switch (c) {
    case ErrorClass::busy: throw SettingsBusyError(text);
    case ErrorClass::device: throw DeviceError(text);
    case ErrorClass::argument: throw std::invalid_argument(text);
    default: throw std::runtime_error(text);
    }
}

// ---------------------------------------------------------------------------
// Framing
// ---------------------------------------------------------------------------
namespace {
bool write_all(int sock, const std::uint8_t* p, std::size_t n, int fd) {
    bool fd_sent = fd < 0;
    while (n > 0) {
        iovec iov{const_cast<std::uint8_t*>(p), n};
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))];
        if (!fd_sent) {
            std::memset(ctl, 0, sizeof ctl);
            msg.msg_control = ctl;
            msg.msg_controllen = sizeof ctl;
            cmsghdr* c = CMSG_FIRSTHDR(&msg);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int));
            std::memcpy(CMSG_DATA(c), &fd, sizeof(int));
        }
        const ssize_t k = ::sendmsg(sock, &msg, MSG_NOSIGNAL);
        if (k < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        fd_sent = true;
        p += k;
        n -= static_cast<std::size_t>(k);
    }
    return true;
}

bool read_all(int sock, std::uint8_t* p, std::size_t n, int* fd_out) {
    while (n > 0) {
        iovec iov{p, n};
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))];
        msg.msg_control = ctl;
        msg.msg_controllen = sizeof ctl;
        const ssize_t k = ::recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
        if (k < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (k == 0) return false;
        for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                int fd;
                std::memcpy(&fd, CMSG_DATA(c), sizeof(int));
                if (fd_out && *fd_out < 0) *fd_out = fd;
                else ::close(fd);
            }
        }
        p += k;
        n -= static_cast<std::size_t>(k);
    }
    return true;
}
constexpr std::uint32_t kMaxMessage = 64u << 20;
}  // namespace

bool send_message(int sock, const std::vector<std::uint8_t>& body, int fd) {
    std::vector<std::uint8_t> out(4 + body.size());
    const auto n = static_cast<std::uint32_t>(body.size());
    std::memcpy(out.data(), &n, 4);
    if (!body.empty()) std::memcpy(out.data() + 4, body.data(), body.size());
    return write_all(sock, out.data(), out.size(), fd);
}

bool recv_message(int sock, std::vector<std::uint8_t>& body, int* fd_out) {
    std::uint32_t n = 0;
    if (!read_all(sock, reinterpret_cast<std::uint8_t*>(&n), 4, fd_out)) return false;
    if (n > kMaxMessage) return false;
    body.resize(n);
    return n == 0 || read_all(sock, body.data(), n, fd_out);
}

Writer begin(Kind kind, std::uint32_t id, std::uint16_t op) {
    Writer w;
    w.put(static_cast<std::uint8_t>(kind)).put(id).put(op);
    return w;
}

Head read_head(Reader& r) {
    Head h;
    h.kind = static_cast<Kind>(r.get<std::uint8_t>());
    h.id = r.get<std::uint32_t>();
    h.op = r.get<std::uint16_t>();
    return h;
}

// ---------------------------------------------------------------------------
// Addresses
// ---------------------------------------------------------------------------
std::string runtime_dir() {
    std::string dir;
    if (const char* x = std::getenv("XDG_RUNTIME_DIR"); x && *x) dir = std::string(x) + "/dantagger";
    else dir = "/tmp/dantagger-" + std::to_string(::getuid());
    ::mkdir(dir.c_str(), 0700);
    return dir;
}

std::string default_socket_path(const std::string& name) {
    if (name == "board")
        if (const char* e = std::getenv("DANTAGGER_SERVER"); e && *e) return e;
    return runtime_dir() + "/" + name + ".sock";
}

int listen_unix(const std::string& path) {
    sockaddr_un addr{};
    if (path.size() >= sizeof(addr.sun_path)) throw std::runtime_error("socket path too long: " + path);
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    const int s = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) throw std::runtime_error("socket(): " + std::string(std::strerror(errno)));
    ::unlink(path.c_str());
    if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || ::listen(s, 16) != 0) {
        const std::string why = std::strerror(errno);
        ::close(s);
        throw std::runtime_error("cannot listen on " + path + ": " + why);
    }
    ::chmod(path.c_str(), 0600);
    return s;
}

int connect_unix(const std::string& path) {
    sockaddr_un addr{};
    if (path.size() >= sizeof(addr.sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    const int s = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    if (::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
        const int e = errno;
        ::close(s);
        errno = e;
        return -1;
    }
    return s;
}

// ---------------------------------------------------------------------------
// Board state
// ---------------------------------------------------------------------------
namespace {
std::size_t response_fields(std::uint32_t design) {
    switch (design) {
    case tdcctl::kDesignVersionR1: return tdcctl::kResponseFieldsR1;
    case tdcctl::kDesignVersionR2: return tdcctl::kResponseFieldsR2;
    case tdcctl::kDesignVersionR3: return tdcctl::kResponseFieldsR3;
    default: return tdcctl::kResponseFields;
    }
}
}  // namespace

void put_response(Writer& w, const tdcctl::Response& r) {
    au2ft601::FrameHeader h;
    h.type = au2ft601::FrameType::response;
    h.run_id = r.run_id;
    h.sequence_or_transaction = r.transaction_id;
    h.pattern_or_opcode = r.opcode;
    h.flags_or_status = static_cast<std::uint32_t>(r.status);
    const std::size_t n = response_fields(r.design_version);
    h.valid_payload_length = static_cast<std::uint32_t>(4 * n);
    std::vector<std::uint8_t> payload(4 * n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t v = r.fields[i];
        std::memcpy(payload.data() + 4 * i, &v, 4);
    }
    const auto frame = au2ft601::encode_frame(h, payload.data(), payload.size());
    w.bytes(frame.data(), frame.size());
}

tdcctl::Response get_response(Reader& r) {
    const auto b = r.bytes();
    if (b.size() != au2ft601::kFrameSize) throw ProtocolError("bad response frame from the Dantagger server");
    au2ft601::Frame f;
    std::memcpy(f.data(), b.data(), f.size());
    std::string error;
    auto resp = tdcctl::decode_response(f, error);
    if (!resp) throw ProtocolError("response frame from the Dantagger server does not decode: " + error);
    return *resp;
}

void put_state(Writer& w, const BoardState& s) {
    w.put(s.seq).put(static_cast<std::uint8_t>(s.open)).str(s.error).str(s.serial).put(static_cast<std::uint8_t>(s.simulated));
    w.str(s.usb_speed).str(s.usb_note).strings(s.open_notes).str(s.setup_action).str(s.setup_message);
    w.put(s.refclk_hz).put(static_cast<std::int32_t>(s.compact_mode)).put(static_cast<std::uint8_t>(s.have_status));
    if (s.have_status) put_response(w, s.status);
    w.put(static_cast<std::uint8_t>(s.set_up)).put(static_cast<std::uint8_t>(s.policy_ok)).put(s.policy_bytes).str(s.policy_text);
    w.put(s.max_pulse_width_ps).put(s.readout_limit).put(s.min_deadtime).put(s.board_delay);
    w.put(static_cast<std::uint8_t>(s.streaming)).put(s.clients);
}

BoardState get_state(Reader& r) {
    BoardState s;
    s.seq = r.get<std::uint64_t>();
    s.open = r.get<std::uint8_t>() != 0;
    s.error = r.str();
    s.serial = r.str();
    s.simulated = r.get<std::uint8_t>() != 0;
    s.usb_speed = r.str();
    s.usb_note = r.str();
    s.open_notes = r.strings();
    s.setup_action = r.str();
    s.setup_message = r.str();
    s.refclk_hz = r.get<double>();
    s.compact_mode = r.get<std::int32_t>();
    s.have_status = r.get<std::uint8_t>() != 0;
    if (s.have_status) s.status = get_response(r);
    s.set_up = r.get<std::uint8_t>() != 0;
    s.policy_ok = r.get<std::uint8_t>() != 0;
    s.policy_bytes = r.get<std::array<std::uint8_t, tdcctl::kGpxRegisters>>();
    s.policy_text = r.str();
    s.max_pulse_width_ps = r.get<timestamp_t>();
    s.readout_limit = r.get<double>();
    s.min_deadtime = r.get<timestamp_t>();
    s.board_delay = r.get<std::array<timestamp_t, kNumChannels>>();
    s.streaming = r.get<std::uint8_t>() != 0;
    s.clients = r.get<std::uint32_t>();
    return s;
}

void put_recording_options(Writer& w, const RecordingOptions& o) {
    w.str(o.path).put(o.max_seconds).put(static_cast<std::uint32_t>(o.channel_mask)).str(o.note);
}

RecordingOptions get_recording_options(Reader& r) {
    RecordingOptions o;
    o.path = r.str();
    o.max_seconds = r.get<double>();
    o.channel_mask = r.get<std::uint32_t>();
    o.note = r.str();
    return o;
}

void put_progress(Writer& w, const RecordingProgress& p) {
    w.str(p.path).put(p.records).put(p.events).put(p.bytes_written).put(p.lost).put(p.fpga_dropped).put(p.seconds);
    w.put(static_cast<std::int32_t>(p.runs)).put(static_cast<std::uint8_t>(p.limit_reached));
    w.put(static_cast<std::uint8_t>(p.finished)).str(p.error);
}

RecordingProgress get_progress(Reader& r) {
    RecordingProgress p;
    p.path = r.str();
    p.records = r.get<std::uint64_t>();
    p.events = r.get<std::array<std::uint64_t, kNumChannels>>();
    p.bytes_written = r.get<std::uint64_t>();
    p.lost = r.get<std::uint64_t>();
    p.fpga_dropped = r.get<std::uint64_t>();
    p.seconds = r.get<double>();
    p.runs = r.get<std::int32_t>();
    p.limit_reached = r.get<std::uint8_t>() != 0;
    p.finished = r.get<std::uint8_t>() != 0;
    p.error = r.str();
    return p;
}

RateMonitor::Snapshot to_snapshot(const StatusBlock& s) {
    RateMonitor::Snapshot o;
    o.active = s.rate_active != 0;
    for (int c = 0; c < kNumChannels; ++c) {
        o.rate_hz[static_cast<std::size_t>(c)] = s.rate_hz[c];
        o.events[static_cast<std::size_t>(c)] = s.events[c];
    }
    o.dropped_hz = s.dropped_hz;
    o.dropped = s.dropped;
    o.fpga_seconds = s.fpga_seconds;
    o.runs = s.runs;
    return o;
}

// ---------------------------------------------------------------------------
// Ring
// ---------------------------------------------------------------------------
constexpr std::uint64_t kRingMagic = 0x474e495254414444ULL;   // "DDATRING"
constexpr std::size_t kHeaderBytes = 4096;

struct RingHeader {
    std::uint64_t magic;
    std::uint32_t version;
    std::uint32_t header_bytes;
    std::uint64_t capacity;
    alignas(64) std::atomic<std::uint64_t> write_pos;     // messages below are complete
    alignas(64) std::atomic<std::uint64_t> reserve_pos;   // bytes below may be (over)written now
    alignas(64) std::atomic<std::uint32_t> futex_seq;
    std::atomic<std::uint32_t> waiters;
    alignas(64) std::atomic<std::uint32_t> status_seq;    // seqlock: odd while the status is written
    StatusBlock status;
};
static_assert(sizeof(RingHeader) <= kHeaderBytes);
static_assert(std::atomic<std::uint64_t>::is_always_lock_free && std::atomic<std::uint32_t>::is_always_lock_free);

namespace {
constexpr std::size_t align8(std::size_t n) { return (n + 7) & ~std::size_t{7}; }

long futex(std::atomic<std::uint32_t>* addr, int op, std::uint32_t val, const timespec* timeout) {
    return ::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(addr), op, val, timeout, nullptr, 0);
}
}  // namespace

RingWriter::RingWriter(std::size_t capacity_bytes) {
    capacity_ = 4u << 20;
    while (capacity_ < capacity_bytes) capacity_ <<= 1;
    fd_ = static_cast<int>(::syscall(SYS_memfd_create, "dantagger-ring", MFD_CLOEXEC));
    if (fd_ < 0) throw std::runtime_error("memfd_create: " + std::string(std::strerror(errno)));
    map_bytes_ = kHeaderBytes + capacity_;
    if (::ftruncate(fd_, static_cast<off_t>(map_bytes_)) != 0) {
        ::close(fd_);
        throw std::runtime_error("ftruncate(ring): " + std::string(std::strerror(errno)));
    }
    void* m = ::mmap(nullptr, map_bytes_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (m == MAP_FAILED) {
        ::close(fd_);
        throw std::runtime_error("mmap(ring): " + std::string(std::strerror(errno)));
    }
    map_ = static_cast<std::uint8_t*>(m);
    head_ = new (map_) RingHeader();
    head_->magic = kRingMagic;
    head_->version = kProtocolVersion;
    head_->header_bytes = kHeaderBytes;
    head_->capacity = capacity_;
    head_->write_pos.store(0);
    head_->reserve_pos.store(0);
    head_->futex_seq.store(0);
    head_->waiters.store(0);
    head_->status_seq.store(0);
    data_ = map_ + kHeaderBytes;
}

RingWriter::~RingWriter() {
    if (map_) ::munmap(map_, map_bytes_);
    if (fd_ >= 0) ::close(fd_);
}

std::uint64_t RingWriter::position() const { return head_->write_pos.load(std::memory_order_acquire); }

void RingWriter::copy_in(std::uint64_t pos, const void* src, std::size_t n) {
    const std::size_t at = static_cast<std::size_t>(pos & (capacity_ - 1));
    const std::size_t first = std::min(n, capacity_ - at);
    std::memcpy(data_ + at, src, first);
    if (n > first) std::memcpy(data_, static_cast<const std::uint8_t*>(src) + first, n - first);
}

void RingWriter::publish(RingMsg type, const std::vector<std::pair<const void*, std::size_t>>& parts) {
    std::size_t len = 0;
    for (const auto& p : parts) len += p.second;
    const std::size_t total = align8(8 + len);
    if (total > capacity_ / 2) throw std::runtime_error("ring message too large");
    std::lock_guard<std::mutex> lock(mu_);
    const std::uint64_t w = head_->write_pos.load(std::memory_order_relaxed);
    // Readers that copy bytes we are about to overwrite must see this first.
    head_->reserve_pos.store(w + total, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const std::uint32_t hdr[2] = {static_cast<std::uint32_t>(type), static_cast<std::uint32_t>(len)};
    copy_in(w, hdr, 8);
    std::uint64_t at = w + 8;
    for (const auto& p : parts) {
        if (p.second) copy_in(at, p.first, p.second);
        at += p.second;
    }
    head_->write_pos.store(w + total, std::memory_order_release);
    head_->futex_seq.fetch_add(1, std::memory_order_seq_cst);
    // Readers map the ring read-only (a client cannot disturb the others), so
    // they cannot announce that they wait: wake unconditionally (one syscall
    // per message, ~1000 a second at most).
    futex(&head_->futex_seq, FUTEX_WAKE, INT_MAX, nullptr);
}

void RingWriter::set_status(const StatusBlock& s) {
    std::lock_guard<std::mutex> lock(mu_);
    const std::uint32_t q = head_->status_seq.load(std::memory_order_relaxed);
    head_->status_seq.store(q + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    std::memcpy(static_cast<void*>(&head_->status), &s, sizeof s);
    head_->status_seq.store(q + 2, std::memory_order_release);
}

RingReader::RingReader(int fd) : fd_(fd) {
    struct stat st {};
    if (::fstat(fd_, &st) != 0 || static_cast<std::size_t>(st.st_size) < kHeaderBytes) {
        ::close(fd_);
        throw std::runtime_error("the Dantagger server's tag ring cannot be read");
    }
    map_bytes_ = static_cast<std::size_t>(st.st_size);
    void* m = ::mmap(nullptr, map_bytes_, PROT_READ, MAP_SHARED, fd_, 0);
    if (m == MAP_FAILED) {
        ::close(fd_);
        throw std::runtime_error("mmap of the Dantagger server's tag ring: " + std::string(std::strerror(errno)));
    }
    map_ = static_cast<std::uint8_t*>(m);
    head_ = reinterpret_cast<const RingHeader*>(map_);
    if (head_->magic != kRingMagic || head_->version != kProtocolVersion || head_->capacity + kHeaderBytes != map_bytes_) {
        ::munmap(map_, map_bytes_);
        ::close(fd_);
        throw std::runtime_error("the Dantagger server's tag ring has another format (server and client from different builds?)");
    }
    capacity_ = static_cast<std::size_t>(head_->capacity);
    data_ = map_ + kHeaderBytes;
    skip_to_end();
}

RingReader::~RingReader() {
    if (map_) ::munmap(map_, map_bytes_);
    if (fd_ >= 0) ::close(fd_);
}

void RingReader::skip_to_end() { pos_ = head_->write_pos.load(std::memory_order_acquire); }

void RingReader::copy_out(std::uint64_t pos, void* dst, std::size_t n) const {
    const std::size_t at = static_cast<std::size_t>(pos & (capacity_ - 1));
    const std::size_t first = std::min(n, capacity_ - at);
    std::memcpy(dst, data_ + at, first);
    if (n > first) std::memcpy(static_cast<std::uint8_t*>(dst) + first, data_, n - first);
}

bool RingReader::still_valid(std::uint64_t pos) const {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return head_->reserve_pos.load(std::memory_order_relaxed) <= pos + capacity_;
}

bool RingReader::next(RingMsg& type, std::vector<std::uint8_t>& body, int timeout_ms, bool& lapped) {
    lapped = false;
    auto* h = const_cast<RingHeader*>(head_);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
        const std::uint64_t w = h->write_pos.load(std::memory_order_acquire);
        if (w != pos_) break;
        const std::uint32_t seq = h->futex_seq.load(std::memory_order_seq_cst);
        if (h->write_pos.load(std::memory_order_seq_cst) == pos_) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;
            const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count();
            timespec ts{static_cast<time_t>(left / 1'000'000'000), static_cast<long>(left % 1'000'000'000)};
            // Shared futex (no FUTEX_PRIVATE_FLAG): the writer is another process.
            if (futex(&h->futex_seq, FUTEX_WAIT, seq, &ts) != 0 && errno != EAGAIN && errno != ETIMEDOUT && errno != EINTR)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));   // no futex here: poll
        }
    }
    std::uint32_t hdr[2];
    copy_out(pos_, hdr, 8);
    if (!still_valid(pos_) || hdr[1] > capacity_ / 2) {
        lapped = true;
        skip_to_end();
        return false;
    }
    body.resize(hdr[1]);
    if (hdr[1]) copy_out(pos_ + 8, body.data(), hdr[1]);
    if (!still_valid(pos_)) {
        lapped = true;
        skip_to_end();
        return false;
    }
    type = static_cast<RingMsg>(hdr[0]);
    pos_ += align8(8 + hdr[1]);
    return true;
}

StatusBlock RingReader::status() const {
    StatusBlock s;
    auto* h = const_cast<RingHeader*>(head_);
    for (int attempt = 0; attempt < 1000; ++attempt) {
        const std::uint32_t a = h->status_seq.load(std::memory_order_acquire);
        if (a & 1U) {
            std::this_thread::yield();
            continue;
        }
        std::memcpy(&s, &h->status, sizeof s);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (h->status_seq.load(std::memory_order_relaxed) == a) return s;
    }
    return s;
}

// ---------------------------------------------------------------------------
// Chunks
// ---------------------------------------------------------------------------
void encode_chunk(const RawChunk& c, const ChunkHead& head_in, RingWriter& ring) {
    ChunkHead head = head_in;
    for (int k = 0; k < kNumChannels; ++k) head.count[k] = static_cast<std::uint32_t>(c.events[k].size());
    head.n_specials = static_cast<std::uint32_t>(c.specials.size());
    std::vector<WireSpecial> sp(c.specials.size());
    for (std::size_t i = 0; i < sp.size(); ++i) {
        sp[i] = WireSpecial{};
        sp[i].time = c.specials[i].time;
        sp[i].channel = c.specials[i].channel;
        sp[i].missed = c.specials[i].missed;
        sp[i].type = static_cast<std::uint8_t>(c.specials[i].type);
    }
    std::vector<std::pair<const void*, std::size_t>> parts;
    parts.emplace_back(&head, sizeof head);
    for (int k = 0; k < kNumChannels; ++k)
        parts.emplace_back(c.events[k].data(), c.events[k].size() * sizeof(timestamp_t));
    parts.emplace_back(sp.data(), sp.size() * sizeof(WireSpecial));
    ring.publish(RingMsg::chunk, parts);
}

RawChunk decode_chunk(const std::vector<std::uint8_t>& body, ChunkHead& head) {
    if (body.size() < sizeof head) throw ProtocolError("short chunk in the tag ring");
    std::memcpy(&head, body.data(), sizeof head);
    std::size_t need = sizeof head + head.n_specials * sizeof(WireSpecial);
    for (int k = 0; k < kNumChannels; ++k) need += std::size_t{head.count[k]} * sizeof(timestamp_t);
    if (need != body.size()) throw ProtocolError("malformed chunk in the tag ring");
    RawChunk c;
    std::size_t at = sizeof head;
    for (int k = 0; k < kNumChannels; ++k) {
        c.events[k].resize(head.count[k]);
        const std::size_t n = std::size_t{head.count[k]} * sizeof(timestamp_t);
        if (n) std::memcpy(c.events[k].data(), body.data() + at, n);
        at += n;
    }
    c.specials.resize(head.n_specials);
    for (std::uint32_t i = 0; i < head.n_specials; ++i) {
        WireSpecial w;
        std::memcpy(&w, body.data() + at, sizeof w);
        at += sizeof w;
        c.specials[i].time = w.time;
        c.specials[i].channel = w.channel;
        c.specials[i].missed = w.missed;
        c.specials[i].type = static_cast<TagType>(w.type);
    }
    c.watermark = head.watermark;
    c.run_begin = (head.flags & 1U) != 0;
    c.run_end = (head.flags & 2U) != 0;
    c.run_base = head.run_base;
    return c;
}

}  // namespace dt::ipc
