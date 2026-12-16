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
#include <string>

#ifdef NDEBUG
#error "nocancel_tests requires assertions"
#endif

namespace {
enum class Fault { none, timeout, init, submit, abort_pipe, restore, reap };
Fault fault{};
int initialized{}, pending{}, aborts{};
bool aborted{}, deliver{};
DWORD timeout_ms = 5000;
au2ft601::UsbTrace* trace{};
}  // namespace

FT_STATUS FT_CreateDeviceInfoList(LPDWORD n) { *n = 1; return FT_OK; }
FT_STATUS FT_GetDeviceInfoDetail(DWORD, LPDWORD, LPDWORD, LPDWORD, LPDWORD, LPVOID serial, LPVOID, FT_HANDLE*) {
    std::memcpy(serial, "mock", 5);
    return FT_OK;
}
FT_STATUS FT_Create(PVOID, DWORD, FT_HANDLE* handle) { *handle = &pending; return FT_OK; }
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
FT_STATUS FT_ReleaseOverlapped(FT_HANDLE, LPOVERLAPPED) {
    assert(pending == 0);
    --initialized;
    return FT_OK;
}
FT_STATUS FT_ReadPipeAsync(FT_HANDLE, UCHAR fifo, PUCHAR, ULONG bytes, PULONG, LPOVERLAPPED) {
    assert(fifo == 0 && bytes == 4096 && timeout_ms == 0 && pending < 4);
    if (fault == Fault::submit && pending == 2) return FT_IO_ERROR;
    ++pending;
    return FT_IO_PENDING;
}
FT_STATUS FT_GetOverlappedResult(FT_HANDLE, LPOVERLAPPED, PULONG bytes, BOOL wait) {
    assert(pending > 0 && (!wait || aborted));
    if (!aborted && !deliver) return FT_IO_INCOMPLETE;
    --pending;
    *bytes = deliver ? 4096 : 0;
    deliver = false;
    if (aborted && fault == Fault::reap) return FT_IO_ERROR;
    return aborted ? FT_OPERATION_ABORTED : FT_OK;
}
FT_STATUS FT_AbortPipe(FT_HANDLE, UCHAR ep) {
    assert(ep == 0x82 && pending > 0);
    const auto files = trace->files();
    assert(files.size() == static_cast<std::size_t>(aborts + 1));
    std::ifstream input(files.back());
    const std::string text((std::istreambuf_iterator<char>(input)), {});
    assert(text.find("# reason: before-abort") != std::string::npos);
    if (fault == Fault::none)
        assert(text.find("nocancel before teardown, reads: 1 full") != std::string::npos);
    ++aborts;
    aborted = true;
    return fault == Fault::abort_pipe ? FT_IO_ERROR : FT_OK;
}

int main() {
    char dir[] = "/tmp/dantagger-nocancel-XXXXXX";
    assert(mkdtemp(dir));
    setenv("DANTAGGER_USB_TRACE", dir, 1);
    setenv("DANTAGGER_READ_MODE", "nocancel", 1);
    au2ft601::D3xxTransportOptions options;
    options.in_urb_buffer_size = 4096;
    au2ft601::D3xxTransport transport(options);
    transport.open_by_serial("mock");
    trace = transport.trace();
    for (const auto failure : {Fault::init, Fault::timeout, Fault::submit}) {
        fault = failure;
        try {
            (void)transport.begin_pipelined_reads(262144, 8);
            assert(false && "nocancel must refuse synchronous fallback");
        } catch (const au2ft601::DeviceError& e) {
            assert(std::string(e.what()).find("FT_IO_ERROR") != std::string::npos);
        }
        assert(!initialized && !pending && timeout_ms == 5000);
    }
    assert(aborts == 1);
    fault = Fault::none;
    aborted = false;
    assert(transport.begin_pipelined_reads(262144, 8) == 4);
    std::uint8_t buffer[4096];
    assert(transport.read(buffer, sizeof buffer, 1).status == au2ft601::IoStatus::timeout);
    assert(pending == 4 && transport.read_stats().reads() == 0);
    deliver = true;
    assert(transport.read(buffer, sizeof buffer, 1).bytes == 4096 && pending == 4);
    assert(transport.end_pipelined_reads().empty());
    const auto& stats = transport.read_stats();
    assert(stats.full == 1 && stats.reads() == 1 && stats.aborted_at_end == 4);
    assert(!initialized && !pending && timeout_ms == 5000 && aborts == 2);
    assert(!stats.cleanup_failed);
    for (const auto failure : {Fault::abort_pipe, Fault::reap, Fault::restore}) {
        fault = failure;
        aborted = false;
        assert(transport.begin_pipelined_reads(262144, 8) == 4);
        assert(transport.end_pipelined_reads().empty());
        assert(!initialized && !pending);
        if (failure == Fault::reap) assert(stats.errors == 4);
        else assert(stats.cleanup_failed);
    }
    transport.close();
    std::filesystem::remove_all(dir);
    std::puts("nocancel_tests PASS");
}
