#include "server.hpp"

#include "ipc.hpp"
#include "rate_monitor.hpp"
#include "recorder.hpp"

#include "au2ft601/transport.hpp"
#include "tdcctl/tdc_session.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <deque>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

namespace dt {

using ipc::BoardState;
using ipc::ErrorClass;
using ipc::Op;
using ipc::Reader;
using ipc::Writer;

namespace {

std::string now_text() {
    char buf[32];
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", std::localtime(&t));
    char out[48];
    std::snprintf(out, sizeof out, "%s.%03d", buf, static_cast<int>(ms));
    return out;
}

// The board's chunks into the ring.  Board delays are applied here: channel c
// moves by delay[c]; every bound (watermark, run base, specials) moves by the
// smallest delay, so "every later event >= watermark" still holds.
class Publisher final : public ChunkSink {
public:
    explicit Publisher(ipc::RingWriter& ring) : ring_(ring) {}

    void push(RawChunk&& c) override {
        const timestamp_t mind = *std::min_element(delay_.begin(), delay_.end());
        bool any = false;
        for (auto d : delay_) any |= d != 0;
        if (any) {
            for (int k = 0; k < kNumChannels; ++k) {
                const timestamp_t d = delay_[static_cast<std::size_t>(k)];
                if (d != 0)
                    for (auto& t : c.events[k]) t += d;
            }
            c.watermark += mind;
            c.run_base += mind;
            for (auto& s : c.specials) s.time += mind;
        }
        ipc::ChunkHead h;
        if (c.run_begin) {
            ++run_serial_;
            base_ = c.run_base;
            prev_wm_ = c.run_base;
        }
        h.run_serial = run_serial_;
        h.flags = (c.run_begin ? 1U : 0U) | (c.run_end ? 2U : 0U);
        h.run_base = base_;
        h.prev_watermark = prev_wm_;
        h.watermark = c.watermark;
        h.saturation_limit = saturation_;
        ipc::encode_chunk(c, h, ring_);
        prev_wm_ = c.watermark;
        chunks_.fetch_add(1);
        std::size_t n = 0;
        for (const auto& e : c.events) n += e.size();
        events_.fetch_add(n);
    }
    WarningLog& log() override { return log_; }
    void set_saturation_limit(double v) override { saturation_ = v; }

    void publish_text(ipc::RingMsg type, const std::vector<std::string>& texts) {
        Writer w;
        for (const auto& t : texts) w.str(t);
        ring_.publish(type, {{w.data().data(), w.data().size()}});
    }

    std::array<timestamp_t, kNumChannels> delay_{};   // between runs only (the token holder)
    std::atomic<std::uint64_t> chunks_{0};
    std::atomic<std::uint64_t> events_{0};

private:
    ipc::RingWriter& ring_;
    WarningLog log_;
    std::atomic<double> saturation_{0};
    std::uint64_t run_serial_{0};
    timestamp_t base_{0};
    timestamp_t prev_wm_{0};
};

struct Client {
    std::uint64_t id{0};
    int sock{-1};
    std::string name{"?"};
    int pid{0};
    std::mutex send_mu;
    bool demand{false};                  // Impl::mu_
    bool in_exclusive{false};            // Impl::mu_: holds the board for its own session
    std::string exclusive_what;
    std::vector<std::uint64_t> recordings;   // Impl::mu_
    // board lane
    std::mutex qmu;
    std::condition_variable qcv;
    std::deque<std::vector<std::uint8_t>> queue;
    bool quit{false};
    std::thread reader;
    std::thread worker;
    std::atomic<bool> finished{false};
    std::string label() const { return name + " (pid " + std::to_string(pid) + ")"; }
};

}  // namespace

struct Server::Impl {
    ServerOptions opt;
    std::string socket_path;
    int listen_fd{-1};
    int lock_fd{-1};
    ipc::RingWriter ring;
    Publisher publisher;
    std::shared_ptr<RateMonitor> rates{std::make_shared<RateMonitor>()};

    std::mutex mu_;
    std::condition_variable cv_;
    bool quit_{false};
    std::map<std::uint64_t, std::shared_ptr<Client>> clients_;
    std::uint64_t next_client_{1};
    std::shared_ptr<TdcBackend> board_;
    std::string open_error_;
    std::uint64_t token_owner_{0};       // client id holding the board (0: none)
    int token_depth_{0};
    std::string token_what_;
    std::atomic<bool> paused_{false};
    std::atomic<int> demand_count_{0};
    bool streaming_{false};
    std::atomic<bool> stop_flag_{false};
    std::atomic<std::uint64_t> state_seq_{0};
    struct Rec {
        std::uint64_t owner;
        std::shared_ptr<StreamRecorder> rec;
        std::shared_ptr<TdcBackend> board;
    };
    std::map<std::uint64_t, Rec> recordings_;
    std::uint64_t next_recording_{1};

