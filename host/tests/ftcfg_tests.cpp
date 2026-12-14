// Hardware-free tests for the FT601 configuration workflow (ftcfg). Fakes
// stand in for D3XX; no FTDI header or device is used.
//
// Copied from Test_project (host/tests/host_tools_tests.cpp, commit d9b5349,
// the SHA-256 and configuration sections) on 2026-12-14. Dantagger changes:
// 50 MHz is an allowed target (TDC firmware release 6); 40 MHz stays refused;
// test_fifo_clock_50 added.

#include "au2ft601/config_workflow.hpp"
#include "au2ft601/ft601_config.hpp"
#include "au2ft601/sha256.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

using namespace au2ft601;
namespace fs = std::filesystem;

constexpr const char* kSerial = "000000000001";
constexpr const char* kRecordedBackupSha = "cf8c106c805fb535ca81ebff517af1ad711a6a4a2f69485d004eca47abd2c520";

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

// ---------------------------------------------------------------- SHA-256

void test_sha256_vectors() {
    const std::string abc = "abc";
    require(sha256_hex(nullptr, 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
            "sha256 empty");
    require(sha256_hex(reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size()) ==
                "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "sha256 abc");
    const std::string two_block = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    require(sha256_hex(reinterpret_cast<const std::uint8_t*>(two_block.data()), two_block.size()) ==
                "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
            "sha256 two-block");
    const std::vector<std::uint8_t> million(1000000, 'a');
    require(sha256_hex(million.data(), million.size()) ==
                "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
            "sha256 million a");
}

// ---------------------------------------------------------- configuration

ConfigImage load_recorded(const fs::path& path) {
    ConfigImage image{};
    std::string error;
    require(load_config_image(path, image, error), "load recorded backup: " + error);
    require(config_sha256(image) == kRecordedBackupSha, "recorded backup hash changed");
    return image;
}

void test_config_decode_and_change(const ConfigImage& recorded) {
    std::size_t covered = 0;
    for (const auto& field : config_fields()) {
        require(field.offset == covered, std::string("field map gap before ") + field.name);
        covered += field.size;
    }
    require(covered == kFt601ConfigSize, "field map does not cover all 152 bytes");

    const auto d = decode_config(recorded);
    require(d.vendor_id == 0x0403 && d.product_id == 0x601f, "decoded VID:PID");
    require(d.strings_valid && d.manufacturer == "FTDI" && d.description == "FTDI SuperSpeed-FIFO Bridge" &&
                d.serial == kSerial,
            "decoded string descriptors");
    require(d.fifo_clock == 0 && d.fifo_mode == 0 && d.channel_config == 2 && d.optional_features == 0x03c2,
            "decoded clock/mode/channel/features");

    ConfigImage proposed{};
    std::string reason;
    require(make_clock_change(recorded, FifoClock::mhz66, proposed, reason) == ClockChange::changed,
            "66 MHz change refused: " + reason);
    const auto diffs = diff_config(recorded, proposed);
    require(diffs.size() == 1 && diffs[0].field == "FIFOClock" && diffs[0].before == std::vector<std::uint8_t>{0} &&
                diffs[0].after == std::vector<std::uint8_t>{1},
            "change is not FIFOClock-only 0 -> 1");
    std::size_t differing_bytes = 0;
    for (std::size_t i = 0; i < kFt601ConfigSize; ++i) {
        differing_bytes += recorded[i] != proposed[i] ? 1U : 0U;
    }
    require(differing_bytes == 1 && proposed[config_offset::fifo_clock] == 1, "exactly one byte must change");
    require(format_diff(diffs).find("100 MHz -> 66.67 MHz") != std::string::npos, "diff text");

    ConfigImage again{};
    require(make_clock_change(proposed, FifoClock::mhz66, again, reason) == ClockChange::already_at_target &&
                again == proposed,
            "already-at-target not detected");
    require(make_clock_change(recorded, FifoClock::mhz40, again, reason) == ClockChange::refused,
            "40 MHz target must be refused");

    auto bad = recorded;
    bad[config_offset::fifo_mode] = 1;
    require(make_clock_change(bad, FifoClock::mhz66, again, reason) == ClockChange::refused, "600 mode accepted");
    bad = recorded;
    bad[config_offset::channel_config] = 0;
    require(make_clock_change(bad, FifoClock::mhz66, again, reason) == ClockChange::refused, "4-channel accepted");
    bad = recorded;
    bad[config_offset::product_id] = 0x1e;
    require(make_clock_change(bad, FifoClock::mhz66, again, reason) == ClockChange::refused, "FT600 PID accepted");
    bad = recorded;
    bad[config_offset::string_descriptors + 1] = 0x04;
    require(make_clock_change(bad, FifoClock::mhz66, again, reason) == ClockChange::refused,
            "broken string descriptors accepted");
    bad = recorded;
    bad[config_offset::fifo_clock] = 9;
    require(make_clock_change(bad, FifoClock::mhz66, again, reason) == ClockChange::refused, "unknown clock accepted");
}

struct FakeConfigDevice final : ConfigDevice {
    explicit FakeConfigDevice(const ConfigImage& image) : stored(image) {}

    std::vector<std::string> list_serials() override {
        ++list_calls;
        if (list_throws) {
            throw DeviceError("fake enumeration failure");
        }
        if (writes > 0 && never_return) {
            return {};
        }
        if (absent_remaining > 0) {
            --absent_remaining;
            return {};
        }
        auto serials = extra_serials;
        serials.push_back(kSerial);
        return serials;
    }

    ConfigImage read_config(const std::string& serial) override {
        require(serial == kSerial, "fake read with wrong serial");
        if (read_errors_remaining > 0) {
            --read_errors_remaining;
            throw DeviceError("fake FT_Create failure during re-enumeration");
        }
        return stored;
    }

    void write_config(const std::string& serial, const ConfigImage& image) override {
        require(serial == kSerial, "fake write with wrong serial");
        ++writes;
        written.push_back(image);
        absent_remaining = absent_polls_after_write;
        read_errors_remaining = read_errors_after_write;
        if (fail_write && !apply_on_failed_write) {
            throw DeviceError("fake FT_SetChipConfiguration failure");
        }
        stored = image;
        if (corrupt_offset) {
            stored[*corrupt_offset] ^= 0xffU;
        }
        if (fail_write) {
            throw DeviceError("fake FT_SetChipConfiguration failure after apply");
        }
    }

    std::string environment(const std::string&) override { return "fake device"; }

    ConfigImage stored;
    std::vector<ConfigImage> written;
    std::vector<std::string> extra_serials;
    int writes{0};
    int list_calls{0};
    bool list_throws{false};
    bool fail_write{false};
    bool apply_on_failed_write{false};
    bool never_return{false};
    int absent_polls_after_write{0};
    int absent_remaining{0};
    int read_errors_after_write{0};
    int read_errors_remaining{0};
    std::optional<std::size_t> corrupt_offset;
};

struct Harness {
    explicit Harness(const ConfigImage& image) : device(image) {}

    WorkflowContext context() {
        WorkflowContext ctx{device, out, "au2ft601-ftcfg",
                            [this](std::chrono::milliseconds d) { now += d; slept += d; },
                            [this] { return now; }};
        ctx.settle = std::chrono::milliseconds(1500);
        ctx.reenumeration_timeout = std::chrono::milliseconds(5000);
        ctx.poll_interval = std::chrono::milliseconds(250);
        return ctx;
    }

    FakeConfigDevice device;
    std::ostringstream out;
    std::chrono::steady_clock::time_point now{};
    std::chrono::milliseconds slept{0};
};

class TempRoot {
public:
    TempRoot() : path_(fs::temp_directory_path() / ("dantagger-ftcfg-tests-" + std::to_string(::getpid()))) {
        fs::remove_all(path_);
        fs::create_directories(path_);
    }
    ~TempRoot() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    fs::path dir(const std::string& name) const { return path_ / name; }

private:
    fs::path path_;
};

ConfigImage read_file(const fs::path& path) {
    ConfigImage image{};
    std::string error;
    require(load_config_image(path, image, error), error);
    return image;
}

void test_preview(const ConfigImage& recorded, const TempRoot& tmp) {
    Harness h(recorded);
    auto ctx = h.context();
    const auto dir = tmp.dir("preview");
    require(run_config_preview(ctx, kSerial, FifoClock::mhz66, dir) == config_exit::ok, "preview failed:\n" + h.out.str());
    require(h.device.writes == 0, "preview wrote the device");
    require(read_file(dir / "preview-before.bin") == recorded, "preview backup differs");
    auto proposed = recorded;
    proposed[config_offset::fifo_clock] = 1;
    require(read_file(dir / "preview-proposed.bin") == proposed, "preview proposal differs");
    require(fs::exists(dir / "preview-diff.txt") && fs::exists(dir / "preview-log.txt") &&
                fs::exists(dir / "preview-before.txt"),
            "preview evidence missing");
    require(h.out.str().find(std::string("--expect-current-sha256 ") + kRecordedBackupSha) != std::string::npos,
            "preview does not print the apply hash");

    Harness again(recorded);
    auto ctx2 = again.context();
    require(run_config_preview(ctx2, kSerial, FifoClock::mhz66, dir) == config_exit::failure &&
                again.device.list_calls == 0,
            "preview overwrote existing evidence");

    Harness dup(recorded);
    dup.device.extra_serials.push_back(kSerial);
    auto ctx3 = dup.context();
    require(run_config_preview(ctx3, kSerial, FifoClock::mhz66, tmp.dir("preview-dup")) == config_exit::failure,
            "duplicate serial accepted");

    Harness missing(recorded);
    auto ctx4 = missing.context();
    require(run_config_preview(ctx4, "000000000009", FifoClock::mhz66, tmp.dir("preview-missing")) ==
                config_exit::failure,
            "absent serial accepted");
}

void test_apply_success(const ConfigImage& recorded, const TempRoot& tmp) {
    Harness h(recorded);
    h.device.absent_polls_after_write = 3;
    h.device.read_errors_after_write = 1;
    auto ctx = h.context();
    const auto dir = tmp.dir("apply-ok");
    const int code = run_config_apply(ctx, kSerial, FifoClock::mhz66, kRecordedBackupSha, dir, true);
    require(code == config_exit::ok, "apply failed:\n" + h.out.str());
    require(h.device.writes == 1, "apply must write exactly once");
    auto expected = recorded;
    expected[config_offset::fifo_clock] = 1;
    require(h.device.written[0] == expected && h.device.stored == expected, "apply wrote the wrong image");
    require(read_file(dir / "apply-before.bin") == recorded && read_file(dir / "apply-expected.bin") == expected &&
                read_file(dir / "apply-readback.bin") == expected,
            "apply evidence images");
    require(h.out.str().find("absence observed during polling: yes") != std::string::npos,
            "re-enumeration absence not reported");
    require(h.out.str().find("restore --serial") != std::string::npos, "restore command not printed");
    require(h.slept >= std::chrono::milliseconds(1500), "settle delay skipped");
}

void test_apply_refusals(const ConfigImage& recorded, const TempRoot& tmp) {
    {
        Harness h(recorded);
        auto ctx = h.context();
        require(run_config_apply(ctx, kSerial, FifoClock::mhz66, kRecordedBackupSha, tmp.dir("apply-noconfirm"),
                                 false) == config_exit::refused &&
                    h.device.writes == 0 && h.device.list_calls == 0,
                "apply without --confirm-write");
    }
    {
        Harness h(recorded);
        auto ctx = h.context();
        require(run_config_apply(ctx, kSerial, FifoClock::mhz66, std::string(64, '0'), tmp.dir("apply-sha"), true) ==
                        config_exit::refused &&
                    h.device.writes == 0,
                "apply with stale hash wrote");
        require(fs::exists(tmp.dir("apply-sha") / "apply-before.bin"), "stale-hash run did not keep its backup");
    }
    {
        auto at66 = recorded;
        at66[config_offset::fifo_clock] = 1;
        Harness h(at66);
        auto ctx = h.context();
        require(run_config_apply(ctx, kSerial, FifoClock::mhz66, config_sha256(at66), tmp.dir("apply-already"),
                                 true) == config_exit::ok &&
                    h.device.writes == 0,
                "already-at-target wrote");
    }
    {
        auto mode600 = recorded;
        mode600[config_offset::fifo_mode] = 1;
        Harness h(mode600);
        auto ctx = h.context();
        require(run_config_apply(ctx, kSerial, FifoClock::mhz66, config_sha256(mode600), tmp.dir("apply-600"), true) ==
                        config_exit::refused &&
                    h.device.writes == 0,
                "600-mode device written");
    }
    {
        Harness h(recorded);
        h.device.list_throws = true;
        auto ctx = h.context();
        require(run_config_apply(ctx, kSerial, FifoClock::mhz66, kRecordedBackupSha, tmp.dir("apply-enum"), true) ==
                        config_exit::failure &&
                    h.device.writes == 0,
                "enumeration failure not handled");
    }
    {
        // Evidence collision is detected before any device access.
        const auto dir = tmp.dir("apply-collision");
        fs::create_directories(dir);
        { std::ofstream(dir / "apply-readback.bin") << "x"; }
        Harness h(recorded);
        auto ctx = h.context();
        require(run_config_apply(ctx, kSerial, FifoClock::mhz66, kRecordedBackupSha, dir, true) ==
                        config_exit::failure &&
                    h.device.writes == 0,
                "post-write evidence collision not caught before writing");
    }
}

void test_apply_failures(const ConfigImage& recorded, const TempRoot& tmp) {
    {
        Harness h(recorded);
        h.device.fail_write = true;
        auto ctx = h.context();
        require(run_config_apply(ctx, kSerial, FifoClock::mhz66, kRecordedBackupSha, tmp.dir("apply-writefail"),
                                 true) == config_exit::write_unverified &&
                    h.device.writes == 1,
                "failed write retried or misreported");
        require(h.out.str().find("appears unchanged") != std::string::npos, "unchanged state not reported");
    }
    {
        Harness h(recorded);
        h.device.fail_write = true;
        h.device.apply_on_failed_write = true;
        auto ctx = h.context();
        require(run_config_apply(ctx, kSerial, FifoClock::mhz66, kRecordedBackupSha, tmp.dir("apply-writeodd"),
                                 true) == config_exit::write_unverified &&
                    h.device.writes == 1,
                "error-with-matching-readback must still fail");
    }
    {
        Harness h(recorded);
        h.device.corrupt_offset = config_offset::gpio_control;
        auto ctx = h.context();
        require(run_config_apply(ctx, kSerial, FifoClock::mhz66, kRecordedBackupSha, tmp.dir("apply-mismatch"),
                                 true) == config_exit::write_unverified &&
                    h.device.writes == 1,
                "readback mismatch not detected");
        require(h.out.str().find("GPIO_Control") != std::string::npos, "mismatching field not named");
    }
    {
        Harness h(recorded);
        h.device.never_return = true;
        auto ctx = h.context();
        require(run_config_apply(ctx, kSerial, FifoClock::mhz66, kRecordedBackupSha, tmp.dir("apply-gone"), true) ==
                        config_exit::write_unverified &&
                    h.device.writes == 1,
                "re-enumeration timeout not reported");
        require(h.out.str().find("UNKNOWN") != std::string::npos, "unknown state not reported");
        require(h.slept <= std::chrono::milliseconds(1500 + 5000 + 250), "re-enumeration wait unbounded");
    }
}

void test_restore(const ConfigImage& recorded, const TempRoot& tmp) {
    const fs::path backup = tmp.dir("preview") / "preview-before.bin";  // produced by test_preview
    auto at66 = recorded;
    at66[config_offset::fifo_clock] = 1;
    {
        Harness h(at66);
        auto ctx = h.context();
        require(run_config_restore(ctx, kSerial, backup, kRecordedBackupSha, tmp.dir("restore-dry"), false) ==
                        config_exit::refused &&
                    h.device.writes == 0,
                "restore dry run wrote");
        require(h.out.str().find("FIFOClock") != std::string::npos, "restore dry run shows no diff");
    }
    {
        Harness h(at66);
        h.device.absent_polls_after_write = 2;
        auto ctx = h.context();
        require(run_config_restore(ctx, kSerial, backup, kRecordedBackupSha, tmp.dir("restore-ok"), true) ==
                        config_exit::ok,
                "restore failed:\n" + h.out.str());
        require(h.device.writes == 1 && h.device.stored == recorded, "restore wrote the wrong image");
    }
    {
        Harness h(at66);
        auto ctx = h.context();
        require(run_config_restore(ctx, kSerial, backup, std::string(64, 'a'), tmp.dir("restore-sha"), true) ==
                        config_exit::refused &&
                    h.device.writes == 0,
                "restore with wrong backup hash wrote");
    }
    {
        Harness h(recorded);
        auto ctx = h.context();
        require(run_config_restore(ctx, kSerial, backup, kRecordedBackupSha, tmp.dir("restore-same"), true) ==
                        config_exit::ok &&
                    h.device.writes == 0,
                "restore of identical image wrote");
    }
    {
        Harness h(at66);
        auto ctx = h.context();
        require(run_config_restore(ctx, "000000000002", backup, kRecordedBackupSha, tmp.dir("restore-other"), true) ==
                        config_exit::refused &&
                    h.device.writes == 0,
                "restore to a different serial accepted");
    }
}

void test_verify(const ConfigImage& recorded, const TempRoot& tmp) {
    const fs::path backup = tmp.dir("preview") / "preview-before.bin";
    {
        Harness h(recorded);
        auto ctx = h.context();
        require(run_config_verify(ctx, kSerial, backup, tmp.dir("verify-ok")) == config_exit::ok &&
                    h.device.writes == 0,
                "verify of matching image failed");
    }
    {
        auto at66 = recorded;
        at66[config_offset::fifo_clock] = 1;
        Harness h(at66);
        auto ctx = h.context();
        require(run_config_verify(ctx, kSerial, backup, tmp.dir("verify-bad")) == config_exit::mismatch &&
                    h.device.writes == 0,
                "verify mismatch not reported");
    }
}

// ------------------------------------------------- 50 MHz (TDC release 6)

void test_fifo_clock_50(const ConfigImage& recorded, const TempRoot& tmp) {
    // The change itself: FIFOClock only, 100 MHz (the recorded image) -> 50 MHz.
    ConfigImage proposed{};
    std::string reason;
    require(make_clock_change(recorded, FifoClock::mhz50, proposed, reason) == ClockChange::changed,
            "50 MHz change refused: " + reason);
    const auto diffs = diff_config(recorded, proposed);
    require(diffs.size() == 1 && diffs[0].field == "FIFOClock" && diffs[0].before == std::vector<std::uint8_t>{0} &&
                diffs[0].after == std::vector<std::uint8_t>{2},
            "50 MHz change is not FIFOClock-only 0 -> 2");
    require(format_diff(diffs).find("100 MHz -> 50 MHz") != std::string::npos, "50 MHz diff text");
    std::size_t differing_bytes = 0;
    for (std::size_t i = 0; i < kFt601ConfigSize; ++i) {
        differing_bytes += recorded[i] != proposed[i] ? 1U : 0U;
    }
    require(differing_bytes == 1, "50 MHz: exactly one byte must change");

    // 66.67 MHz (releases 1-5) -> 50 MHz (release 6) and back.
    auto at66 = recorded;
    at66[config_offset::fifo_clock] = 1;
    ConfigImage to50{};
    require(make_clock_change(at66, FifoClock::mhz50, to50, reason) == ClockChange::changed &&
                to50[config_offset::fifo_clock] == 2,
            "66.67 -> 50 MHz refused: " + reason);
    ConfigImage back{};
    require(make_clock_change(to50, FifoClock::mhz66, back, reason) == ClockChange::changed && back == at66,
            "50 -> 66.67 MHz does not restore the 66.67 MHz image");
    require(make_clock_change(to50, FifoClock::mhz50, back, reason) == ClockChange::already_at_target,
            "50 MHz already-at-target not detected");

    // preview prints an apply command with --fifo-clock 50; apply writes once and reads back.
    Harness h(at66);
    auto ctx = h.context();
    const auto dir = tmp.dir("preview-50");
    require(run_config_preview(ctx, kSerial, FifoClock::mhz50, dir) == config_exit::ok && h.device.writes == 0,
            "50 MHz preview failed:\n" + h.out.str());
    require(h.out.str().find("--fifo-clock 50 --expect-current-sha256 " + config_sha256(at66)) != std::string::npos,
            "50 MHz preview does not print the 50 MHz apply command:\n" + h.out.str());
    require(read_file(dir / "preview-proposed.bin") == to50, "50 MHz preview proposal differs");

    Harness a(at66);
    a.device.absent_polls_after_write = 2;
    auto actx = a.context();
    require(run_config_apply(actx, kSerial, FifoClock::mhz50, config_sha256(at66), tmp.dir("apply-50"), true) ==
                    config_exit::ok,
            "50 MHz apply failed:\n" + a.out.str());
    require(a.device.writes == 1 && a.device.stored == to50, "50 MHz apply wrote the wrong image or wrote twice");
}

}  // namespace

int main(int argc, char** argv) {
    const fs::path backup =
        argc > 1 ? fs::path(argv[1]) : fs::path("host/tests/data/ft601-config-000000000001.bin");
    try {
        test_sha256_vectors();
        const auto recorded = load_recorded(backup);
        test_config_decode_and_change(recorded);
        {
            TempRoot tmp;
            test_preview(recorded, tmp);
            test_apply_success(recorded, tmp);
            test_apply_refusals(recorded, tmp);
            test_apply_failures(recorded, tmp);
            test_restore(recorded, tmp);
            test_verify(recorded, tmp);
            test_fifo_clock_50(recorded, tmp);
        }
        std::cout << "ftcfg_tests PASS\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "ftcfg_tests FAIL: " << exception.what() << '\n';
        return 1;
    }
}
