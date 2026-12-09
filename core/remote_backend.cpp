#include "remote_backend.hpp"

#include "tdc_backend.hpp"

#include "au2ft601/transport.hpp"
#include "tdcctl/tdc_session.hpp"

#include <dlfcn.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace dt {

using ipc::Op;
using ipc::Reader;
using ipc::Writer;

// ---------------------------------------------------------------------------
// Finding and starting the server
// ---------------------------------------------------------------------------
namespace {
std::string self_dir() {
    Dl_info info{};
    if (::dladdr(reinterpret_cast<void*>(&find_server_binary), &info) && info.dli_fname) {
        std::error_code ec;
        auto p = std::filesystem::canonical(info.dli_fname, ec);
        if (!ec) return p.parent_path().string();
    }
    std::error_code ec;
    auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::string(".") : exe.parent_path().string();
}

bool executable(const std::string& p) { return ::access(p.c_str(), X_OK) == 0 && std::filesystem::is_regular_file(p); }

std::string state_home() {
    if (const char* x = std::getenv("XDG_STATE_HOME"); x && *x) return std::string(x) + "/dantagger";
    const char* home = std::getenv("HOME");
    return std::string(home ? home : ".") + "/.local/state/dantagger";
}

std::string tail_of(const std::string& path, std::size_t lines) {
    std::ifstream f(path);
    std::deque<std::string> last;
    std::string line;
    while (std::getline(f, line)) {
        last.push_back(line);
        if (last.size() > lines) last.pop_front();
    }
    std::string out;
    for (auto& l : last) out += "\n    " + l;
    return out;
}

void spawn_detached(const std::string& bin, const std::vector<std::string>& args, const std::string& log_path) {
    std::vector<std::string> argv_s{bin};
    argv_s.insert(argv_s.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : argv_s) argv.push_back(a.data());
    argv.push_back(nullptr);
    const int log_fd = ::open(log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    const int null_fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    const pid_t pid = ::fork();
    if (pid < 0) {
        if (log_fd >= 0) ::close(log_fd);
        if (null_fd >= 0) ::close(null_fd);
        throw DeviceError("cannot start dantagger-server: fork failed");
    }
    if (pid == 0) {   // only async-signal-safe calls from here
        ::setsid();
        const pid_t again = ::fork();
        if (again != 0) ::_exit(again < 0 ? 1 : 0);
        if (null_fd >= 0) ::dup2(null_fd, 0);
        if (log_fd >= 0) {
            ::dup2(log_fd, 1);
            ::dup2(log_fd, 2);
        }
        ::execv(bin.c_str(), argv.data());
        ::_exit(127);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    if (log_fd >= 0) ::close(log_fd);
    if (null_fd >= 0) ::close(null_fd);
}
}  // namespace

std::string find_server_binary(const std::string& configured) {
    if (!configured.empty()) return executable(configured) ? configured : "";
    if (const char* e = std::getenv("DANTAGGER_SERVER_BIN"); e && *e) return executable(e) ? e : "";
    const std::string d = self_dir();
    for (const char* rel : {"/dantagger-server", "/../dantagger-server", "/../../build/dantagger-server", "/../build/dantagger-server"}) {
        const std::string p = d + rel;
        if (executable(p)) return std::filesystem::weakly_canonical(p).string();
    }
    return "";
}

std::string server_log_path() {
    const std::string dir = state_home();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir + "/server.log";
}

// ---------------------------------------------------------------------------
// Connection: requests and replies, events
// ---------------------------------------------------------------------------
class RemoteBackend::Connection {
public:
    Connection(int sock, std::function<void(std::uint16_t, Reader&)> on_event)
        : sock_(sock), on_event_(std::move(on_event)) {}
    ~Connection() { close(); }

    void start() { thread_ = std::thread([this] { loop(); }); }

    // The reply body after the error byte; throws the server's error.
    std::vector<std::uint8_t> call(Op op, const Writer& args, int* fd_out = nullptr) {
        std::uint32_t id;
        auto pending = std::make_shared<Pending>();
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!alive_) throw DeviceError("lost the connection to the Dantagger server" + (why_.empty() ? "" : " (" + why_ + ")"));
            id = next_id_++;
            pending_[id] = pending;
        }
        Writer w = ipc::begin(ipc::Kind::request, id, static_cast<std::uint16_t>(op));
        w.data().insert(w.data().end(), args.data().begin(), args.data().end());
        bool sent;
        {
            std::lock_guard<std::mutex> lock(send_mu_);
            sent = ipc::send_message(sock_, w.data());
        }
        std::unique_lock<std::mutex> lock(mu_);
        if (!sent) {
            pending_.erase(id);
            throw DeviceError("lost the connection to the Dantagger server (sending " + std::string(ipc::op_name(op)) + ")");
        }
        cv_.wait(lock, [&] { return pending->done || !alive_; });
        pending_.erase(id);
        if (!pending->done)
            throw DeviceError("lost the connection to the Dantagger server during " + std::string(ipc::op_name(op)) +
                              (why_.empty() ? "" : " (" + why_ + ")"));
        if (fd_out) *fd_out = pending->fd;
        else if (pending->fd >= 0) ::close(pending->fd);
        Reader r(pending->body);
        const auto cls = static_cast<ipc::ErrorClass>(r.get<std::uint8_t>());
        if (cls != ipc::ErrorClass::none) ipc::rethrow(cls, r.str());
        return std::vector<std::uint8_t>(pending->body.begin() + 1, pending->body.end());
    }

