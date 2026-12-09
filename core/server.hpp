#pragma once

// dantagger-server: one process keeps the TDC board open and shares it.
//
// * Every client (the Dantagger app, Python scripts, anything linking the
//   client library) connects to its Unix socket and gets the tag ring.
// * The board streams while any client wants tags (the union of their
//   demand).  The server decodes the board's records once and publishes the
//   decoded per-channel chunks; each client merges, delays and measures them
//   itself (its own engine, input delays, dead times, virtual channels), so
//   clients never disturb each other's software settings.
// * Board settings are global: trigger levels, hysteresis, resolution,
//   pulse-width mode and the board delays.  The firmware refuses comparator
//   commands while streaming, so a change stops the run, applies, and streams
//   on: every client sees a gap (its timed windows exclude it) and an event
//   naming who changed what.
// * Device commands that need the board to themselves (the app's setup pages:
//   calibration, trigger scan, quick count, GPX2, LVDS, LEDs) run inside an
//   exclusive section: the client's own tdcctl::Session talks to the board
//   through the server's transport (a tunnel), so the wire protocol to the
//   FPGA is exactly as before.  Other clients wait (their measurements see a
//   gap); sections that must not interrupt anybody are refused while another
//   client measures.
// * Raw recordings ("save raw tags") run here, where the raw records are.
// * The board stays open when clients leave: the session is persistent.
//
// The FPGA firmware is unchanged: the server uses the same TdcBackend and
// tdcctl::Session as a single program did.

#include "tdc_backend.hpp"

#include <memory>
#include <string>

namespace dt {

struct ServerOptions {
    std::string socket_path;            // empty: ipc::default_socket_path()
    TdcOptions board;                   // the open always uses SetupMode::none (opening applies nothing)
    std::size_t ring_bytes{256u << 20}; // the tag ring (~1 s at 23 M tags/s)
    bool open_at_start{true};           // open the board now (else at the first client)
    bool quiet{false};                  // no log lines on stderr
};

class Server {
public:
    // Listens on the socket.  Throws std::runtime_error if another server
    // answers there.  The board is opened at start (a failure is kept and
    // retried when a client connects).
    explicit Server(ServerOptions options);
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    const std::string& socket_path() const;
    // Blocks until shutdown(), request_stop() or a client's shutdown request.
    void wait();
    // Wakes wait() (from any thread; the caller then calls shutdown()).
    void request_stop();
    void shutdown();

    // Servers inside this process (simulated boards: Python simulate="fpga",
    // the app's --simulate, tests).  start_in_process returns the socket of
    // the server registered under `key`, starting it if needed.
    static std::string start_in_process(const std::string& key, ServerOptions options);
    static void stop_in_process();

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace dt