    std::thread accept_thread, stream_thread, status_thread;
    std::mutex done_mu;
    std::condition_variable done_cv;
    bool done{false};

    explicit Impl(ServerOptions o)
        : opt(std::move(o)), ring(opt.ring_bytes), publisher(ring) {
        opt.board.setup = SetupMode::none;
        socket_path = opt.socket_path.empty() ? ipc::default_socket_path() : opt.socket_path;
    }

    // ---- logging ------------------------------------------------------------------
    void log(int level, const std::string& text, std::uint64_t except = 0) {
        static const char* names[] = {"info", "ok", "warn", "error"};
        if (!opt.quiet) {
            std::fprintf(stderr, "%s [%s] %s\n", now_text().c_str(), names[std::clamp(level, 0, 3)], text.c_str());
            std::fflush(stderr);
        }
        Writer w = ipc::begin(ipc::Kind::event, 0, static_cast<std::uint16_t>(ipc::Event::log));
        w.put(static_cast<std::uint8_t>(level)).str(text);
        broadcast(w, except);
    }

    void broadcast(const Writer& w, std::uint64_t except = 0) {
        std::vector<std::shared_ptr<Client>> cs;
        {
            std::lock_guard<std::mutex> lock(mu_);
            for (auto& [id, c] : clients_)
                if (id != except) cs.push_back(c);
        }
        for (auto& c : cs) {
            std::lock_guard<std::mutex> lock(c->send_mu);
            ipc::send_message(c->sock, w.data());
        }
    }

    // ---- board state --------------------------------------------------------------
    std::shared_ptr<TdcBackend> board() {
        std::lock_guard<std::mutex> lock(mu_);
        return board_;
    }

    BoardState state() {
        BoardState s;
        s.seq = ++state_seq_;
        std::shared_ptr<TdcBackend> b;
        {
            std::lock_guard<std::mutex> lock(mu_);
            b = board_;
            s.error = open_error_;
            s.streaming = streaming_;
            s.clients = static_cast<std::uint32_t>(clients_.size());
        }
        s.board_delay = publisher.delay_;
        s.open = b != nullptr;
        if (!b) return s;
        s.serial = b->serial();
        s.simulated = b->simulated();
        s.usb_speed = b->usb_speed();
        s.usb_note = b->usb_note();
        s.open_notes = b->open_notes();
        s.setup_action = b->setup_action();
        s.setup_message = b->setup_message();
        s.refclk_hz = b->refclk_hz();
        s.compact_mode = b->compact_mode();
        s.status = b->last_status();
        s.have_status = s.status.design_version != 0;
        try {
            s.set_up = b->set_up();
        } catch (const std::exception&) {
            s.set_up = false;
        }
        try {
            s.policy_bytes = b->policy_config().bytes();
            s.policy_ok = true;
            s.policy_text = tdcctl::describe_gpx_config(s.policy_bytes);
        } catch (const std::exception& e) {
            s.policy_ok = false;
            s.policy_text = e.what();
        }
        s.max_pulse_width_ps = b->max_pulse_width();
        s.readout_limit = b->readout_limit();
        s.min_deadtime = b->min_deadtime();
        return s;
    }

    void broadcast_state(std::uint64_t origin, const std::string& what) {
        Writer w = ipc::begin(ipc::Kind::event, 0, static_cast<std::uint16_t>(ipc::Event::board_state));
        w.put(origin).str(what);
        ipc::put_state(w, state());
        broadcast(w);
    }

    // ---- the board token: one holder at a time, streaming paused meanwhile ---------
    void acquire(Client& c, const std::string& what, bool allow_while_others_stream) {
        std::unique_lock<std::mutex> lock(mu_);
        if (token_owner_ == c.id) {
            ++token_depth_;
            return;
        }
        if (!cv_.wait_for(lock, std::chrono::seconds(120), [&] { return quit_ || token_owner_ == 0; })) {
            std::string who = "another client";
            if (auto it = clients_.find(token_owner_); it != clients_.end()) who = it->second->label();
            throw SettingsBusyError("the TDC board is busy: " + who + " is running \"" + token_what_ +
                                    "\" (waited 2 minutes)");
        }
        if (quit_) throw DeviceError("the Dantagger server is shutting down");
        if (!allow_while_others_stream) {
            std::string others;
            for (auto& [id, k] : clients_)
                if (id != c.id && k->demand) others += (others.empty() ? "" : ", ") + k->label();
            if (!others.empty())
                throw SettingsBusyError("stop the running measurements before: " + what +
                                        " (other programs are measuring on this board: " + others + ")");
        }
        token_owner_ = c.id;
        token_depth_ = 1;
        token_what_ = what;
        paused_.store(true);
        stop_flag_.store(true);
        cv_.notify_all();
        cv_.wait(lock, [&] { return !streaming_; });
    }