    bool alive() const {
        std::lock_guard<std::mutex> lock(mu_);
        return alive_;
    }
    std::string why() const {
        std::lock_guard<std::mutex> lock(mu_);
        return why_;
    }

    void close() {
        if (sock_ >= 0) ::shutdown(sock_, SHUT_RDWR);
        if (thread_.joinable()) thread_.join();
        if (sock_ >= 0) ::close(sock_);
        sock_ = -1;
    }

private:
    struct Pending {
        bool done{false};
        std::vector<std::uint8_t> body;
        int fd{-1};
    };

    void loop() {
        set_thread_name("dt-client");
        std::vector<std::uint8_t> msg;
        while (true) {
            int fd = -1;
            if (!ipc::recv_message(sock_, msg, &fd)) break;
            try {
                Reader r(msg);
                const auto h = ipc::read_head(r);
                if (h.kind == ipc::Kind::reply) {
                    std::lock_guard<std::mutex> lock(mu_);
                    auto it = pending_.find(h.id);
                    if (it != pending_.end()) {
                        it->second->body.assign(msg.begin() + 7, msg.end());
                        it->second->fd = fd;
                        it->second->done = true;
                        fd = -1;
                    }
                    cv_.notify_all();
                } else if (h.kind == ipc::Kind::event) {
                    on_event_(h.op, r);
                }
            } catch (const std::exception&) {
            }
            if (fd >= 0) ::close(fd);
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            alive_ = false;
            if (why_.empty()) why_ = "the server closed the connection";
        }
        cv_.notify_all();
        Reader none;
        on_event_(0, none);
    }

    int sock_;
    std::function<void(std::uint16_t, Reader&)> on_event_;
    mutable std::mutex mu_;
    std::mutex send_mu_;
    std::condition_variable cv_;
    std::map<std::uint32_t, std::shared_ptr<Pending>> pending_;
    std::uint32_t next_id_{1};
    bool alive_{true};
    std::string why_;
    std::thread thread_;
};

// ---------------------------------------------------------------------------
// Tunnel: the board's byte transport through the server
// ---------------------------------------------------------------------------
class RemoteBackend::Tunnel final : public au2ft601::Transport {
public:
    explicit Tunnel(Connection& c) : c_(c) {}
    std::vector<au2ft601::DeviceInfo> list() override { return {}; }
    void open_by_serial(const std::string&) override {}
    void close() noexcept override {}

