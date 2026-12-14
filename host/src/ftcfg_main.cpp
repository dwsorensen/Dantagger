// ftcfg: explicit FT601 persistent-configuration tool. Separate from
// capture/data tools so ordinary data runs can never rewrite the chip.
//
// Copied from Test_project (host/src/ftcfg_main.cpp, commit d9b5349) on
// 2026-12-14; Dantagger change: --fifo-clock 50 (TDC firmware release 6 needs
// the FT601's FIFO clock at 50 MHz; releases 1-5 need 66.67 MHz).

#include "au2ft601/config_workflow.hpp"
#include "d3xx_common.hpp"

#include "ftd3xx.h"

#include <cstddef>
#include <cstring>
#include <iostream>
#include <map>
#include <thread>

namespace {

using namespace au2ft601;

// The SDK-neutral ConfigImage offsets must match the vendored structure exactly.
static_assert(sizeof(FT_60XCONFIGURATION) == kFt601ConfigSize, "FT_60XCONFIGURATION size");
static_assert(offsetof(FT_60XCONFIGURATION, VendorID) == config_offset::vendor_id, "VendorID offset");
static_assert(offsetof(FT_60XCONFIGURATION, ProductID) == config_offset::product_id, "ProductID offset");
static_assert(offsetof(FT_60XCONFIGURATION, StringDescriptors) == config_offset::string_descriptors, "strings");
static_assert(offsetof(FT_60XCONFIGURATION, bInterval) == config_offset::b_interval, "bInterval offset");
static_assert(offsetof(FT_60XCONFIGURATION, PowerAttributes) == config_offset::power_attributes, "power attrs");
static_assert(offsetof(FT_60XCONFIGURATION, PowerConsumption) == config_offset::power_consumption, "power");
static_assert(offsetof(FT_60XCONFIGURATION, Reserved2) == config_offset::reserved2, "Reserved2 offset");
static_assert(offsetof(FT_60XCONFIGURATION, FIFOClock) == config_offset::fifo_clock, "FIFOClock offset");
static_assert(offsetof(FT_60XCONFIGURATION, FIFOMode) == config_offset::fifo_mode, "FIFOMode offset");
static_assert(offsetof(FT_60XCONFIGURATION, ChannelConfig) == config_offset::channel_config, "ChannelConfig");
static_assert(offsetof(FT_60XCONFIGURATION, OptionalFeatureSupport) == config_offset::optional_features, "opt");
static_assert(offsetof(FT_60XCONFIGURATION, BatteryChargingGPIOConfig) == config_offset::battery_charging, "bat");
static_assert(offsetof(FT_60XCONFIGURATION, FlashEEPROMDetection) == config_offset::flash_detection, "flash");
static_assert(offsetof(FT_60XCONFIGURATION, MSIO_Control) == config_offset::msio_control, "MSIO offset");
static_assert(offsetof(FT_60XCONFIGURATION, GPIO_Control) == config_offset::gpio_control, "GPIO offset");
static_assert(static_cast<int>(CONFIGURATION_FIFO_CLK_100) == static_cast<int>(FifoClock::mhz100), "100 MHz enum");
static_assert(static_cast<int>(CONFIGURATION_FIFO_CLK_66) == static_cast<int>(FifoClock::mhz66), "66 MHz enum");
static_assert(static_cast<int>(CONFIGURATION_FIFO_CLK_50) == static_cast<int>(FifoClock::mhz50), "50 MHz enum");
static_assert(CONFIGURATION_FIFO_MODE_245 == kFifoMode245, "245 mode enum");
static_assert(CONFIGURATION_CHANNEL_CONFIG_1 == kChannelConfig1Bidirectional, "1-channel enum");
static_assert(CONFIGURATION_DEFAULT_VENDORID == kFtdiVendorId, "FTDI VID");
static_assert(CONFIGURATION_DEFAULT_PRODUCTID_601 == kFt601ProductId, "FT601 PID");

class Handle {
public:
    explicit Handle(const std::string& serial) {
        const FT_STATUS status = FT_Create(const_cast<char*>(serial.c_str()), FT_OPEN_BY_SERIAL_NUMBER, &value_);
        if (status != FT_OK) {
            throw DeviceError("FT_Create(" + serial + ") failed: " + d3xx::status_name(status));
        }
    }
    ~Handle() { (void)FT_Close(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    FT_HANDLE get() const { return value_; }

private:
    FT_HANDLE value_{};
};

class D3xxConfigDevice final : public ConfigDevice {
public:
    std::vector<std::string> list_serials() override {
        std::vector<std::string> serials;
        for (const auto& device : d3xx::enumerate_devices()) {
            serials.push_back(device.serial);
        }
        return serials;
    }

    ConfigImage read_config(const std::string& serial) override {
        Handle handle(serial);
        FT_60XCONFIGURATION config{};
        const FT_STATUS status = FT_GetChipConfiguration(handle.get(), &config);
        if (status != FT_OK) {
            throw DeviceError("FT_GetChipConfiguration failed: " + d3xx::status_name(status));
        }
        ConfigImage image{};
        std::memcpy(image.data(), &config, image.size());
        return image;
    }

    void write_config(const std::string& serial, const ConfigImage& image) override {
        FT_60XCONFIGURATION config{};
        std::memcpy(&config, image.data(), image.size());
        Handle handle(serial);
        // The FT601 restarts after this call (AN_379 2.31); the handle is closed
        // immediately afterwards and never reused.
        const FT_STATUS status = FT_SetChipConfiguration(handle.get(), &config);
        if (status != FT_OK) {
            throw DeviceError("FT_SetChipConfiguration failed: " + d3xx::status_name(status));
        }
    }

    std::string environment(const std::string& serial) override { return d3xx::describe_environment(serial); }
};

void usage(const char* exe) {
    std::cout
        << "Usage:\n"
        << "  " << exe << " preview --serial S --fifo-clock 66|50|100 --evidence-dir DIR\n"
        << "  " << exe << " apply   --serial S --fifo-clock 66|50|100 --expect-current-sha256 HEX --evidence-dir DIR"
                          " --confirm-write\n"
        << "  " << exe << " restore --serial S --backup FILE --expect-backup-sha256 HEX --evidence-dir DIR"
                          " [--confirm-write]\n"
        << "  " << exe << " verify  --serial S --expected FILE --evidence-dir DIR\n\n"
        << "preview and verify are read-only. apply changes ONLY FIFOClock, writes once, waits for\n"
        << "re-enumeration and compares a full readback. restore without --confirm-write is a dry run.\n"
        << "No command retries a write. Evidence files are never overwritten.\n"
        << "Exit codes: 0 ok, 1 error before any write, 2 usage, 3 refused (nothing written),\n"
        << "4 write attempted but not verified, 5 verify mismatch.\n\n"
        << "TDC firmware: releases 1-5 need --fifo-clock 66, release 6 needs --fifo-clock 50.\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        usage(argv[0]);
        return 0;
    }
    const std::string command = argv[1];
    if (command == "help" || command == "--help" || command == "-h") {
        usage(argv[0]);
        return 0;
    }
    std::map<std::string, std::string> args;
    bool confirm_write = false;
    for (int index = 2; index < argc; ++index) {
        const std::string key = argv[index];
        if (key == "--confirm-write") {
            confirm_write = true;
        } else if (key.rfind("--", 0) == 0 && index + 1 < argc && args.count(key) == 0) {
            args[key] = argv[++index];
        } else {
            std::cerr << "Unexpected or repeated argument: " << key << '\n';
            usage(argv[0]);
            return config_exit::usage;
        }
    }
    const auto take = [&](const std::string& key) -> std::string {
        const auto it = args.find(key);
        if (it == args.end()) {
            return {};
        }
        auto value = it->second;
        args.erase(it);
        return value;
    };
    const auto serial = take("--serial");
    const auto evidence = take("--evidence-dir");
    FifoClock clock = FifoClock::mhz66;
    std::string clock_text;
    if (command == "preview" || command == "apply") {
        clock_text = take("--fifo-clock");
        if (clock_text == "100") {
            clock = FifoClock::mhz100;
        } else if (clock_text == "50") {
            clock = FifoClock::mhz50;
        } else if (clock_text != "66") {
            std::cerr << "--fifo-clock must be 66, 50 or 100\n";
            return config_exit::usage;
        }
    }
    const auto expect_current = command == "apply" ? take("--expect-current-sha256") : std::string();
    const auto backup = command == "restore" ? take("--backup") : std::string();
    const auto expect_backup = command == "restore" ? take("--expect-backup-sha256") : std::string();
    const auto expected = command == "verify" ? take("--expected") : std::string();
    const bool missing = serial.empty() || evidence.empty() || (command == "apply" && expect_current.empty()) ||
                         (command == "restore" && (backup.empty() || expect_backup.empty())) ||
                         (command == "verify" && expected.empty());
    const bool known = command == "preview" || command == "apply" || command == "restore" || command == "verify";
    if (!known || missing || !args.empty() || (confirm_write && (command == "preview" || command == "verify"))) {
        std::cerr << (known ? "Missing, unknown or inapplicable option(s)\n" : "Unknown command\n");
        usage(argv[0]);
        return config_exit::usage;
    }

    D3xxConfigDevice device;
    WorkflowContext ctx{device, std::cout, argv[0],
                        [](std::chrono::milliseconds duration) { std::this_thread::sleep_for(duration); },
                        [] { return std::chrono::steady_clock::now(); }};
    if (command == "preview") {
        return run_config_preview(ctx, serial, clock, evidence);
    }
    if (command == "apply") {
        return run_config_apply(ctx, serial, clock, expect_current, evidence, confirm_write);
    }
    if (command == "restore") {
        return run_config_restore(ctx, serial, backup, expect_backup, evidence, confirm_write);
    }
    return run_config_verify(ctx, serial, expected, evidence);
}