    void release(Client& c) {
        std::lock_guard<std::mutex> lock(mu_);
        if (token_owner_ != c.id) return;
        if (--token_depth_ > 0) return;
        token_owner_ = 0;
        token_what_.clear();
        paused_.store(false);
        cv_.notify_all();
    }

    template <class F>
    void with_board(Client& c, const std::string& what, bool allow_while_others_stream, F&& fn) {
        acquire(c, what, allow_while_others_stream);
        try {
            auto b = board();
            if (!b) {
                ensure_open();
                b = board();
            }
            fn(*b);
        } catch (...) {
            release(c);
            throw;
        }
        release(c);
    }

    // Only with the token (or before any client exists).
    void ensure_open() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (board_) return;
        }
        try {
            auto b = std::make_shared<TdcBackend>(opt.board);
            b->add_tap(rates);
            {
                std::lock_guard<std::mutex> lock(mu_);
                board_ = b;
                open_error_.clear();
            }
            log(1, "board open: " + b->serial() + " (USB " + b->usb_speed() + "), " +
                       release_name(b->last_status().design_version) + "; " + b->setup_message());
            for (const auto& n : b->open_notes()) log(2, "on open: " + n);
        } catch (const std::exception& e) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                open_error_ = e.what();
            }
            log(3, std::string("cannot open the board: ") + e.what());
            throw DeviceError(e.what());
        }
    }

    void close_board() {
        std::shared_ptr<TdcBackend> b;
        {
            std::lock_guard<std::mutex> lock(mu_);
            b = std::move(board_);
            board_.reset();
        }
        if (!b) return;
        b->remove_tap(rates.get());
        try {
            b->close();
        } catch (...) {
        }
    }

    // After a failed run (the stream thread, still in its streaming phase): stop
    // a run the FPGA may still be streaming and check that it answers.  A board
    // that does not is closed, so the next client that measures opens it again
    // (after the Ft+ USB cable is replugged, the case of 2026-12-08) instead of
    // every later run failing on the stale handle.
    void recover_after_failure(TdcBackend& b) {
        try {
            b.recover_session();
            log(1, "the board answers again after the failed run");
        } catch (const std::exception& e) {
            log(3, std::string(e.what()) +
                       "; closing it: the next client that measures opens it again (if it keeps failing, replug the "
                       "Ft+ USB cable: the Au reset does not reset the FT601)");
            close_board();
            broadcast_state(0, "the board was closed after a failed run");
        }
    }

    // ---- streaming ----------------------------------------------------------------
    void stream_loop() {
        set_thread_name("dt-srv-stream");
        while (true) {
            std::shared_ptr<TdcBackend> b;
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [&] { return quit_ || (token_owner_ == 0 && demand_count_.load() > 0); });
                if (quit_) return;
                b = board_;
                streaming_ = true;   // token holders wait for the end of this phase (acquire)
                stop_flag_.store(false);
            }
            try {
                if (!b) {   // closed after a failure (or never opened): open it again for this run
                    ensure_open();
                    b = board();
                    if (!b) throw DeviceError("the TDC board is not open");
                }
                b->run(publisher, [this] {
                    return stop_flag_.load() || paused_.load() || demand_count_.load() == 0;
                });
            } catch (const std::exception& e) {
                publisher.publish_text(ipc::RingMsg::failure, {e.what()});
                log(3, std::string("run failed: ") + e.what());
                {
                    std::lock_guard<std::mutex> lock(mu_);
                    for (auto& [id, c] : clients_) c->demand = false;
                    demand_count_.store(0);
                }
                if (b) recover_after_failure(*b);
            }
            {
                std::lock_guard<std::mutex> lock(mu_);
                streaming_ = false;
            }
            cv_.notify_all();
        }
    }

    void status_loop() {
        set_thread_name("dt-srv-status");
        while (true) {
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait_for(lock, std::chrono::milliseconds(100), [&] { return quit_; });
                if (quit_) return;
            }
            for (auto& [kind, text] : publisher.log().take()) {
                publisher.publish_text(ipc::RingMsg::warning, {kind, text});
                if (!opt.quiet) log(2, "[" + kind + "] " + text);
            }
            ipc::StatusBlock s;
            const auto r = rates->snapshot();
            s.rate_active = r.active ? 1 : 0;
            for (int c = 0; c < kNumChannels; ++c) {
                s.rate_hz[c] = r.rate_hz[static_cast<std::size_t>(c)];
                s.events[c] = r.events[static_cast<std::size_t>(c)];
            }
            s.dropped_hz = r.dropped_hz;
            s.dropped = r.dropped;
            s.fpga_seconds = r.fpga_seconds;
            s.runs = r.runs;
            s.chunks = publisher.chunks_.load();
            s.bytes = ring.position();
            s.board_state_seq = state_seq_.load();
            {
                std::lock_guard<std::mutex> lock(mu_);
                s.streaming = streaming_ ? 1 : 0;
                s.clients = static_cast<std::uint32_t>(clients_.size());
                s.demand_clients = static_cast<std::uint32_t>(demand_count_.load());
                s.board_open = board_ ? 1 : 0;
            }
            ring.set_status(s);
        }
    }

    void set_demand(Client& c, bool on) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (c.demand == on) return;
            c.demand = on;
            int n = 0;
            for (auto& [id, k] : clients_) n += k->demand ? 1 : 0;
            demand_count_.store(n);
        }
        cv_.notify_all();
    }

    // ---- clients ------------------------------------------------------------------
    void accept_loop() {
        set_thread_name("dt-srv-accept");
        while (true) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (quit_) break;
            }
            pollfd p{listen_fd, POLLIN, 0};
            const int k = ::poll(&p, 1, 200);
            reap();
            if (k <= 0) continue;
            const int s = ::accept4(listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
            if (s < 0) continue;
            auto c = std::make_shared<Client>();
            c->sock = s;
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (quit_) {
                    ::close(s);
                    break;
                }
                c->id = next_client_++;
                clients_[c->id] = c;
            }
            c->worker = std::thread([this, c] { worker_loop(c); });
            c->reader = std::thread([this, c] { reader_loop(c); });
        }
    }

    void reap() {
        std::vector<std::shared_ptr<Client>> dead;
        {
            std::lock_guard<std::mutex> lock(done_mu);
            for (auto it = zombies_.begin(); it != zombies_.end();) {
                if ((*it)->finished.load()) {
                    dead.push_back(*it);
                    it = zombies_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& c : dead) {
            if (c->reader.joinable()) c->reader.join();
            if (c->worker.joinable()) c->worker.join();
            ::close(c->sock);
        }
    }
    std::vector<std::shared_ptr<Client>> zombies_;

    void reply_ok(Client& c, std::uint32_t id, std::uint16_t op, const Writer& payload, int fd = -1) {
        Writer w = ipc::begin(ipc::Kind::reply, id, op);
        w.put(static_cast<std::uint8_t>(ErrorClass::none));
        w.data().insert(w.data().end(), payload.data().begin(), payload.data().end());
        std::lock_guard<std::mutex> lock(c.send_mu);
        ipc::send_message(c.sock, w.data(), fd);
    }

    void reply_error(Client& c, std::uint32_t id, std::uint16_t op, ErrorClass cls, const std::string& text) {
        Writer w = ipc::begin(ipc::Kind::reply, id, op);
        w.put(static_cast<std::uint8_t>(cls)).str(text);
        std::lock_guard<std::mutex> lock(c.send_mu);
        ipc::send_message(c.sock, w.data());
    }

    static bool fast_lane(Op op) {
        switch (op) {
        case Op::hello:
        case Op::bye:
        case Op::demand:
        case Op::record_progress:
        case Op::clients:
        case Op::info:
        case Op::shutdown: return true;
        default: return false;
        }
    }

    void reader_loop(std::shared_ptr<Client> c) {
        set_thread_name("dt-srv-client");
        std::vector<std::uint8_t> msg;
        bool said_bye = false;
        while (ipc::recv_message(c->sock, msg)) {
            Reader r(msg);
            ipc::Head h;
            try {
                h = ipc::read_head(r);
            } catch (const std::exception&) {
                break;
            }
            const Op op = static_cast<Op>(h.op);
            if (op == Op::bye) {
                stop_worker(*c);
                cleanup(*c, "left");
                reply_ok(*c, h.id, h.op, Writer{});
                said_bye = true;
                break;
            }
            if (fast_lane(op)) {
                handle(*c, msg);
            } else {
                std::lock_guard<std::mutex> lock(c->qmu);
                c->queue.push_back(msg);
                c->qcv.notify_one();
            }
        }
        if (!said_bye) {
            stop_worker(*c);
            cleanup(*c, "disconnected");
        }
        {
            std::lock_guard<std::mutex> lock(done_mu);
            zombies_.push_back(c);
        }
        c->finished.store(true);
    }

    void stop_worker(Client& c) {
        {
            std::lock_guard<std::mutex> lock(c.qmu);
            c.quit = true;
        }
        c.qcv.notify_all();
        if (c.worker.joinable() && c.worker.get_id() != std::this_thread::get_id()) c.worker.join();
    }

    void worker_loop(std::shared_ptr<Client> c) {
        set_thread_name("dt-srv-board");
        while (true) {
            std::vector<std::uint8_t> msg;
            {
                std::unique_lock<std::mutex> lock(c->qmu);
                c->qcv.wait(lock, [&] { return c->quit || !c->queue.empty(); });
                if (c->queue.empty()) return;   // quit
                msg = std::move(c->queue.front());
                c->queue.pop_front();
            }
            handle(*c, msg);
        }
    }

    // A client goes away: its demand, its exclusive section and its recordings end.
    void cleanup(Client& c, const std::string& how) {
        set_demand(c, false);
        bool held = false, mid_section = false;
        std::vector<std::uint64_t> recs;
        {
            std::lock_guard<std::mutex> lock(mu_);
            held = token_owner_ == c.id;
            mid_section = c.in_exclusive;
            c.in_exclusive = false;
            recs = c.recordings;
            c.recordings.clear();
        }
        if (held) {
            if (mid_section) {
                if (auto b = board()) {
                    try {
                        b->recover_session();
                    } catch (const std::exception& e) {
                        log(3, "after " + c.label() + " left mid-command, the board did not recover: " + e.what());
                    }
                }
            }
            std::lock_guard<std::mutex> lock(mu_);
            token_owner_ = 0;
            token_depth_ = 0;
            token_what_.clear();
            paused_.store(false);
            cv_.notify_all();
        }
        for (auto id : recs) finish_recording(id);
        {
            std::lock_guard<std::mutex> lock(mu_);
            clients_.erase(c.id);
        }
        cv_.notify_all();
        if (c.pid != 0) log(0, "client " + c.label() + " " + how);
    }

    RecordingProgress finish_recording(std::uint64_t id) {
        Rec rec;
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto it = recordings_.find(id);
            if (it == recordings_.end()) throw std::invalid_argument("no such recording");
            rec = it->second;
            recordings_.erase(it);
        }
        if (rec.board) rec.board->remove_tap(rec.rec.get());
        rec.rec->finish();
        return rec.rec->progress();
    }

    // ---- requests -----------------------------------------------------------------
    void handle(Client& c, const std::vector<std::uint8_t>& msg) {
        Reader r(msg);
        const ipc::Head h = ipc::read_head(r);
        const Op op = static_cast<Op>(h.op);
        try {
            Writer out;
            int fd = -1;
            execute(c, op, r, out, fd);
            reply_ok(c, h.id, h.op, out, fd);
        } catch (const std::exception& e) {
            reply_error(c, h.id, h.op, ipc::classify(e), e.what());
        }
    }

    static std::string volts_text(double v) {
        char b[32];
        std::snprintf(b, sizeof b, "%.4f V", v);
        return b;
    }

    void execute(Client& c, Op op, Reader& r, Writer& out, int& fd) {
        switch (op) {
        case Op::hello: {
            const auto proto = r.get<std::uint32_t>();
            if (proto != ipc::kProtocolVersion)
                throw std::runtime_error("this Dantagger server speaks protocol " + std::to_string(ipc::kProtocolVersion) +
                                         ", the client " + std::to_string(proto) + ": rebuild (build.py) and restart the server");
            c.name = r.str();
            c.pid = r.get<std::int32_t>();
            log(0, "client " + c.label() + " connected", c.id);
            out.put(c.id).put(static_cast<std::uint64_t>(ring.capacity()));
            ipc::put_state(out, state());
            fd = ring.fd();
            return;
        }
        case Op::demand: {
            set_demand(c, r.get<std::uint8_t>() != 0);
            return;
        }
        case Op::open_board: {
            const bool reopen = r.get<std::uint8_t>() != 0;
            acquire(c, reopen ? "reopen the board" : "open the board", true);
            try {
                if (reopen) {
                    close_board();
                    log(0, c.label() + " reopens the board");
                }
                ensure_open();
            } catch (...) {
                release(c);
                throw;
            }
            release(c);
            ipc::put_state(out, state());
            if (reopen) broadcast_state(c.id, "the board was reopened");
            return;
        }
        case Op::auto_setup: {
            const bool recal = r.get<std::uint8_t>() != 0;
            const int ref = r.get<std::int32_t>();
            const int stop = r.get<std::int32_t>();
            std::string action, message;
            bool others;
            {
                std::lock_guard<std::mutex> lock(mu_);
                others = clients_.size() > 1;
            }
            with_board(c, "board setup", true, [&](TdcBackend& b) {
                message = b.automatic_setup(recal, ref, stop, others);
                action = b.setup_action();
            });
            out.str(action).str(message);
            ipc::put_state(out, state());
            if (action != "skipped") {
                log(1, c.label() + ": board setup: " + message);
                broadcast_state(c.id, "board setup (" + action + ")");
            }
            return;
        }
        case Op::setup: {
            const bool force = r.get<std::uint8_t>() != 0;
            std::string message;
            with_board(c, "board setup", false, [&](TdcBackend& b) { message = b.run_setup(force); });
            out.str(message);
            ipc::put_state(out, state());
            log(1, c.label() + ": board setup: " + message);
            broadcast_state(c.id, "board setup");
            return;
        }
        case Op::set_trigger: {
            const int ch = r.get<std::int32_t>();
            const double v = r.get<double>();
            check_channel(ch);
            double applied = 0;
            with_board(c, "trigger level", true, [&](TdcBackend& b) { applied = b.set_trigger(ch, v); });
            out.put(applied);
            ipc::put_state(out, state());
            broadcast_state(c.id, "trigger level " + std::to_string(ch) + " = " + volts_text(applied));
            return;
        }
        case Op::set_hysteresis: {
            const int ch = r.get<std::int32_t>();
            const double v = r.get<double>();
            check_channel(ch);
            double applied = 0;
            with_board(c, "hysteresis", true, [&](TdcBackend& b) { applied = b.set_hysteresis(ch, v); });
            out.put(applied);
            ipc::put_state(out, state());
            broadcast_state(c.id, "hysteresis " + std::to_string(ch) + " = " + std::to_string(static_cast<int>(applied)) + " ohm");
            return;
        }
        case Op::set_resolution: {
            const int f = r.get<std::int32_t>();
            with_board(c, "resolution", true, [&](TdcBackend& b) { b.set_resolution(f); });
            ipc::put_state(out, state());
            broadcast_state(c.id, "resolution x" + std::to_string(f));
            return;
        }
        case Op::set_pulse_width: {
            const bool on = r.get<std::uint8_t>() != 0;
            const auto max = r.get<timestamp_t>();
            with_board(c, "pulse-width mode", true, [&](TdcBackend& b) { b.set_pulse_width(on, max); });
            ipc::put_state(out, state());
            broadcast_state(c.id, on ? "pulse-width mode on" : "pulse-width mode off");
            return;
        }
        case Op::set_board_delay: {
            const int ch = r.get<std::int32_t>();
            const auto ps = r.get<timestamp_t>();
            check_channel(ch);
            with_board(c, "board delay", true, [&](TdcBackend&) { publisher.delay_[static_cast<std::size_t>(ch - 1)] = ps; });
            ipc::put_state(out, state());
            broadcast_state(c.id, "board delay " + std::to_string(ch) + " = " + std::to_string(ps) + " ps");
            return;
        }
        case Op::status: {
            const bool refresh = r.get<std::uint8_t>() != 0;
            bool idle;
            {
                std::lock_guard<std::mutex> lock(mu_);
                idle = !streaming_ && token_owner_ == 0 && demand_count_.load() == 0 && board_;
            }
            if (refresh && idle) {
                try {
                    with_board(c, "status", true, [&](TdcBackend& b) { b.note_response(b.session().status()); });
                } catch (const std::exception&) {
                    // the cached state then (the failure reaches whoever streams next)
                }
            }
            ipc::put_state(out, state());
            return;
        }
        case Op::exclusive_begin: {
            const std::string what = r.str();
            const bool allow = r.get<std::uint8_t>() != 0;
            acquire(c, what, allow);
            try {
                if (!board()) ensure_open();
            } catch (...) {
                release(c);
                throw;
            }
            std::lock_guard<std::mutex> lock(mu_);
            c.in_exclusive = true;
            c.exclusive_what = what;
            return;
        }
        case Op::exclusive_end: {
            std::string what;
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (token_owner_ != c.id || !c.in_exclusive) throw std::runtime_error("no exclusive section to end");
                c.in_exclusive = false;
                what = c.exclusive_what;
            }
            if (auto b = board()) {
                try {
                    b->note_response(b->session().status());
                } catch (const std::exception& e) {
                    log(2, "STATUS after " + c.label() + "'s " + what + " failed: " + e.what());
                }
            }
            release(c);
            ipc::put_state(out, state());
            broadcast_state(c.id, what);
            return;
        }
        case Op::xfer_write:
        case Op::xfer_read:
        case Op::xfer_pipe_begin:
        case Op::xfer_pipe_end: {
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (token_owner_ != c.id || !c.in_exclusive)
                    throw std::runtime_error("board commands from a client need an exclusive section");
            }
            auto b = board();
            if (!b) throw DeviceError("the TDC board is not open");
            auto& t = b->transport();
            if (op == Op::xfer_write) {
                const auto timeout = r.get<std::uint32_t>();
                const auto data = r.bytes();
                const auto res = t.write(data.data(), data.size(), timeout);
                out.put(static_cast<std::uint8_t>(res.status)).put(static_cast<std::uint64_t>(res.bytes)).put(res.native_status).str(res.detail);
            } else if (op == Op::xfer_read) {
                const auto cap = std::min<std::uint64_t>(r.get<std::uint64_t>(), 4u << 20);
                const auto timeout = r.get<std::uint32_t>();
                std::vector<std::uint8_t> buf(static_cast<std::size_t>(cap));
                const auto res = t.read(buf.data(), buf.size(), timeout);
                out.put(static_cast<std::uint8_t>(res.status)).put(static_cast<std::uint64_t>(res.bytes)).put(res.native_status).str(res.detail);
                out.bytes(buf.data(), std::min(res.bytes, buf.size()));
            } else if (op == Op::xfer_pipe_begin) {
                const auto bytes = r.get<std::uint64_t>();
                const auto depth = r.get<std::uint32_t>();
                out.put(static_cast<std::uint32_t>(t.begin_pipelined_reads(static_cast<std::size_t>(bytes), depth)));
            } else {
                const auto rest = t.end_pipelined_reads();
                out.bytes(rest.data(), rest.size());
            }
            return;
        }
        case Op::record_calibration: {
            const std::string note = r.str();
            with_board(c, "record calibration", true, [&](TdcBackend& b) { b.record_calibration(note); });
            ipc::put_state(out, state());
            return;
        }
        case Op::info: {
            std::ostringstream o;
            if (auto b = board()) o << b->info();
            else o << "TDC board not open: " << state().error << "\n";
            std::lock_guard<std::mutex> lock(mu_);
            o << "  shared by dantagger-server (" << socket_path << "), clients:";
            for (auto& [id, k] : clients_) o << " " << k->label() << (k->demand ? " [measuring]" : "");
            o << "\n";
            out.str(o.str());
            return;
        }
        case Op::record_start: {
            const auto o = ipc::get_recording_options(r);
            auto b = board();
            if (!b) throw DeviceError("the TDC board is not open");
            auto rec = std::make_shared<StreamRecorder>(o);
            b->add_tap(rec);
            std::uint64_t id;
            {
                std::lock_guard<std::mutex> lock(mu_);
                id = next_recording_++;
                recordings_[id] = Rec{c.id, rec, b};
                c.recordings.push_back(id);
            }
            log(0, c.label() + " records raw tags to " + o.path);
            out.put(id);
            return;
        }
        case Op::record_progress: {
            const auto id = r.get<std::uint64_t>();
            std::shared_ptr<StreamRecorder> rec;
            {
                std::lock_guard<std::mutex> lock(mu_);
                auto it = recordings_.find(id);
                if (it == recordings_.end()) throw std::invalid_argument("no such recording");
                rec = it->second.rec;
            }
            ipc::put_progress(out, rec->progress());
            return;
        }
        case Op::record_finish: {
            const auto id = r.get<std::uint64_t>();
            {
                std::lock_guard<std::mutex> lock(mu_);
                c.recordings.erase(std::remove(c.recordings.begin(), c.recordings.end(), id), c.recordings.end());
            }
            ipc::put_progress(out, finish_recording(id));
            return;
        }
        case Op::clients: {
            std::lock_guard<std::mutex> lock(mu_);
            out.put(static_cast<std::uint32_t>(clients_.size()));
            for (auto& [id, k] : clients_)
                out.put(id).str(k->name).put(static_cast<std::int32_t>(k->pid)).put(static_cast<std::uint8_t>(k->demand));
            return;
        }
        case Op::shutdown: {
            log(0, "shutdown requested by " + c.label());
            std::thread([this] { request_shutdown(); }).detach();
            return;
        }
        case Op::bye: return;
        }
        throw std::runtime_error("unknown request " + std::to_string(static_cast<int>(op)));
    }

    void request_shutdown() {
        std::lock_guard<std::mutex> lock(done_mu);
        done = true;
        done_cv.notify_all();
    }

    void stop_all() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (quit_) return;
            quit_ = true;
            stop_flag_.store(true);
        }
        cv_.notify_all();
        if (accept_thread.joinable()) accept_thread.join();
        std::vector<std::shared_ptr<Client>> cs;
        {
            std::lock_guard<std::mutex> lock(mu_);
            for (auto& [id, c] : clients_) cs.push_back(c);
        }
        for (auto& c : cs) ::shutdown(c->sock, SHUT_RDWR);
        // Readers end (EOF), clean up and become zombies.
        for (int i = 0; i < 500; ++i) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (clients_.empty()) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        for (int i = 0; i < 100; ++i) {
            reap();
            std::lock_guard<std::mutex> lock(done_mu);
            if (zombies_.empty()) break;
        }
        if (stream_thread.joinable()) stream_thread.join();
        if (status_thread.joinable()) status_thread.join();
        std::vector<std::uint64_t> recs;
        {
            std::lock_guard<std::mutex> lock(mu_);
            for (auto& [id, rec] : recordings_) recs.push_back(id);
        }
        for (auto id : recs) {
            try {
                finish_recording(id);
            } catch (...) {
            }
        }
        close_board();
        if (listen_fd >= 0) ::close(listen_fd);
        ::unlink(socket_path.c_str());
        if (lock_fd >= 0) ::close(lock_fd);
        request_shutdown();
    }
};