    au2ft601::IoResult read(std::uint8_t* destination, std::size_t capacity, std::uint32_t timeout_ms) override {
        Writer w;
        w.put(static_cast<std::uint64_t>(capacity)).put(timeout_ms);
        const auto body = c_.call(Op::xfer_read, w);
        Reader r(body);
        au2ft601::IoResult res = result(r);
        const auto bytes = r.bytes();
        const std::size_t n = std::min(bytes.size(), capacity);
        if (n) std::memcpy(destination, bytes.data(), n);
        res.bytes = n;
        return res;
    }
    au2ft601::IoResult write(const std::uint8_t* source, std::size_t size, std::uint32_t timeout_ms) override {
        Writer w;
        w.put(timeout_ms).bytes(source, size);
        const auto body = c_.call(Op::xfer_write, w);
        Reader r(body);
        return result(r);
    }
    unsigned begin_pipelined_reads(std::size_t read_bytes, unsigned depth) override {
        Writer w;
        w.put(static_cast<std::uint64_t>(read_bytes)).put(static_cast<std::uint32_t>(depth));
        const auto body = c_.call(Op::xfer_pipe_begin, w);
        Reader r(body);
        return r.get<std::uint32_t>();
    }
    std::vector<std::uint8_t> end_pipelined_reads() override {
        const auto body = c_.call(Op::xfer_pipe_end, Writer{});
        Reader r(body);
        return r.bytes();
    }

private:
    static au2ft601::IoResult result(Reader& r) {
        au2ft601::IoResult res;
        res.status = static_cast<au2ft601::IoStatus>(r.get<std::uint8_t>());
        res.bytes = static_cast<std::size_t>(r.get<std::uint64_t>());
        res.native_status = r.get<std::uint32_t>();
        res.detail = r.str();
        return res;
    }
    Connection& c_;
};

// ---------------------------------------------------------------------------
// A recording in the server
// ---------------------------------------------------------------------------
namespace {
class RemoteRecording final : public Recording {
public:
    RemoteRecording(std::function<std::vector<std::uint8_t>(Op, const Writer&)> call, std::uint64_t id, std::string path)
        : call_(std::move(call)), id_(id) {
        last_.path = std::move(path);
    }
    ~RemoteRecording() override {
        try {
            finish();
        } catch (...) {
        }
    }
    void finish() override {
        std::lock_guard<std::mutex> lock(mu_);
        if (finished_) return;
        finished_ = true;
        Writer w;
        w.put(id_);
        const auto body = call_(Op::record_finish, w);
        Reader r(body);
        last_ = ipc::get_progress(r);
    }
    RecordingProgress progress() const override {
        std::lock_guard<std::mutex> lock(mu_);
        if (finished_) return last_;
        try {
            Writer w;
            w.put(id_);
            const auto body = call_(Op::record_progress, w);
            Reader r(body);
            last_ = ipc::get_progress(r);
        } catch (const std::exception& e) {
            last_.error = e.what();
        }
        return last_;
    }
    bool limit_reached() const override { return progress().limit_reached; }

private:
    std::function<std::vector<std::uint8_t>(Op, const Writer&)> call_;
    std::uint64_t id_;
    mutable std::mutex mu_;
    mutable RecordingProgress last_;
    bool finished_{false};
};
}  // namespace

// ---------------------------------------------------------------------------
// RemoteBackend
// ---------------------------------------------------------------------------
RemoteBackend::RemoteBackend(const RemoteOptions& options) : options_(options) {
    socket_path_ = options.socket_path.empty() ? ipc::default_socket_path() : options.socket_path;
    int sock = ipc::connect_unix(socket_path_);
    if (sock < 0 && options.spawn) {
        const std::string bin = find_server_binary(options.server_binary);
        if (bin.empty())
            throw DeviceError("no Dantagger server answers on " + socket_path_ +
                              ", and dantagger-server was not found to start one (build it with build.py, or set "
                              "DANTAGGER_SERVER_BIN)");
        std::vector<std::string> args{"--socket", socket_path_};
        args.insert(args.end(), options.server_args.begin(), options.server_args.end());
        const std::string log = server_log_path();
        spawn_detached(bin, args, log);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(options.spawn_timeout_ms);
        while (sock < 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            sock = ipc::connect_unix(socket_path_);
        }
        if (sock < 0)
            throw DeviceError("started " + bin + " but it does not answer on " + socket_path_ + "; its log (" + log +
                              ") ends:" + tail_of(log, 8));
    }
    if (sock < 0)
        throw DeviceError("cannot reach the Dantagger server on " + socket_path_ + ": " + std::strerror(errno) +
                          " (start it with dantagger-server)");
    conn_ = std::make_unique<Connection>(sock, [this](std::uint16_t ev, Reader& r) { on_event(ev, r); });
    conn_->start();
    try {
        handshake(options);
    } catch (...) {
        conn_->close();
        throw;
    }
    linger_thread_ = std::thread([this] { linger_loop(); });
}

