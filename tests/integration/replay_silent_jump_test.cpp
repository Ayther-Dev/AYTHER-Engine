// A silent jump inside a take leaves no notes behind: the Lab analyses the
// take with the audio closed, returns to the start and the user presses Play.
// The note that was sounding where the analysis ended must not be heard in the
// silence the take starts with.
//
// The test core plays a script (AYTHER-CHIP-SCRIPT): silence, and one PSG tone
// from kToneFrame that is never released. What the player hands to the device
// is read back from its WAV tee.
#include <ayther/ayther_recording.h>
#include <ayther/ayther_session.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;

int failures = 0;
void check(bool condition, const char *message) {
  if (!condition)
    ++failures;
  std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

constexpr uint32_t kFrames = 48;
constexpr uint32_t kToneFrame = 24;

void set_env(const char *name, const std::string &value) {
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

fs::path write_rom() {
  // Channel 0: period 0x0FE (about 440 Hz) at full volume.
  const uint8_t writes[] = {0x8E, 0x0F, 0x90};
  const char tag[] = "AYTHER-CHIP-SCRIPT";
  std::vector<uint8_t> rom(tag, tag + sizeof(tag) - 1);
  const auto put = [&](const void *data, size_t size) {
    const auto *bytes = static_cast<const uint8_t *>(data);
    rom.insert(rom.end(), bytes, bytes + size);
  };
  const auto count = static_cast<uint32_t>(std::size(writes));
  put(&count, sizeof count);
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t cycle = i * 100;
    const uint16_t addr = 0;
    const uint8_t data_and_chip[] = {writes[i], 1};
    put(&kToneFrame, sizeof kToneFrame);
    put(&cycle, sizeof cycle);
    put(&addr, sizeof addr);
    put(data_and_chip, sizeof data_and_chip);
  }
  rom.resize(std::max<size_t>(rom.size(), 512), 0);
  const fs::path path = fs::temp_directory_path() / "ayther_silent_jump.md";
  std::ofstream(path, std::ios::binary)
      .write(reinterpret_cast<const char *>(rom.data()),
             static_cast<std::streamsize>(rom.size()));
  return path;
}

fs::path wav_path() {
  return fs::temp_directory_path() / "ayther_silent_jump.wav";
}

/// Loudest swing of the WAV, or -1 when there is no audio in it.
int swing(const fs::path &wav) {
  std::ifstream in(wav, std::ios::binary);
  const std::vector<char> bytes((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
  constexpr size_t kHeader = 44;
  if (bytes.size() < kHeader + sizeof(int16_t))
    return -1;
  std::vector<int16_t> pcm((bytes.size() - kHeader) / sizeof(int16_t));
  std::memcpy(pcm.data(), bytes.data() + kHeader, pcm.size() * sizeof(int16_t));
  const auto [low, high] = std::minmax_element(pcm.begin(), pcm.end());
  return *high - *low;
}

/// Visits [0, silent_until] with the audio closed, returns to `start` still
/// closed, and plays (start, end] aloud. Returns what was heard.
int heard(const ayther::AytherSession::Config &config,
          const ayther::AytherRecording &take, uint32_t silent_until,
          uint32_t start, uint32_t end) {
  const fs::path wav = wav_path();
  std::error_code ec;
  fs::remove(wav, ec);
  {
    auto session = ayther::AytherSession::create(config);
    if (!session)
      return -1;
    (*session)->set_audio_audible(false);
    for (uint32_t f = 0; f <= silent_until; ++f)
      (void)(*session)->replay_seek(take, f);
    (void)(*session)->replay_seek(take, start);
    (*session)->set_audio_audible(true);
    for (uint32_t f = start + 1; f <= end; ++f)
      (void)(*session)->replay_seek(take, f);
  }
  const int result = swing(wav);
  fs::remove(wav, ec);
  return result;
}
} // namespace

int main() try {
  // The process reads its options once: before the first session. Each session
  // starts the file again.
  set_env("AYTHER_AUDIO_DUMP", wav_path().string());
  const fs::path rom = write_rom();
  ayther::AytherSession::Config config;
  config.core_path = AYTHER_TEST_CORE_PATH;
  config.rom_path = rom.string();
  config.enable_audio = true;
  config.derive_core_pack = false;

  ayther::AytherRecording take;
  {
    auto session = ayther::AytherSession::create(config);
    check(static_cast<bool>(session), "the recording session opens");
    if (!session)
      return 1;
    (*session)->record_start();
    for (uint32_t i = 0; i < kFrames; ++i)
      (void)(*session)->step();
    (*session)->record_stop();
    take = (*session)->take_recording();
  }
  check(take.frame_count() == kFrames, "the take holds every frame");

  const int tone = heard(config, take, 0, 0, kFrames - 1);
  const int from_start = heard(config, take, 0, 0, kToneFrame - 4);
  const int after_jump = heard(config, take, kFrames - 1, 0, kToneFrame - 4);
  const int into_tone = heard(config, take, 4, kToneFrame + 8, kFrames - 1);
  std::printf("swing: tone=%d from_start=%d after_jump=%d into_tone=%d\n", tone,
              from_start, after_jump, into_tone);
  check(tone > 1000, "control: the tone is heard when the take reaches it");
  check(from_start == 0, "control: the start of the take is silent");
  check(after_jump == 0,
        "a silent return to the start leaves no note of the end sounding");
  check(into_tone > 1000,
        "a silent jump forward keeps the note that is held at the target");
  return failures == 0 ? 0 : 1;
} catch (const std::exception &error) {
  std::fprintf(stderr, "[FAIL] %s\n", error.what());
  return 1;
}
