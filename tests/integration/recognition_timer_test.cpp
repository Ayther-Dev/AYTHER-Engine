#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <ayther/ayther_session.h>

#include "../support/tessera_native_config.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace {

using namespace ayther::test::tessera;

Bytes read_file(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    REQUIRE_MESSAGE(in.good(), "missing fixture " << path.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

} // namespace

TEST_CASE("recognition timer is disabled by default and records N samples for N frames when enabled") {
    ayther::AytherSession::Config config;
    config.provider = ayther::EmulationProvider::tessera_native;
    config.native_config =
        native_configuration("megadrive", read_file(AYTHER_FX02_PROGRAM),
                             Bytes(65536, 0), 1 /* TESSERA_SYSTEM_MEGA_DRIVE */);
    config.enable_audio = false;
    config.derive_core_pack = false;

    ayther::engine::NativeResult result;
    auto created = ayther::AytherSession::create(config, result);
    REQUIRE_MESSAGE(static_cast<bool>(created), "native session create failed");
    auto &session = *created;

    CHECK_FALSE(session->recognition_timer_enabled());
    for (int i = 0; i < 4; ++i) {
        (void)session->step();
    }
    CHECK(session->recognition_timer_samples_ms().empty());

    session->set_recognition_timer_enabled(true);
    CHECK(session->recognition_timer_enabled());
    constexpr int kTimedFrames = 6;
    for (int i = 0; i < kTimedFrames; ++i) {
        (void)session->step();
    }
    const auto samples = session->recognition_timer_samples_ms();
    CHECK(samples.size() == kTimedFrames);
    for (double ms : samples) {
        CHECK(ms >= 0.0);
    }

    session->clear_recognition_timer_samples();
    CHECK(session->recognition_timer_samples_ms().empty());
}
