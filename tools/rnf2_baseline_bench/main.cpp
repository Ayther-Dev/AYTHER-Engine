#include <ayther/audio_hd_mixer.h>
#include <ayther/ayther_recording.h>
#include <ayther/ayther_session.h>

#ifdef _WIN32
// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
// clang-format on
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double to_ms(const Clock::duration d) {
  return std::chrono::duration<double, std::milli>(d).count();
}

struct Stats {
  double p50 = 0.0;
  double p95 = 0.0;
  double p99 = 0.0;
  double max = 0.0;
};

Stats compute_stats(std::vector<double> samples) {
  Stats s;
  if (samples.empty()) {
    return s;
  }
  std::sort(samples.begin(), samples.end());
  auto pct = [&](const double p) {
    const size_t idx =
        static_cast<size_t>(p * static_cast<double>(samples.size() - 1));
    return samples[idx];
  };
  s.p50 = pct(0.50);
  s.p95 = pct(0.95);
  s.p99 = pct(0.99);
  s.max = samples.back();
  return s;
}

size_t current_working_set_bytes() {
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS pmc{};
  if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
    return static_cast<size_t>(pmc.WorkingSetSize);
  }
#endif
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  std::string core_path;
  std::string rom_path;
  std::string pack_path;
  std::string trust_path;
  std::vector<std::string> take_paths;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--core" && i + 1 < argc) {
      core_path = argv[++i];
    } else if (arg == "--rom" && i + 1 < argc) {
      rom_path = argv[++i];
    } else if (arg == "--pack" && i + 1 < argc) {
      pack_path = argv[++i];
    } else if (arg == "--trust" && i + 1 < argc) {
      trust_path = argv[++i];
    } else if (arg == "--take" && i + 1 < argc) {
      take_paths.emplace_back(argv[++i]);
    }
  }

  if (core_path.empty() || rom_path.empty() || pack_path.empty() ||
      take_paths.empty()) {
    std::fprintf(stderr,
                 "Usage: %s --core <dll> --rom <rom> --pack <ay> --take <take> "
                 "[--take <take> ...]\n",
                 argv[0]);
    return 2;
  }

  const size_t rss_before = current_working_set_bytes();

  ayther::AytherSession::Config cfg;
  cfg.core_path = core_path;
  cfg.rom_path = rom_path;
  cfg.pack_path = pack_path;
  if (!trust_path.empty()) {
    cfg.trust_registry = trust_path;
  }

  const auto t_load_start = Clock::now();
  auto session_res = ayther::AytherSession::create(cfg);
  const auto t_load_end = Clock::now();

  if (!session_res) {
    std::fprintf(stderr, "Failed to create session: %s\n",
                 session_res.error.message.c_str());
    return 1;
  }
  auto &session = *session_res;
  session->set_audio_runtime_substitution(true);

  const size_t rss_after_load = current_working_set_bytes();
  const double load_ms = to_ms(t_load_end - t_load_start);
  std::printf("PACK_LOAD_MS=%.3f RSS_BEFORE_KIB=%zu RSS_AFTER_LOAD_KIB=%zu\n",
              load_ms, rss_before / 1024, rss_after_load / 1024);

  std::vector<double> step_times_ms;
  std::vector<double> ser_times_ms;
  std::vector<double> unser_times_ms;
  size_t max_state_bytes = 0;

  for (const auto &take_path : take_paths) {
    auto rec_opt = ayther::AytherRecording::load(take_path);
    if (!rec_opt) {
      std::fprintf(stderr, "Failed to load take: %s\n", take_path.c_str());
      return 1;
    }
    const ayther::AytherRecording &rec = *rec_opt;
    if (rec.initial_state.empty()) {
      std::fprintf(stderr, "Take has empty initial_state: %s\n",
                   take_path.c_str());
      return 1;
    }
    auto ur = session->unserialize(rec.initial_state);
    if (!ur) {
      std::fprintf(stderr,
                   "SKIP_TAKE %s: unserialize initial_state failed: %s\n",
                   take_path.c_str(), ur.error.message.c_str());
      continue;
    }

    const uint32_t frames = rec.frame_count();
    std::vector<double> take_step_ms;
    take_step_ms.reserve(frames);
    std::vector<uint8_t> state_buf;

    for (uint32_t f = 0; f < frames; ++f) {
      session->set_input(0, rec.inputs[f]);
      const auto t0 = Clock::now();
      session->step();
      const auto t1 = Clock::now();
      const double dt = to_ms(t1 - t0);
      take_step_ms.push_back(dt);
      step_times_ms.push_back(dt);

      if (f % 30 == 0) {
        const auto s0 = Clock::now();
        const auto sr = session->serialize(state_buf);
        const auto s1 = Clock::now();
        if (sr) {
          ser_times_ms.push_back(to_ms(s1 - s0));
          max_state_bytes = std::max(max_state_bytes, state_buf.size());

          const auto u0 = Clock::now();
          (void)session->unserialize(state_buf);
          const auto u1 = Clock::now();
          unser_times_ms.push_back(to_ms(u1 - u0));
        }
      }
    }

    const Stats ts = compute_stats(take_step_ms);
    std::printf(
        "TAKE=%s FRAMES=%u STEP_MS p50=%.4f p95=%.4f p99=%.4f max=%.4f\n",
        take_path.c_str(), frames, ts.p50, ts.p95, ts.p99, ts.max);
  }

  const size_t rss_after_takes = current_working_set_bytes();
  const Stats all_steps = compute_stats(step_times_ms);
  const Stats all_ser = compute_stats(ser_times_ms);
  const Stats all_unser = compute_stats(unser_times_ms);

  std::printf("ALL_TAKES_STEP_MS p50=%.4f p95=%.4f p99=%.4f max=%.4f\n",
              all_steps.p50, all_steps.p95, all_steps.p99, all_steps.max);
  std::printf("STATE_BYTES_MAX=%zu SERIALIZE_MS p95=%.4f p99=%.4f max=%.4f\n",
              max_state_bytes, all_ser.p95, all_ser.p99, all_ser.max);
  std::printf("UNSERIALIZE_MS p95=%.4f p99=%.4f max=%.4f\n", all_unser.p95,
              all_unser.p99, all_unser.max);
  std::printf("RSS_AFTER_TAKES_KIB=%zu\n", rss_after_takes / 1024);

  // Measure 32 simultaneous HD voices in HdMixer (735 frames = 16.67 ms at 44.1
  // kHz).
  HdMixer mixer;
  auto pcm = std::make_shared<std::vector<int16_t>>(44100 * 2, 500);
  for (uint64_t k = 1; k <= 32; ++k) {
    mixer.start(k, pcm, 0, 0, 0.25f, true, false, 0, 0);
  }
  std::vector<int16_t> mix_buf(735 * 2, 0);
  std::vector<double> mix_times_ms;
  mix_times_ms.reserve(1000);
  for (uint64_t iter = 0; iter < 1000; ++iter) {
    const auto m0 = Clock::now();
    mixer.mix_into(mix_buf.data(), 735, iter * 735);
    const auto m1 = Clock::now();
    mix_times_ms.push_back(to_ms(m1 - m0));
  }
  const Stats ms = compute_stats(mix_times_ms);
  std::printf("HD_MIXER_32_VOICES_MS p50=%.4f p95=%.4f p99=%.4f max=%.4f\n",
              ms.p50, ms.p95, ms.p99, ms.max);

  return 0;
}
