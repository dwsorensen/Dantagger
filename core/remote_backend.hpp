#pragma once

// The TDC board through dantagger-server (server.hpp): the backend of every
// client process (the Python library's createTimeTagger(), the app).
//
// A Tagger over a RemoteBackend works as over the board itself, with these
// differences:
// * Tags come from the server's ring.  run() asks the server to stream
//   (demand), and reads decoded chunks; when it joins a run in progress, its
//   run begins at the next chunk.  A client that falls a whole ring behind
//   gets a gap (its windows exclude it) and an "overflow" warning.
// * Board settings (trigger, hysteresis, resolution, pulse-width mode, board
//   delays) go to the server and apply to every client; current_*() return
//   the board's values as the server last reported them, which other clients
//   may change (shared() is true).  A change made by another client during a
//   run is reported as a "shared" warning.
// * Device commands (exclusive()) run inside a server-side exclusive section;
//   session() is then a tdcctl::Session over a tunnel to the board.
// * Raw recordings run in the server (start_recording()).
// * After a run ends the client keeps the board streaming `linger_ms` more,
//   so quick stop/start sequences do not restart the board each time.

#include "backend.hpp"
#include "ipc.hpp"
#include "rate_monitor.hpp"
#include "recorder.hpp"

#include "tdcctl/tdc_protocol.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace tdcctl {
class Session;
}

namespace dt {

struct RemoteOptions {
    std::string socket_path;            // empty: ipc::default_socket_path() ($DANTAGGER_SERVER)
    std::string client_name;            // shown in the server's log and to the other clients
    bool spawn{true};                   // start dantagger-server if nobody answers on the socket
    std::string server_binary;          // empty: $DANTAGGER_SERVER_BIN, else next to this library / program
    std::vector<std::string> server_args;   // more arguments for a spawned server (--serial, --state-dir, ...)
    int spawn_timeout_ms{30000};
    int linger_ms{250};
    std::string serial;                 // non-empty: refuse a server whose board has another serial
};

struct RemoteEvent {
    enum class Kind { board_state, log, disconnected };
    Kind kind{Kind::log};
    bool mine{false};                   // board_state: caused by this client
    std::string what;                   // board_state: what changed ("trigger level 1 = 0.2000 V")
    int level{0};                       // log: 0 info, 1 ok, 2 warn, 3 error
    std::string text;
};

// Where dantagger-server would be started from (empty if not found).
std::string find_server_binary(const std::string& configured = "");
// The server's log file when this library starts it.
std::string server_log_path();

class RemoteBackend final : public Backend {
public:
    explicit RemoteBackend(const RemoteOptions& options);   // throws DeviceError
    ~RemoteBackend() override;

    // ---- Backend --------------------------------------------------------------------
    std::string serial() const override;
    std::string model() const override;
    void run(ChunkSink& sink, const std::function<bool()>& should_stop) override;
    double set_trigger(int channel, double volts) override;
    double set_hysteresis(int channel, double ohms) override;
    void set_resolution(int factor) override;
    double current_trigger(int channel) override;
    double current_hysteresis(int channel) override;
    int current_resolution() override;
    void set_pulse_width(bool on, timestamp_t max_width_ps) override;
    bool current_pulse_width() override;
    timestamp_t max_pulse_width() const override;
    timestamp_t min_deadtime() const override;
    double readout_limit() const override;
    std::string info() override;
    void close() override;
    void exclusive(const char* what, bool allow_while_others_stream, const std::function<void()>& fn) override;
    bool shared() const override { return true; }
    bool has_board_delays() const override { return true; }
    void set_board_delay(int channel, timestamp_t ps) override;
    timestamp_t board_delay(int channel) override;

    // ---- the Python library's open ----------------------------------------------------
    // SetupMode::automatic through the server (TdcBackend::automatic_setup; a
    // board shared with other clients is left as it is when it is set up).
    std::string automatic_setup(bool recalibrate, int ref_bits, int stop_bits);
    const std::string& setup_action() const { return setup_action_; }
    const std::string& setup_message() const { return setup_message_; }

    // ---- the app ------------------------------------------------------------------------
    ipc::BoardState state() const;
    // Asks the server for the board's STATUS (read from the board only when
    // nobody streams; else the last one) and returns the state.
    ipc::BoardState refresh_status();
    tdcctl::Response last_status() const;
    void note_response(const tdcctl::Response& r);
    bool set_up() const;
    double refclk_hz() const;
    int compact_mode() const;
    bool simulated() const;
    std::string usb_speed() const;
    std::string usb_note() const;
    std::vector<std::string> open_notes() const;
    std::string board_setup_message() const;   // the server's own open ("board configured and calibrated")
    // The GPX2 configuration the setup applies (empty with `why` if none).
    std::optional<std::array<std::uint8_t, tdcctl::kGpxRegisters>> policy_bytes(std::string* text = nullptr) const;
    std::string run_setup(bool force_calibrate);   // "Set up the board"; inside exclusive() is fine
    void record_calibration(const std::string& note);
    void reopen();                                  // the server closes and opens the board again
    // Only inside exclusive(): the board's command session (through the tunnel).
    tdcctl::Session& session();
    // The rate bar: rates and totals of the board's stream, from the server.
    RateMonitor::Snapshot rates() const;
    ipc::StatusBlock server_status() const;
    std::shared_ptr<Recording> start_recording(const RecordingOptions& options);
    struct ClientInfo {
        std::uint64_t id;
        std::string name;
        int pid;
        bool measuring;
    };
    std::vector<ClientInfo> clients();
    std::uint64_t client_id() const { return id_; }
    const std::string& socket_path() const { return socket_path_; }
    // Events from the server (board changes, log lines, disconnection), on the
    // connection's thread: keep the handler short.
    void set_event_handler(std::function<void(const RemoteEvent&)> handler);
    bool connected() const;

    class Connection;
    class Tunnel;

private:
    void handshake(const RemoteOptions& options);
    void update_state(const ipc::BoardState& s);
    void demand(bool on);
    void linger_loop();
    void on_event(std::uint16_t event, ipc::Reader& r);

    std::unique_ptr<Connection> conn_;
    std::unique_ptr<Tunnel> tunnel_;
    std::unique_ptr<ipc::RingReader> ring_;
    std::unique_ptr<tdcctl::Session> session_;
    RemoteOptions options_;
    std::string socket_path_;
    std::uint64_t id_{0};
    std::string setup_action_{"none"};
    std::string setup_message_;

    mutable std::mutex state_mu_;
    ipc::BoardState state_;
    std::deque<std::string> notices_;   // board changes by others, for the running measurement
    std::function<void(const RemoteEvent&)> handler_;

    std::mutex demand_mu_;
    bool demand_on_{false};
    std::condition_variable linger_cv_;
    std::optional<std::chrono::steady_clock::time_point> linger_until_;
    bool quit_{false};
    std::thread linger_thread_;
    bool closed_{false};
};

}  // namespace dt
