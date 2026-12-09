// dantagger-server with several clients, on the simulated FPGA (its realtime
// signals: core/sim_signals.hpp).  Build and run: build.py --tests
// (build/server_tests).
//
// Covers: two clients measuring at once (one joins the other's run), board
// settings shared and announced (the "shared" warning), board delays for
// every client vs input delays for one, exclusive sections refused while
// another client measures, a client leaving inside a section, the tag ring
// lapping a slow reader, and a board that stops answering (the failure
// reaches every client; the server streams again afterwards).

#include "ipc.hpp"
#include "measurements.hpp"
#include "remote_backend.hpp"
#include "server.hpp"
#include "sim_signals.hpp"
#include "tagger.hpp"
#include "tdc_backend.hpp"
#include "tdcctl/tdc_session.hpp"

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace dt;
namespace fs = std::filesystem;

static int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                                \
    do {                                                                           \
        ++g_checks;                                                                \
        if (!(cond)) {                                                             \
            ++g_failures;                                                          \
            std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                          \
    } while (0)

template <class E, class F>
static bool throws(F&& f, std::string* what = nullptr) {
    try {
        f();
    } catch (const E& e) {
        if (what) *what = e.what();
        return true;
    } catch (...) {
    }
    return false;
}

// A client the way the app and Python make one (the server is never spawned).
struct Client {
    RemoteBackend* remote{nullptr};
    std::unique_ptr<Tagger> tagger;
    std::vector<RemoteEvent> events;
    std::mutex mu;

    Client(const std::string& socket, const std::string& name, SettingsPolicy policy = SettingsPolicy::strict) {
        RemoteOptions o;
        o.socket_path = socket;
        o.client_name = name;
        o.spawn = false;
        auto b = std::make_unique<RemoteBackend>(o);
        remote = b.get();
        remote->set_event_handler([this](const RemoteEvent& e) {
            std::lock_guard<std::mutex> lock(mu);
            events.push_back(e);
        });
        tagger = std::make_unique<Tagger>(std::move(b), policy);
    }
    ~Client() {
        if (tagger) tagger->close();
    }
    std::size_t foreign_changes() {
        std::lock_guard<std::mutex> lock(mu);
        return static_cast<std::size_t>(std::count_if(events.begin(), events.end(), [](const RemoteEvent& e) {
            return e.kind == RemoteEvent::Kind::board_state && !e.mine && !e.what.empty();
        }));
    }
};

// The start-to-click histogram of the simulated laser (click 1, start 4):
// its peak sits at 31.55 ns plus the delays of channel 1.
static std::shared_ptr<Histogram> histogram(Tagger& t) {
    auto h = std::make_shared<Histogram>(1, 4, 10, 6000);   // 10 ps bins, 60 ns
    t.engine().add(h, false);
    return h;
}

static double peak_ps(const Histogram& h) {
    std::vector<std::int32_t> d;
    std::vector<timestamp_t> x;
    {
        auto g = h.guard();
        d = h.data();
        x = h.index();
    }
    const auto it = std::max_element(d.begin(), d.end());
    if (d.empty() || *it == 0) return -1.0;
    // Centroid of the bins around the maximum (the peak is ~25 ps wide).
    const auto i0 = static_cast<std::size_t>(it - d.begin());
    double w = 0, s = 0;
    for (std::size_t i = i0 > 8 ? i0 - 8 : 0; i < std::min(d.size(), i0 + 9); ++i) {
        w += d[i];
        s += d[i] * (static_cast<double>(x[i]) + 5.0);
    }
    return s / w;
}

static std::int64_t total(const Histogram& h) {
    auto g = h.guard();
    std::int64_t n = 0;
    for (auto v : h.data()) n += v;
    return n;
}

static void run_for(Tagger& t, const std::vector<Measurement*>& ms, timestamp_t ps) {
    t.engine().start(ms, ps, true);
    t.engine().wait(ms, -1);
}

static bool near(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

// The ring by itself: a reader that falls a whole ring behind is told so and
// moves to the newest message.
static void test_ring_lapping() {
    std::printf("ring: a slow reader is lapped\n");
    ipc::RingWriter w(4u << 20);
    ipc::RingReader r(::dup(w.fd()));
    std::vector<std::uint8_t> blob(200'000);
    ipc::RingMsg type{};
    std::vector<std::uint8_t> body;
    bool lapped = false;
    // In step: every message arrives whole and in order.
    for (std::uint32_t i = 0; i < 50; ++i) {
        blob[0] = static_cast<std::uint8_t>(i);
        w.publish(ipc::RingMsg::chunk, {{blob.data(), blob.size()}});
        CHECK(r.next(type, body, 100, lapped));
        CHECK(!lapped);
        CHECK(type == ipc::RingMsg::chunk && body.size() == blob.size() && body[0] == static_cast<std::uint8_t>(i));
    }
    CHECK(!r.next(type, body, 10, lapped));   // nothing more: a timeout, not a lap
    // 100 messages of 200 kB into a 4 MiB ring: the oldest ones are gone.
    for (std::uint32_t i = 0; i < 100; ++i) {
        blob[0] = static_cast<std::uint8_t>(i);
        w.publish(ipc::RingMsg::warning, {{blob.data(), blob.size()}});
    }
    // The reader is told once and waits at the newest position.
    CHECK(!r.next(type, body, 10, lapped));
    CHECK(lapped);
    CHECK(r.position() == w.position());
    CHECK(!r.next(type, body, 10, lapped));
    CHECK(!lapped);
    blob[0] = 200;
    w.publish(ipc::RingMsg::chunk, {{blob.data(), blob.size()}});
    CHECK(r.next(type, body, 100, lapped));
    CHECK(!lapped && body.size() == blob.size() && body[0] == 200);
}

static void test_server(const fs::path& dir) {
    std::printf("server: two clients on the simulated FPGA\n");
    TdcBackend::simulate_unplug();   // a fresh simulated board (not set up)
    use_simulated_signals(TdcBackend::simulated_fpga());
    ServerOptions so;
    so.socket_path = (dir / "board.sock").string();
    so.board.simulate_fpga = true;
    so.board.state_dir = (dir / "state").string();
    so.ring_bytes = 16u << 20;
    so.quiet = true;
    Server server(so);
    CHECK(throws<std::runtime_error>([&] { Server second(so); }));   // one server per socket

    Client a(so.socket_path, "client A (Python)");
    Client b(so.socket_path, "client B (app)", SettingsPolicy::restart);
    CHECK(a.remote->client_id() != b.remote->client_id());
    CHECK(a.remote->clients().size() == 2);
    CHECK(a.remote->serial() == "SIMULATED-FPGA");

    // The first client to open sets the board up (configure + calibrate); the
    // second finds it set up and leaves it.
    const std::string message = a.remote->automatic_setup(false, 0, 0);
    std::printf("  A setup: %s: %s\n", a.remote->setup_action().c_str(), message.c_str());
    CHECK(a.remote->setup_action() == "calibrated");
    CHECK(a.remote->set_up());
    b.remote->automatic_setup(false, 0, 0);
    CHECK(b.remote->setup_action() == "skipped");
    CHECK(b.remote->set_up());

    // Both measure at once: B joins A's run.
    {
        auto ha = histogram(*a.tagger);
        auto hb = histogram(*b.tagger);
        a.tagger->engine().start({ha.get()}, 400'000'000'000, true);   // 400 ms
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        run_for(*b.tagger, {hb.get()}, 150'000'000'000);
        a.tagger->engine().wait({ha.get()}, -1);
        const double pa = peak_ps(*ha), pb = peak_ps(*hb);
        std::printf("  together: A %lld counts, peak %.1f ps; B %lld counts, peak %.1f ps\n",
                    static_cast<long long>(total(*ha)), pa, static_cast<long long>(total(*hb)), pb);
        CHECK(total(*ha) > 10'000);   // 100 k/s on channel 1
        CHECK(total(*hb) > 3'000);
        CHECK(near(pa, 31'550, 30));
        CHECK(near(pb, 31'550, 30));
        a.tagger->engine().remove(ha.get());
        b.tagger->engine().remove(hb.get());
    }

    // Board delay (every client) vs input delay (one client).
    {
        a.tagger->set_board_delay(1, 1'000);
        CHECK(b.tagger->board_delay(1) == 1'000);
        b.tagger->set_delay(1, 2'000);   // B's own
        CHECK(a.tagger->delay(1) == 0);
        auto ha = histogram(*a.tagger);
        auto hb = histogram(*b.tagger);
        a.tagger->engine().start({ha.get()}, 200'000'000'000, true);
        run_for(*b.tagger, {hb.get()}, 200'000'000'000);
        a.tagger->engine().wait({ha.get()}, -1);
        const double pa = peak_ps(*ha), pb = peak_ps(*hb);
        std::printf("  board delay 1 ns: A peak %.1f ps; + B's input delay 2 ns: B peak %.1f ps\n", pa, pb);
        CHECK(near(pa, 32'550, 30));
        CHECK(near(pb, 34'550, 30));
        a.tagger->engine().remove(ha.get());
        b.tagger->engine().remove(hb.get());
        a.tagger->set_board_delay(1, 0);
        b.tagger->set_delay(1, 0);
        CHECK(a.tagger->board_delay(1) == 0);
    }

    // A board setting changed by A while B measures: B's run pauses, B is
    // told who changed what, and B reads the new value.
    {
        const auto before = b.foreign_changes();
        auto hb = histogram(*b.tagger);
        b.tagger->engine().start({hb.get()}, -1, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        a.tagger->set_trigger_level(3, 0.3);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        b.tagger->engine().stop({hb.get()});
        CHECK(near(b.tagger->trigger_level(3), 0.3, 0.002));
        CHECK(b.foreign_changes() > before);
        CHECK(b.tagger->log().count("shared") >= 1);
        CHECK(a.tagger->log().count("shared") == 0);   // A's own change is no news to A
        b.tagger->engine().remove(hb.get());
        a.tagger->set_trigger_level(3, -0.1);
    }

    // Exclusive sections: refused while another client measures unless they
    // may pause it; allowed when nobody measures.
    {
        auto hb = histogram(*b.tagger);
        b.tagger->engine().start({hb.get()}, -1, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        std::string why;
        bool ran = false;
        CHECK(throws<SettingsBusyError>([&] { a.tagger->exclusive("calibration", [&] { ran = true; }, false); }, &why));
        CHECK(!ran);
        std::printf("  refused: %s\n", why.c_str());
        a.tagger->exclusive("LEDs", [&] { ran = true; }, true);   // pauses B's run
        CHECK(ran);
        b.tagger->engine().stop({hb.get()});
        b.tagger->engine().remove(hb.get());
        std::this_thread::sleep_for(std::chrono::milliseconds(400));   // B's demand lingers 250 ms
        ran = false;
        a.tagger->exclusive("calibration", [&] {
            ran = true;
            a.remote->session().status();   // the client's own session, through the tunnel
        }, false);
        CHECK(ran);
    }

    // A client that leaves inside a section: the server recovers the board
    // for the others.
    {
        auto c = std::make_unique<Client>(so.socket_path, "client C (leaves mid-section)");
        std::atomic<bool> inside{false};
        std::thread t([&] {
            try {
                c->tagger->exclusive("scan", [&] {
                    inside = true;
                    c->remote->close();   // the connection drops with the section open
                }, false);
            } catch (...) {
            }
        });
        t.join();
        CHECK(inside);
        c.reset();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        CHECK(a.remote->clients().size() == 2);
        auto ha = histogram(*a.tagger);
        run_for(*a.tagger, {ha.get()}, 100'000'000'000);
        CHECK(total(*ha) > 3'000);
        a.tagger->engine().remove(ha.get());
    }

    // The board stops answering mid-run: every client gets the failure; once
    // it answers again the server streams again.
    {
        auto ha = histogram(*a.tagger);
        auto hb = histogram(*b.tagger);
        a.tagger->engine().start({ha.get()}, -1, true);
        b.tagger->engine().start({hb.get()}, -1, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        auto& fpga = TdcBackend::simulated_fpga();
        fpga.wedged = true;
        std::string wa, wb;
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(throws<DeviceError>([&] { a.tagger->engine().wait({ha.get()}, 30'000); }, &wa));
        CHECK(throws<DeviceError>([&] { b.tagger->engine().wait({hb.get()}, 30'000); }, &wb));
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::printf("  wedged board, after %.1f s: A: %s\n", s, wa.substr(0, 120).c_str());
        CHECK(wa == wb);
        fpga.wedged = false;
        a.tagger->engine().remove(ha.get());
        b.tagger->engine().remove(hb.get());
        // A fresh client measures again.
        Client d(so.socket_path, "client D (after the failure)");
        auto hd = histogram(*d.tagger);
        run_for(*d.tagger, {hd.get()}, 100'000'000'000);
        std::printf("  after the failure: D %lld counts\n", static_cast<long long>(total(*hd)));
        CHECK(total(*hd) > 3'000);
        d.tagger->engine().remove(hd.get());
    }

    b.tagger->close();
    a.tagger->close();
    server.shutdown();
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const fs::path dir = fs::temp_directory_path() / ("dantagger-server-test-" + std::to_string(::getpid()));
    fs::create_directories(dir);
    test_ring_lapping();
    test_server(dir);
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
