// Exercise the real transport without a board. Only this executable replaces
// the D3XX device and I/O calls. Set/GetTransferParams use the SDK's local table.
#include "d3xx_transport.hpp"
#include "d3xx_common.hpp"
#include "usb_trace.hpp"
#include "ftd3xx.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>

#ifdef NDEBUG
#error "nocancel_tests requires assertions"
#endif

namespace {
enum class Fault { none, timeout, init, submit, restore, reap };
Fault fault{};
int initialized{};
std::set<LPOVERLAPPED> pending;  // submitted and not yet ended
int deliveries{};                 // reads the "board" will fill next
DWORD timeout_ms = 5000;
}  // namespace

FT_STATUS FT_CreateDeviceInfoList(LPDWORD n) { *n = 1; return FT_OK; }
FT_STATUS FT_GetDeviceInfoDetail(DWORD, LPDWORD, LPDWORD, LPDWORD, LPDWORD, LPVOID serial, LPVOID, FT_HANDLE*) {
    std::memcpy(serial, "mock", 5);
    return FT_OK;
}
FT_STATUS FT_Create(PVOID, DWORD, FT_HANDLE* handle) { *handle = &initialized; return FT_OK; }
FT_STATUS FT_Close(FT_HANDLE) { return FT_OK; }
FT_STATUS FT_GetChipConfiguration(FT_HANDLE, PVOID raw) {
    auto* config = static_cast<FT_60XCONFIGURATION*>(raw);
    config->FIFOClock = static_cast<UCHAR>(au2ft601::FifoClock::mhz50);
    config->FIFOMode = au2ft601::kFifoMode245;
    config->ChannelConfig = au2ft601::kChannelConfig1Bidirectional;
    return FT_OK;
}
FT_STATUS FT_GetConfigurationDescriptor(FT_HANDLE, PFT_CONFIGURATION_DESCRIPTOR d) {
    d->bNumInterfaces = 1;
    return FT_OK;
}
FT_STATUS FT_GetInterfaceDescriptor(FT_HANDLE, UCHAR, PFT_INTERFACE_DESCRIPTOR d) {
    d->bNumEndpoints = 2;
    return FT_OK;
}
FT_STATUS FT_GetPipeInformation(FT_HANDLE, UCHAR, UCHAR index, PFT_PIPE_INFORMATION p) {
    p->PipeType = FTPipeTypeBulk;
    p->PipeId = index == 0 ? 0x82 : 0x02;
    return FT_OK;
}
FT_STATUS FT_SetPipeTimeout(FT_HANDLE, UCHAR ep, DWORD ms) {
    assert(ep == 0x82);
    if (fault == Fault::timeout && ms == 0) return FT_IO_ERROR;
    if (fault == Fault::restore && ms == 5000) return FT_IO_ERROR;
    timeout_ms = ms;
    return FT_OK;
}
FT_STATUS FT_InitializeOverlapped(FT_HANDLE, LPOVERLAPPED) {
    if (fault == Fault::init && initialized == 2) return FT_IO_ERROR;
    ++initialized;
    return FT_OK;
}
FT_STATUS FT_ReleaseOverlapped(FT_HANDLE, LPOVERLAPPED o) {
    assert(pending.count(o) == 0 && "released a read D3XX still owns");
    --initialized;
    return FT_OK;
}
FT_STATUS FT_ReadPipeAsync(FT_HANDLE, UCHAR fifo, PUCHAR, ULONG bytes, PULONG, LPOVERLAPPED o) {
    assert(fifo == 0 && bytes == 4096 && timeout_ms == 0 && pending.size() < 4);
    if (fault == Fault::submit && pending.size() == 2) return FT_IO_ERROR;
    pending.insert(o);
    return FT_IO_PENDING;
}
// D3XX 1.1.8 never ends a zero-timeout read by itself, and its abort did not
// end them on the lab PC: only data does (the board's frames).
FT_STATUS FT_GetOverlappedResult(FT_HANDLE, LPOVERLAPPED o, PULONG bytes, BOOL wait) {
    assert(pending.count(o) == 1 && !wait && "nocancel only polls");
    if (deliveries == 0) return FT_IO_INCOMPLETE;
    --deliveries;
    pending.erase(o);
    *bytes = 4096;
    return fault == Fault::reap ? FT_IO_ERROR : FT_OK;
}
FT_STATUS FT_AbortPipe(FT_HANDLE, UCHAR) {
    assert(false && "nocancel never aborts the IN pipe (it ends a link stall before the probe)");
    return FT_OK;
}