void RemoteBackend::handshake(const RemoteOptions& options) {
    Writer hello;
    std::string name = options.client_name;
    if (name.empty()) {
        std::ifstream comm("/proc/self/comm");
        std::getline(comm, name);
    }
    hello.put(ipc::kProtocolVersion).str(name).put(static_cast<std::int32_t>(::getpid()));
    int ring_fd = -1;
    const auto body = conn_->call(Op::hello, hello, &ring_fd);
    Reader r(body);
    id_ = r.get<std::uint64_t>();
    (void)r.get<std::uint64_t>();
    update_state(ipc::get_state(r));
    if (ring_fd < 0) throw DeviceError("the Dantagger server sent no tag ring");
    ring_ = std::make_unique<ipc::RingReader>(ring_fd);
    tunnel_ = std::make_unique<Tunnel>(*conn_);
    if (!state().open) {
        Writer w;
        w.put(std::uint8_t{0});
        const auto b = conn_->call(Op::open_board, w);
        Reader rr(b);
        update_state(ipc::get_state(rr));
    }
    if (!options.serial.empty() && state().serial != options.serial)
        throw DeviceError("the Dantagger server on " + socket_path_ + " has the TDC board " + state().serial + ", not " +
                          options.serial);
}

RemoteBackend::~RemoteBackend() {
    try {
        close();
    } catch (...) {
    }
}

void RemoteBackend::close() {
    if (closed_) return;
    closed_ = true;
    {
        std::lock_guard<std::mutex> lock(demand_mu_);
        quit_ = true;
        linger_until_.reset();
    }
    linger_cv_.notify_all();
    if (linger_thread_.joinable()) linger_thread_.join();
    if (conn_ && conn_->alive()) {
        try {
            conn_->call(Op::bye, Writer{});
        } catch (...) {
        }
    }
    if (conn_) conn_->close();
}

bool RemoteBackend::connected() const { return conn_ && conn_->alive(); }

void RemoteBackend::update_state(const ipc::BoardState& s) {
    std::lock_guard<std::mutex> lock(state_mu_);
    if (s.seq >= state_.seq) state_ = s;
}

ipc::BoardState RemoteBackend::state() const {
    std::lock_guard<std::mutex> lock(state_mu_);
    return state_;
}

void RemoteBackend::set_event_handler(std::function<void(const RemoteEvent&)> handler) {
    std::lock_guard<std::mutex> lock(state_mu_);
    handler_ = std::move(handler);
}

void RemoteBackend::on_event(std::uint16_t event, Reader& r) {
    RemoteEvent e;
    if (event == 0) {
        e.kind = RemoteEvent::Kind::disconnected;
        e.text = "lost the connection to the Dantagger server";
    } else if (event == static_cast<std::uint16_t>(ipc::Event::board_state)) {
        const auto origin = r.get<std::uint64_t>();
        e.kind = RemoteEvent::Kind::board_state;
        e.what = r.str();
        e.mine = origin == id_;
        update_state(ipc::get_state(r));
        if (!e.mine && !e.what.empty()) {
            std::lock_guard<std::mutex> lock(state_mu_);
            notices_.push_back(e.what);
            if (notices_.size() > 100) notices_.pop_front();
        }
    } else if (event == static_cast<std::uint16_t>(ipc::Event::log)) {
        e.kind = RemoteEvent::Kind::log;
        e.level = r.get<std::uint8_t>();
        e.text = r.str();
    } else {
        return;
    }
    std::function<void(const RemoteEvent&)> h;
    {
        std::lock_guard<std::mutex> lock(state_mu_);
        h = handler_;
    }
    if (h) h(e);
}

// ---- demand and linger ------------------------------------------------------------
void RemoteBackend::demand(bool on) {
    std::lock_guard<std::mutex> lock(demand_mu_);
    if (on) linger_until_.reset();
    if (demand_on_ == on) return;
    Writer w;
    w.put(static_cast<std::uint8_t>(on));
    conn_->call(Op::demand, w);
    demand_on_ = on;
}

