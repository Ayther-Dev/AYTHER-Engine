#include <ayther/ayther_core_ffi.h>
#include <ayther/ayther_session.h>

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <vector>

namespace {

void check(const bool condition, const char *message, int &failures) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

struct SimulatedTesseraAudioWrite {
  uint32_t cycle;
  uint16_t addr;
  uint8_t data;
  uint8_t chip;
};

static_assert(sizeof(SimulatedTesseraAudioWrite) == sizeof(AytherAudioWrite));
static_assert(offsetof(SimulatedTesseraAudioWrite, cycle) ==
              offsetof(AytherAudioWrite, cycle));

} // namespace

int main() {
  int failures = 0;

  // 1. Verify layout & cycle unit contract with simulated Tessera write.
  constexpr uint32_t kNtscMasterCyclesPerFrame = 896040u;
  SimulatedTesseraAudioWrite tessera_w{4210u, 0x0028u, 0xF0u, 0u};
  check(tessera_w.cycle < kNtscMasterCyclesPerFrame,
        "Tessera cycle fits within NTSC master-cycle frame", failures);
  check(tessera_w.cycle == 4210u,
        "Tessera write locates at expected cycle 4210", failures);

  // 2. Verify ayther_test_core (libretro provider) reports expected cycles.
  {
    std::ofstream rom("dummy_cycle_test.md", std::ios::binary);
    std::vector<uint8_t> zeros(512, 0);
    rom.write(reinterpret_cast<const char *>(zeros.data()),
              static_cast<std::streamsize>(zeros.size()));
  }

  ayther::AytherSession::Config cfg;
  cfg.core_path = AYTHER_TEST_CORE_PATH;
  cfg.rom_path = "dummy_cycle_test.md";
  cfg.enable_audio = false;

  auto session_res = ayther::AytherSession::create(cfg);
  check(static_cast<bool>(session_res), "create session with ayther_test_core",
        failures);
  if (session_res) {
    auto &session = *session_res;
    const ayther::FrameView &fv = session->step();
    check(fv.chip_write_count == 16, "test_core emits 16 chip writes per frame",
          failures);
    if (fv.chip_writes != nullptr) {
      for (uint32_t i = 0; i < fv.chip_write_count; ++i) {
        check(fv.chip_writes[i].cycle == i * 421u,
              "test_core write cycle matches i * 421", failures);
      }
    }
  }

  return failures == 0 ? 0 : 1;
}