int main() {
    char dir[] = "/tmp/dantagger-nocancel-XXXXXX";
    assert(mkdtemp(dir));
    setenv("DANTAGGER_USB_TRACE", dir, 1);
    unsetenv("DANTAGGER_READ_MODE");  // exercise the lab default
    au2ft601::D3xxTransportOptions options;
    options.in_urb_buffer_size = 4096;
    au2ft601::D3xxTransport transport(options);
    transport.open_by_serial("mock");
    assert(transport.read_mode_text().find("read mode nocancel: up to 4 x 4 KiB") == 0);
    const auto& stats = transport.read_stats();
    const auto reset = [] {
        pending.clear();
        initialized = 0;
        deliveries = 0;
    };
    unsigned asked = 0;
    const auto board = [&](unsigned count) {   // answers every STATUS
        asked = count;
        deliveries += static_cast<int>(count);
        return count;
    };

    // Setup failures: refused, nothing left behind.
    for (const auto failure : {Fault::init, Fault::timeout}) {
        fault = failure;
        try {
            (void)transport.begin_pipelined_reads(262144, 8);
            assert(false && "nocancel must refuse synchronous fallback");
        } catch (const au2ft601::DeviceError& e) {
            assert(std::string(e.what()).find("FT_IO_ERROR") != std::string::npos);
        }
        assert(!initialized && pending.empty() && timeout_ms == 5000);
    }
    // A submit failure: the two reads already submitted never end; they are
    // reported and kept (not released) instead of hanging.
    fault = Fault::submit;
    try {
        (void)transport.begin_pipelined_reads(262144, 8);
        assert(false);
    } catch (const au2ft601::DeviceError& e) {
        assert(std::string(e.what()).find("FT_IO_ERROR") != std::string::npos);
    }
    assert(pending.size() == 2 && initialized == 2 && stats.stuck_at_end == 2 && timeout_ms == 5000);
    reset();

    // The normal end: one read filled during the run, then the four still
    // waiting are filled by the board's replies: all full, nothing aborted.
    fault = Fault::none;
    assert(transport.begin_pipelined_reads(262144, 8) == 4);
    std::uint8_t buffer[4096];
    assert(transport.read(buffer, sizeof buffer, 1).status == au2ft601::IoStatus::timeout);
    assert(pending.size() == 4 && stats.reads() == 0);
    deliveries = 1;
    assert(transport.read(buffer, sizeof buffer, 1).bytes == 4096 && pending.size() == 4);
    const auto bytes = transport.finish_pipelined_reads(board);
    assert(asked == 4 && bytes.size() == 4 * 4096);
    assert(stats.full == 5 && stats.reads() == 5 && stats.filled_at_end == 4 && stats.stuck_at_end == 0);
    assert(!stats.cleanup_failed && !initialized && pending.empty() && timeout_ms == 5000);
    {
        const auto file = transport.trace()->dump("test");
        std::ifstream input(file);
        const std::string text((std::istreambuf_iterator<char>(input)), {});
        assert(text.find(" Q 0 FT_OK 4 4") != std::string::npos);
        assert(text.find("# note: nocancel before teardown, reads: 1 full") != std::string::npos);
    }

    // No way to ask (end_pipelined_reads, close): reported, kept, no hang.
    assert(transport.begin_pipelined_reads(262144, 8) == 4);
    assert(transport.end_pipelined_reads().empty());
    assert(stats.stuck_at_end == 4 && stats.cleanup_failed && pending.size() == 4 && initialized == 4);
    assert(stats.text().find("4 never ended (left to close)") != std::string::npos);
    reset();

    // A silent board (a stall): asked, nothing arrives in 2 s; kept.
    assert(transport.begin_pipelined_reads(262144, 8) == 4);
    assert(transport.finish_pipelined_reads([](unsigned count) { return count; }).empty());
    assert(stats.stuck_at_end == 4 && stats.filled_at_end == 0 && stats.cleanup_failed && pending.size() == 4);
    reset();

    // Half the replies arrive.
    assert(transport.begin_pipelined_reads(262144, 8) == 4);
    assert(transport.finish_pipelined_reads([](unsigned count) {
                         deliveries = 2;
                         return count;
                     }).size() == 2 * 4096);
    assert(stats.filled_at_end == 2 && stats.stuck_at_end == 2 && pending.size() == 2 && initialized == 2);
    reset();

    // Asking fails (the write throws): kept.
    assert(transport.begin_pipelined_reads(262144, 8) == 4);
    assert(transport.finish_pipelined_reads([](unsigned) -> unsigned { throw std::runtime_error("write"); }).empty());
    assert(stats.stuck_at_end == 4 && pending.size() == 4);
    reset();

    // Replies end the reads with an error, or the timeout cannot be restored.
    fault = Fault::reap;
    assert(transport.begin_pipelined_reads(262144, 8) == 4);
    (void)transport.finish_pipelined_reads(board);
    assert(stats.errors == 4 && stats.filled_at_end == 4 && pending.empty() && !initialized);
    fault = Fault::restore;
    assert(transport.begin_pipelined_reads(262144, 8) == 4);
    (void)transport.finish_pipelined_reads(board);
    assert(stats.cleanup_failed && stats.full == 4 && pending.empty() && !initialized);

    transport.close();
    std::filesystem::remove_all(dir);
    std::puts("nocancel_tests PASS");
}