Server::Server(ServerOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {
    auto& m = *impl_;
    // One server per socket: a lock file, and nobody answering on the socket.
    const std::string lock_path = m.socket_path + ".lock";
    m.lock_fd = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (m.lock_fd < 0 || ::flock(m.lock_fd, LOCK_EX | LOCK_NB) != 0) {
        if (m.lock_fd >= 0) ::close(m.lock_fd);
        throw std::runtime_error("a Dantagger server is already running on " + m.socket_path);
    }
    if (const int s = ipc::connect_unix(m.socket_path); s >= 0) {
        ::close(s);
        ::close(m.lock_fd);
        throw std::runtime_error("a Dantagger server is already running on " + m.socket_path);
    }
    m.listen_fd = ipc::listen_unix(m.socket_path);
    m.log(0, "dantagger-server listening on " + m.socket_path + " (tag ring " +
                 std::to_string(m.ring.capacity() >> 20) + " MiB)");
    if (m.opt.open_at_start) {
        try {
            m.ensure_open();
        } catch (const std::exception&) {
            // kept in open_error_; retried when a client asks
        }
    }
    m.stream_thread = std::thread([&m] { m.stream_loop(); });
    m.status_thread = std::thread([&m] { m.status_loop(); });
    m.accept_thread = std::thread([&m] { m.accept_loop(); });
}

Server::~Server() {
    try {
        impl_->stop_all();
    } catch (...) {
    }
}

const std::string& Server::socket_path() const { return impl_->socket_path; }

void Server::wait() {
    std::unique_lock<std::mutex> lock(impl_->done_mu);
    impl_->done_cv.wait(lock, [&] { return impl_->done; });
}

void Server::shutdown() { impl_->stop_all(); }

void Server::request_stop() { impl_->request_shutdown(); }

namespace {
std::mutex g_in_process_mu;
std::map<std::string, std::unique_ptr<Server>>& in_process() {
    static std::map<std::string, std::unique_ptr<Server>> m;
    return m;
}
}  // namespace

std::string Server::start_in_process(const std::string& key, ServerOptions options) {
    std::lock_guard<std::mutex> lock(g_in_process_mu);
    auto& m = in_process();
    if (auto it = m.find(key); it != m.end()) return it->second->socket_path();
    if (options.socket_path.empty()) {
        std::string tag;
        for (char ch : key) tag += std::isalnum(static_cast<unsigned char>(ch)) ? ch : '_';
        if (tag.size() > 40) tag = tag.substr(tag.size() - 40);
        options.socket_path = ipc::runtime_dir() + "/inproc-" + std::to_string(::getpid()) + "-" + tag + ".sock";
    }
    auto s = std::make_unique<Server>(std::move(options));
    const std::string path = s->socket_path();
    m[key] = std::move(s);
    return path;
}

void Server::stop_in_process() {
    std::map<std::string, std::unique_ptr<Server>> old;
    {
        std::lock_guard<std::mutex> lock(g_in_process_mu);
        old.swap(in_process());
    }
    old.clear();
}

}  // namespace dt