void RemoteBackend::linger_loop() {
    set_thread_name("dt-linger");
    std::unique_lock<std::mutex> lock(demand_mu_);
    while (!quit_) {
        if (!linger_until_) {
            linger_cv_.wait(lock);
            continue;
        }
        const auto until = *linger_until_;
        if (linger_cv_.wait_until(lock, until) == std::cv_status::timeout && linger_until_ && *linger_until_ == until) {
            linger_until_.reset();
            if (demand_on_) {
                Writer w;
                w.put(std::uint8_t{0});
                try {
                    conn_->call(Op::demand, w);
                } catch (...) {
                }
                demand_on_ = false;
            }
        }
    }
    if (demand_on_ && conn_->alive()) {
        Writer w;
        w.put(std::uint8_t{0});
        try {
            conn_->call(Op::demand, w);
        } catch (...) {
        }
        demand_on_ = false;
    }
}

// ---- streaming --------------------------------------------------------------------
void RemoteBackend::run(ChunkSink& sink, const std::function<bool()>& should_stop) {
    if (closed_) throw DeviceError("the time tagger has been freed");
    if (!conn_->alive()) throw DeviceError("lost the connection to the Dantagger server (" + conn_->why() + ")");
    {
        std::lock_guard<std::mutex> lock(state_mu_);
        notices_.clear();
    }
    ring_->skip_to_end();
    demand(true);
    bool in_run = false;
    std::uint64_t serial = 0;
    timestamp_t last_wm = 0;
    double saturation = -1;
    auto end_run = [&] {
        if (!in_run) return;
        RawChunk end;
        end.run_end = true;
        end.watermark = last_wm;
        sink.push(std::move(end));
        in_run = false;
    };
    ipc::RingMsg type;
    std::vector<std::uint8_t> body;
    try {
        while (!should_stop()) {
            if (!conn_->alive()) throw DeviceError("lost the connection to the Dantagger server (" + conn_->why() + ")");
            {
                std::deque<std::string> notes;
                {
                    std::lock_guard<std::mutex> lock(state_mu_);
                    notes.swap(notices_);
                }
                for (const auto& n : notes)
                    sink.log().push("shared", "another program changed the board during this measurement: " + n +
                                                   ". Streaming paused for the change; data before and after it differ.");
            }
            bool lapped = false;
            if (!ring_->next(type, body, 20, lapped)) {
                if (lapped) {
                    end_run();
                    sink.log().push("overflow", "THIS PROGRAM FELL BEHIND THE BOARD'S TAG STREAM (dantagger-server's ring "
                                                "overflowed for it): tags were lost here. The measurement has a gap, which "
                                                "its capture time does not count.");
                }
                continue;
            }
            if (type == ipc::RingMsg::chunk) {
                ipc::ChunkHead head;
                RawChunk c = ipc::decode_chunk(body, head);
                if (in_run && (c.run_begin || head.run_serial != serial)) end_run();   // missed the end
                if (!in_run && !c.run_begin) {   // joining a run in progress
                    c.run_begin = true;
                    c.run_base = head.prev_watermark;
                }
                if (head.saturation_limit != saturation) {
                    saturation = head.saturation_limit;
                    sink.set_saturation_limit(saturation);
                }
                serial = head.run_serial;
                last_wm = c.watermark;
                in_run = !c.run_end;
                sink.push(std::move(c));
            } else if (type == ipc::RingMsg::warning) {
                Reader r(body);
                const std::string kind = r.str();
                const std::string text = r.str();
                sink.log().push(kind, text);
            } else if (type == ipc::RingMsg::failure) {
                Reader r(body);
                const std::string text = r.str();
                end_run();
                {
                    std::lock_guard<std::mutex> lock(demand_mu_);
                    demand_on_ = false;   // the server dropped every demand
                    linger_until_.reset();
                }
                throw DeviceError(text);
            }
        }
    } catch (...) {
        end_run();
        throw;
    }
    end_run();
    {
        std::lock_guard<std::mutex> lock(demand_mu_);
        if (demand_on_) linger_until_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.linger_ms);
    }
    linger_cv_.notify_all();
}

