// dantagger-server: keeps the TDC board open and shares it with the Dantagger
// app, Python scripts and any other client (core/server.hpp).
//
//   dantagger-server                     # the only FT601 board; socket $XDG_RUNTIME_DIR/dantagger/board.sock
//   dantagger-server --simulate          # tdcctl's simulated FPGA with the app's simulated signals
//   dantagger-server --status            # who is connected, what the board does
//   dantagger-server --stop              # ends a running server
//
// Clients start it themselves when nobody answers on the socket (its log:
// ~/.local/state/dantagger/server.log).

#include "ipc.hpp"
#include "server.hpp"
#include "sim_signals.hpp"

#include <pthread.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>

namespace {

void usage() {
    std::puts(
        "usage: dantagger-server [--socket PATH] [--serial SERIAL] [--simulate] [--state-dir DIR]\n"
        "                        [--ring-mb N] [--no-open] [--quiet]\n"
        "       dantagger-server [--socket PATH] --status | --stop\n"
        "Keeps the TDC board open and shares it: the Dantagger app and Python scripts (createTimeTagger)\n"
        "connect to it, and start it themselves if it is not running.\n"
        "  --socket PATH   default $DANTAGGER_SERVER, else $XDG_RUNTIME_DIR/dantagger/board.sock\n"
        "  --serial S      the FT601 serial of the board (default: the only one attached)\n"
        "  --simulate      tdcctl's simulated FPGA with simulated signals (no hardware)\n"
        "  --state-dir D   calibration state files (default ~/.local/state/dantagger)\n"
        "  --ring-mb N     tag ring size (default 256 MiB, ~1 s at the link's top rate)\n"
        "  --no-open       open the board only when the first client asks\n"
        "  --status        print the running server's clients and board state\n"
        "  --stop          ask the running server to exit");
}


// One request to a running server, without the client library's hello.
bool request(const std::string& socket, dt::ipc::Op op, std::vector<std::uint8_t>& reply) {
    const int s = dt::ipc::connect_unix(socket);
    if (s < 0) return false;
    auto w = dt::ipc::begin(dt::ipc::Kind::request, 1, static_cast<std::uint16_t>(op));
    if (op == dt::ipc::Op::status) w.put(std::uint8_t{0});
    bool ok = dt::ipc::send_message(s, w.data());
    while (ok) {
        std::vector<std::uint8_t> msg;
        if (!dt::ipc::recv_message(s, msg)) {
            ok = false;
            break;
        }
        dt::ipc::Reader r(msg);
        const auto h = dt::ipc::read_head(r);
        if (h.kind != dt::ipc::Kind::reply) continue;
        reply.assign(msg.begin() + 7, msg.end());
        break;
    }
    ::close(s);
    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    dt::ServerOptions o;
    bool simulate = false, status = false, stop = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "dantagger-server: %s needs a value\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--socket") o.socket_path = value();
        else if (a == "--serial") o.board.serial = value();
        else if (a == "--simulate") simulate = true;
        else if (a == "--state-dir") o.board.state_dir = value();
        else if (a == "--ring-mb") o.ring_bytes = static_cast<std::size_t>(std::stoul(value())) << 20;
        else if (a == "--no-open") o.open_at_start = false;
        else if (a == "--quiet") o.quiet = true;
        else if (a == "--status") status = true;
        else if (a == "--stop") stop = true;
        else if (a == "-h" || a == "--help") {
            usage();
            return 0;
        } else {
            std::fprintf(stderr, "dantagger-server: unknown argument %s\n", a.c_str());
            usage();
            return 2;
        }
    }
    const std::string socket = o.socket_path.empty() ? dt::ipc::default_socket_path() : o.socket_path;

    if (status || stop) {
        std::vector<std::uint8_t> reply;
        if (!request(socket, stop ? dt::ipc::Op::shutdown : dt::ipc::Op::status, reply)) {
            std::printf("no Dantagger server on %s\n", socket.c_str());
            return stop ? 0 : 1;
        }
        if (stop) {
            std::printf("asked the Dantagger server on %s to stop\n", socket.c_str());
            return 0;
        }
        dt::ipc::Reader r(reply);
        if (r.get<std::uint8_t>() != 0) {
            std::printf("the server refused: %s\n", r.str().c_str());
            return 1;
        }
        const auto st = dt::ipc::get_state(r);
        std::vector<std::uint8_t> cl;
        std::printf("Dantagger server on %s\n", socket.c_str());
        if (st.open) {
            std::printf("  board %s, %s, %s\n", st.serial.c_str(), dt::release_name(st.status.design_version).c_str(),
                        st.set_up ? "set up" : "NOT set up");
            std::printf("  %s\n", dt::describe_capture(st.status).c_str());
        } else {
            std::printf("  board not open: %s\n", st.error.c_str());
        }
        std::printf("  %s, %u client(s)\n", st.streaming ? "streaming" : "idle", st.clients);
        if (request(socket, dt::ipc::Op::clients, cl)) {
            dt::ipc::Reader c(cl);
            if (c.get<std::uint8_t>() == 0) {
                const auto n = c.get<std::uint32_t>();
                for (std::uint32_t i = 0; i < n; ++i) {
                    const auto id = c.get<std::uint64_t>();
                    const auto name = c.str();
                    const auto pid = c.get<std::int32_t>();
                    const bool demand = c.get<std::uint8_t>() != 0;
                    if (pid == 0) continue;   // this query itself
                    std::printf("    #%llu %s (pid %d)%s\n", static_cast<unsigned long long>(id), name.c_str(), pid,
                                demand ? " measuring" : "");
                }
            }
        }
        return 0;
    }

    if (simulate) {
        o.board.simulate_fpga = true;
        dt::use_simulated_signals(dt::TdcBackend::simulated_fpga());
    }
    o.socket_path = socket;
    // SIGINT / SIGTERM end the server cleanly (the board's LCLKIN off, recordings closed):
    // blocked here, so every thread inherits that, and taken by one thread with sigwait.
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &set, nullptr);
    std::signal(SIGPIPE, SIG_IGN);
    try {
        dt::Server server(o);
        std::thread([&server, set] {
            int sig = 0;
            sigwait(&set, &sig);
            std::fprintf(stderr, "dantagger-server: signal %d, stopping\n", sig);
            server.request_stop();
        }).detach();
        server.wait();
        server.shutdown();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "dantagger-server: %s\n", e.what());
        return 1;
    }
    return 0;
}
