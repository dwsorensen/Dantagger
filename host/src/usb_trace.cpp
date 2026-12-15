#include "usb_trace.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <unistd.h>

namespace au2ft601 {
namespace {

std::int64_t now_real_ns() {
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return static_cast<std::int64_t>(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

// "1765749601.123456 2026-12-14 15:20:01.123456" (epoch seconds, then local time).
std::string format_time(std::int64_t ns) {
    const std::time_t seconds = static_cast<std::time_t>(ns / 1000000000);
    const long micros = static_cast<long>((ns % 1000000000) / 1000);
    std::tm local{};
    localtime_r(&seconds, &local);
    char date[32];
    std::strftime(date, sizeof date, "%Y-%m-%d %H:%M:%S", &local);
    char out[96];
    std::snprintf(out, sizeof out, "%lld.%06ld %s.%06ld", static_cast<long long>(seconds), micros, date, micros);
    return out;
}

const char* kLegend =
    "# kinds: O open, X close, B pipelined reads begin (req = read size, slot = depth), E end,\n"
    "#        S FT_ReadPipeAsync submitted, C pipelined read completed (FT_GetOverlappedResult),\n"
    "#        r FT_ReadPipeEx, w FT_WritePipeEx (commands), A FT_AbortPipe(0x82), F FT_FlushPipe(0x82),\n"
    "#        W a pipelined read gave up waiting (req = its timeout ms), T FT_SetPipeTimeout(0x82) (req = ms)\n"
    "# columns: epoch_seconds local_time kind slot status bytes requested\n";

}  // namespace

UsbTrace::UsbTrace(std::string dir, StatusNamer namer, std::size_t capacity, std::int64_t gap_ns)
    : dir_(std::move(dir)), namer_(std::move(namer)), capacity_(capacity == 0 ? 1 : capacity), gap_ns_(gap_ns) {
    ring_.resize(capacity_);
}

std::unique_ptr<UsbTrace> UsbTrace::from_environment(StatusNamer namer) {
    const char* dir = std::getenv("DANTAGGER_USB_TRACE");
    if (dir == nullptr || *dir == '\0') return nullptr;
    return std::make_unique<UsbTrace>(dir, std::move(namer));
}

void UsbTrace::set_context(const std::string& text) {
    std::lock_guard<std::mutex> lock(mutex_);
    context_ = text;
}

void UsbTrace::add_note(const std::string& text) {
    std::lock_guard<std::mutex> lock(mutex_);
    notes_.push_back(text);
    if (notes_.size() > 50) notes_.erase(notes_.begin());
}

void UsbTrace::record(char kind, std::uint32_t status, std::uint32_t bytes, std::uint32_t requested,
                      std::uint32_t slot) {
    record_at(now_real_ns(), kind, status, bytes, requested, slot);
}

void UsbTrace::record_at(std::int64_t real_ns, char kind, std::uint32_t status, std::uint32_t bytes,
                         std::uint32_t requested, std::uint32_t slot) {
    std::lock_guard<std::mutex> lock(mutex_);
    ring_[next_] = Event{real_ns, status, bytes, requested, slot, kind};
    next_ = (next_ + 1) % capacity_;
    if (count_ < capacity_) ++count_;
    if (kind != kComplete && kind != kWait) return;
    if (kind == kComplete && bytes != 0) {
        last_data_ns_ = real_ns;
        gap_dumped_ = false;
    } else if (last_data_ns_ != 0 && !gap_dumped_ && real_ns - last_data_ns_ >= gap_ns_) {
        gap_dumped_ = true;
        (void)dump_locked("no-data-1s", real_ns);
    }
}

std::string UsbTrace::dump(const std::string& reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    return dump_locked(reason, now_real_ns());
}

std::vector<std::string> UsbTrace::files() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return files_;
}

std::string UsbTrace::dump_locked(const std::string& reason, std::int64_t now_ns) {
    if (count_ == 0 || files_.size() >= kMaxFiles) return "";
    std::error_code error;
    std::filesystem::create_directories(dir_, error);
    const std::time_t seconds = static_cast<std::time_t>(now_ns / 1000000000);
    std::tm local{};
    localtime_r(&seconds, &local);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &local);
    const std::string path = (std::filesystem::path(dir_) / ("usbtrace-" + std::string(stamp) + "-pid" +
                                                             std::to_string(::getpid()) + "-" +
                                                             std::to_string(++serial_) + "-" + reason + ".txt"))
                                 .string();
    std::FILE* out = std::fopen(path.c_str(), "w");
    if (out == nullptr) return "";
    std::fprintf(out, "# Dantagger USB transfer trace (DANTAGGER_USB_TRACE)\n# reason: %s\n# written: %s\n",
                 reason.c_str(), format_time(now_ns).c_str());
    if (last_data_ns_ != 0) {
        std::fprintf(out, "# last pipelined read with bytes: %s\n", format_time(last_data_ns_).c_str());
    }
    std::string context = context_;
    std::size_t at = 0;
    while (at < context.size()) {
        const auto end = context.find('\n', at);
        const auto line = context.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (!line.empty()) std::fprintf(out, "# %s\n", line.c_str());
        if (end == std::string::npos) break;
        at = end + 1;
    }
    for (const auto& note : notes_) std::fprintf(out, "# note: %s\n", note.c_str());
    std::fprintf(out, "# events held: %zu (of at most %zu)\n%s", count_, capacity_, kLegend);
    const std::size_t first = (next_ + capacity_ - count_) % capacity_;
    for (std::size_t i = 0; i < count_; ++i) {
        const Event& e = ring_[(first + i) % capacity_];
        const std::string status = namer_ ? namer_(e.status) : std::to_string(e.status);
        std::fprintf(out, "%s %c %u %s %u %u\n", format_time(e.real_ns).c_str(), e.kind, e.slot, status.c_str(),
                     e.bytes, e.requested);
    }
    const bool ok = std::fclose(out) == 0;
    if (!ok) return "";
    files_.push_back(path);
    return path;
}

}  // namespace au2ft601