// ---- settings -------------------------------------------------------------------
double RemoteBackend::set_trigger(int channel, double volts) {
    Writer w;
    w.put(static_cast<std::int32_t>(channel)).put(volts);
    const auto body = conn_->call(Op::set_trigger, w);
    Reader r(body);
    const double applied = r.get<double>();
    update_state(ipc::get_state(r));
    return applied;
}

double RemoteBackend::set_hysteresis(int channel, double ohms) {
    Writer w;
    w.put(static_cast<std::int32_t>(channel)).put(ohms);
    const auto body = conn_->call(Op::set_hysteresis, w);
    Reader r(body);
    const double applied = r.get<double>();
    update_state(ipc::get_state(r));
    return applied;
}

void RemoteBackend::set_resolution(int factor) {
    Writer w;
    w.put(static_cast<std::int32_t>(factor));
    const auto body = conn_->call(Op::set_resolution, w);
    Reader r(body);
    update_state(ipc::get_state(r));
}

void RemoteBackend::set_pulse_width(bool on, timestamp_t max_width_ps) {
    Writer w;
    w.put(static_cast<std::uint8_t>(on)).put(max_width_ps);
    const auto body = conn_->call(Op::set_pulse_width, w);
    Reader r(body);
    update_state(ipc::get_state(r));
}

void RemoteBackend::set_board_delay(int channel, timestamp_t ps) {
    Writer w;
    w.put(static_cast<std::int32_t>(channel)).put(ps);
    const auto body = conn_->call(Op::set_board_delay, w);
    Reader r(body);
    update_state(ipc::get_state(r));
}

timestamp_t RemoteBackend::board_delay(int channel) {
    check_channel(channel);
    return state().board_delay[static_cast<std::size_t>(channel - 1)];
}

double RemoteBackend::current_trigger(int channel) {
    const auto s = state();
    if (!s.have_status) return 0.0;
    return tdcctl::threshold_volts(s.status.board.dac_codes[static_cast<std::size_t>(channel - 1)]);
}

double RemoteBackend::current_hysteresis(int channel) {
    const auto s = state();
    if (!s.have_status) return kDefaultHysteresisOhms;
    return tdcctl::wiper_ohms(s.status.board.wiper(channel - 1));
}

int RemoteBackend::current_resolution() {
    const int code = state().status.gpx.written[1] >> 6U;
    return code == 1 ? 2 : code == 2 ? 4 : 1;
}

bool RemoteBackend::current_pulse_width() {
    return ((state().status.gpx.written[1] >> 4U) & 3U) == static_cast<unsigned>(kPulseWidthCombine);
}

timestamp_t RemoteBackend::max_pulse_width() const { return state().max_pulse_width_ps; }
timestamp_t RemoteBackend::min_deadtime() const { return state().min_deadtime; }
double RemoteBackend::readout_limit() const { return state().readout_limit; }
std::string RemoteBackend::serial() const { return state().serial; }

std::string RemoteBackend::model() const {
    return "Dantagger TDC (TDC-GPX2, " + release_name(state().status.design_version) + ", shared by dantagger-server)";
}

std::string RemoteBackend::info() {
    const auto body = conn_->call(Op::info, Writer{});
    Reader r(body);
    return r.str();
}

// ---- device commands ----------------------------------------------------------------
void RemoteBackend::exclusive(const char* what, bool allow_while_others_stream, const std::function<void()>& fn) {
    Writer w;
    w.str(what).put(static_cast<std::uint8_t>(allow_while_others_stream));
    conn_->call(Op::exclusive_begin, w);
    const auto first_txn = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                          std::chrono::system_clock::now().time_since_epoch())
                                                          .count())
                           << 8U;
    session_ = std::make_unique<tdcctl::Session>(*tunnel_, tdcctl::SessionOptions{}, first_txn | 0x80U);
    try {
        fn();
    } catch (...) {
        session_.reset();
        try {
            const auto body = conn_->call(Op::exclusive_end, Writer{});
            Reader r(body);
            update_state(ipc::get_state(r));
        } catch (...) {
        }
        throw;
    }
    session_.reset();
    const auto body = conn_->call(Op::exclusive_end, Writer{});
    Reader r(body);
    update_state(ipc::get_state(r));
}

tdcctl::Session& RemoteBackend::session() {
    if (!session_) throw std::runtime_error("the board's command session exists only inside an exclusive section");
    return *session_;
}

std::string RemoteBackend::automatic_setup(bool recalibrate, int ref_bits, int stop_bits) {
    Writer w;
    w.put(static_cast<std::uint8_t>(recalibrate)).put(static_cast<std::int32_t>(ref_bits)).put(static_cast<std::int32_t>(stop_bits));
    const auto body = conn_->call(Op::auto_setup, w);
    Reader r(body);
    setup_action_ = r.str();
    setup_message_ = r.str();
    update_state(ipc::get_state(r));
    return setup_message_;
}

std::string RemoteBackend::run_setup(bool force_calibrate) {
    Writer w;
    w.put(static_cast<std::uint8_t>(force_calibrate));
    const auto body = conn_->call(Op::setup, w);
    Reader r(body);
    const std::string message = r.str();
    update_state(ipc::get_state(r));
    return message;
}

void RemoteBackend::record_calibration(const std::string& note) {
    Writer w;
    w.str(note);
    const auto body = conn_->call(Op::record_calibration, w);
    Reader r(body);
    update_state(ipc::get_state(r));
}

void RemoteBackend::reopen() {
    Writer w;
    w.put(std::uint8_t{1});
    const auto body = conn_->call(Op::open_board, w);
    Reader r(body);
    update_state(ipc::get_state(r));
}

ipc::BoardState RemoteBackend::refresh_status() {
    Writer w;
    w.put(std::uint8_t{1});
    const auto body = conn_->call(Op::status, w);
    Reader r(body);
    update_state(ipc::get_state(r));
    return state();
}

tdcctl::Response RemoteBackend::last_status() const { return state().status; }

void RemoteBackend::note_response(const tdcctl::Response& r) {
    std::lock_guard<std::mutex> lock(state_mu_);
    if (r.design_version == 0) return;
    state_.status = r;
    state_.have_status = true;
}

bool RemoteBackend::set_up() const { return state().set_up; }
double RemoteBackend::refclk_hz() const { return state().refclk_hz; }
int RemoteBackend::compact_mode() const { return state().compact_mode; }
bool RemoteBackend::simulated() const { return state().simulated; }
std::string RemoteBackend::usb_speed() const { return state().usb_speed; }
std::string RemoteBackend::usb_note() const { return state().usb_note; }
std::vector<std::string> RemoteBackend::open_notes() const { return state().open_notes; }
std::string RemoteBackend::board_setup_message() const { return state().setup_message; }

std::optional<std::array<std::uint8_t, tdcctl::kGpxRegisters>> RemoteBackend::policy_bytes(std::string* text) const {
    const auto s = state();
    if (text) *text = s.policy_text;
    if (!s.policy_ok) return std::nullopt;
    return s.policy_bytes;
}

RateMonitor::Snapshot RemoteBackend::rates() const { return ipc::to_snapshot(ring_->status()); }
ipc::StatusBlock RemoteBackend::server_status() const { return ring_->status(); }

std::shared_ptr<Recording> RemoteBackend::start_recording(const RecordingOptions& options) {
    Writer w;
    ipc::put_recording_options(w, options);
    const auto body = conn_->call(Op::record_start, w);
    Reader r(body);
    const auto id = r.get<std::uint64_t>();
    Connection* c = conn_.get();
    return std::make_shared<RemoteRecording>([c](Op op, const Writer& args) { return c->call(op, args); }, id, options.path);
}

std::vector<RemoteBackend::ClientInfo> RemoteBackend::clients() {
    const auto body = conn_->call(Op::clients, Writer{});
    Reader r(body);
    std::vector<ClientInfo> out;
    const auto n = r.get<std::uint32_t>();
    for (std::uint32_t i = 0; i < n; ++i) {
        ClientInfo c;
        c.id = r.get<std::uint64_t>();
        c.name = r.str();
        c.pid = r.get<std::int32_t>();
        c.measuring = r.get<std::uint8_t>() != 0;
        out.push_back(c);
    }
    return out;
}

}  // namespace dt
