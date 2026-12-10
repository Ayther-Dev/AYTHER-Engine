#include "audio_recognition/audio_state.hpp"
#include "audio_recognition/catalog.hpp"
#include "audio_recognition/pipeline.hpp"

#include <ayther/audio_hd_mixer.h>
#include <ayther/ayther_core_ffi.h>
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
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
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

std::vector<uint8_t> build_minimal_sf2() {
  constexpr uint32_t kSr = 44100;
  constexpr size_t kSamples = 1024;
  std::vector<uint8_t> smpl;
  smpl.reserve((kSamples + 46) * 2);
  for (size_t i = 0; i < kSamples; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(kSr);
    const auto v =
        static_cast<int16_t>(std::sin(t * 440.0f * 6.2831853f) * 16000.0f);
    smpl.push_back(static_cast<uint8_t>(v & 0xFF));
    smpl.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  }
  smpl.resize(smpl.size() + 46 * 2, 0);

  auto push_u16 = [](std::vector<uint8_t> &dst, uint16_t v) {
    dst.push_back(static_cast<uint8_t>(v & 0xFF));
    dst.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  };
  auto push_u32 = [](std::vector<uint8_t> &dst, uint32_t v) {
    dst.push_back(static_cast<uint8_t>(v & 0xFF));
    dst.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    dst.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    dst.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
  };
  auto push_name20 = [](std::vector<uint8_t> &dst, const char *s) {
    const size_t base = dst.size();
    dst.resize(base + 20, 0);
    std::memcpy(dst.data() + base, s, std::min<size_t>(std::strlen(s), 19));
  };
  auto chunk = [&](const char id[4], const std::vector<uint8_t> &body) {
    std::vector<uint8_t> out;
    out.reserve(8 + body.size() + 1);
    out.insert(out.end(), id, id + 4);
    push_u32(out, static_cast<uint32_t>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
    if (body.size() % 2 == 1)
      out.push_back(0);
    return out;
  };
  auto append = [](std::vector<uint8_t> &dst, const std::vector<uint8_t> &src) {
    dst.insert(dst.end(), src.begin(), src.end());
  };

  std::vector<uint8_t> info{'I', 'N', 'F', 'O'};
  append(info, chunk("ifil", {2, 0, 1, 0}));
  append(info, chunk("isng", {'E', 'M', 'U', '8', '0', '0', '0', 0}));
  append(info, chunk("INAM", {'A', 'y', 't', 'h', 'e', 'r', 0}));

  std::vector<uint8_t> sdta{'s', 'd', 't', 'a'};
  append(sdta, chunk("smpl", smpl));

  std::vector<uint8_t> phdr;
  for (int i = 0; i < 2; ++i) {
    push_name20(phdr, i == 0 ? "Test" : "EOP");
    push_u16(phdr, 0);
    push_u16(phdr, 0);
    push_u16(phdr, static_cast<uint16_t>(i));
    push_u32(phdr, 0);
    push_u32(phdr, 0);
    push_u32(phdr, 0);
  }
  std::vector<uint8_t> pbag;
  for (uint16_t g : {uint16_t{0}, uint16_t{1}}) {
    push_u16(pbag, g);
    push_u16(pbag, 0);
  }
  std::vector<uint8_t> pmod(10, 0);
  std::vector<uint8_t> pgen;
  push_u16(pgen, 41);
  push_u16(pgen, 0);
  pgen.resize(pgen.size() + 4, 0);

  std::vector<uint8_t> inst;
  for (int i = 0; i < 2; ++i) {
    push_name20(inst, i == 0 ? "Test" : "EOI");
    push_u16(inst, static_cast<uint16_t>(i));
  }
  std::vector<uint8_t> ibag;
  for (uint16_t g : {uint16_t{0}, uint16_t{2}}) {
    push_u16(ibag, g);
    push_u16(ibag, 0);
  }
  std::vector<uint8_t> imod(10, 0);
  std::vector<uint8_t> igen;
  push_u16(igen, 43);
  push_u16(igen, 0x7F00);
  push_u16(igen, 53);
  push_u16(igen, 0);
  igen.resize(igen.size() + 4, 0);

  std::vector<uint8_t> shdr;
  for (int i = 0; i < 2; ++i) {
    push_name20(shdr, i == 0 ? "TestSample" : "EOS");
    push_u32(shdr, 0);
    push_u32(shdr, i == 0 ? static_cast<uint32_t>(kSamples) : 0u);
    push_u32(shdr, 0);
    push_u32(shdr, i == 0 ? static_cast<uint32_t>(kSamples) : 0u);
    push_u32(shdr, i == 0 ? kSr : 0u);
    shdr.push_back(i == 0 ? 60 : 0);
    shdr.push_back(0);
    push_u16(shdr, 0);
    push_u16(shdr, i == 0 ? 1 : 0);
  }

  std::vector<uint8_t> pdta{'p', 'd', 't', 'a'};
  append(pdta, chunk("phdr", phdr));
  append(pdta, chunk("pbag", pbag));
  append(pdta, chunk("pmod", pmod));
  append(pdta, chunk("pgen", pgen));
  append(pdta, chunk("inst", inst));
  append(pdta, chunk("ibag", ibag));
  append(pdta, chunk("imod", imod));
  append(pdta, chunk("igen", igen));
  append(pdta, chunk("shdr", shdr));

  std::vector<uint8_t> body{'s', 'f', 'b', 'k'};
  append(body, chunk("LIST", info));
  append(body, chunk("LIST", sdta));
  append(body, chunk("LIST", pdta));
  return chunk("RIFF", body);
}

int run_rnf3_bench(const std::string &sf2_path) {
  using namespace ayther::audio_recognition;

  const size_t rss_start = current_working_set_bytes();

  // 1. Catalog in RNF-3 limits: 4,096 pieces, 4,096 sequences, 1,000,000 notes
  //    (with 128 pieces sharing signature 0xBEEF to stress 128 active
  //    candidates).
  std::vector<CatalogPiece> pieces;
  std::vector<CatalogSequence> sequences;
  std::vector<CatalogScore> scores;
  pieces.reserve(4096);
  sequences.reserve(4096);
  scores.reserve(256);

  constexpr size_t kScoreCount = 256;
  constexpr size_t kNotesPerScore = 1000000 / kScoreCount;
  for (size_t s = 0; s < kScoreCount; ++s) {
    CatalogScore sc;
    sc.id = "sc_" + std::to_string(s);
    const size_t n_notes =
        kNotesPerScore +
        (s == 0 ? (1000000 - kNotesPerScore * kScoreCount) : 0);
    sc.notes.reserve(n_notes);
    for (size_t n = 0; n < n_notes; ++n) {
      ScoreNote sn;
      sn.signature =
          (n == 0 && s < 128) ? 0xBEEFULL : (0x100000ULL + s * 10000ULL + n);
      sn.instrument = (n == 0 && s < 128) ? 0xAA00ULL : (0x200000ULL + s);
      sn.start_tick = static_cast<uint64_t>(n) * 16ULL;
      sn.end_tick = sn.start_tick + 12ULL;
      sn.pitch = static_cast<uint8_t>(48 + (n % 36));
      sn.match_rule = MatchRule::exact;
      sc.notes.push_back(sn);
    }
    scores.push_back(std::move(sc));
  }
  for (size_t i = 0; i < 4096; ++i) {
    CatalogPiece p;
    p.id = "p_" + std::to_string(i);
    p.score_id = "sc_" + std::to_string(i % kScoreCount);
    p.lane = (i < 128) ? LaneKind::main_music : LaneKind::effects;
    p.priority = static_cast<uint8_t>(i & 0xFF);
    pieces.push_back(std::move(p));

    CatalogSequence sq;
    sq.id = "seq_" + std::to_string(i);
    sq.piece_id = "p_" + std::to_string(i);
    sq.score_id = "sc_" + std::to_string(i % kScoreCount);
    sq.hd_asset_path = "assets/hd_" + std::to_string(i);
    sq.lane = (i < 128) ? LaneKind::main_music : LaneKind::effects;
    sequences.push_back(std::move(sq));
  }

  const auto t_cat0 = Clock::now();
  Catalog cat = Catalog::from_data("rnf3-max", 32, std::move(pieces),
                                   std::move(sequences), std::move(scores));
  RecognitionPipeline pipe(cat, 60, 1, 48000, 2);
  const auto t_cat1 = Clock::now();
  const size_t rss_after_cat = current_working_set_bytes();

  // 2. Per-frame recognition & tracking with 128 active candidates +
  // conditions.
  NoteEvent ev;
  ev.signature = 0xBEEFULL;
  ev.instrument = 0xAA00ULL;
  ev.pitch = 60;
  ev.initial_pitch = 60;
  ev.trusted = true;
  ConditionValues conds{{"boss", true}, {"phase2", false}, {"water", true}};

  std::vector<double> frame_ms;
  frame_ms.reserve(1000);
  for (uint32_t f = 0; f < 1000; ++f) {
    std::vector<NoteEvent> events;
    if (f % 16 == 0)
      events.push_back(ev);
    const auto t0 = Clock::now();
    const auto res =
        pipe.process_frame(f, static_cast<GameTick>(f) * 1ULL, events, conds);
    const auto t1 = Clock::now();
    (void)res.game_volume_factor;
    frame_ms.push_back(to_ms(t1 - t0));
  }
  const size_t rss_after_pipe = current_working_set_bytes();
  const Stats fs = compute_stats(frame_ms);

  // 3. AudioStateV2 capture & restore (32 HD voices + tracked entries).
  AudioStateV2 st;
  st.pack_content_identity = "rnf3-max";
  st.reconstructed_frame = 500;
  st.chip_settings.fm_trusted_mask = 0x3F;
  st.chip_settings.psg_trusted_mask = 0x0F;
  st.chip_settings.dac_trusted = 1;
  for (uint32_t i = 0; i < 32; ++i) {
    st.mixer_voices.push_back(
        {i + 1, "assets/hd_" + std::to_string(i), i * 1000ULL, 44100, 0});
  }
  for (uint32_t i = 0; i < 4; ++i) {
    st.tracked.push_back({"p_" + std::to_string(i),
                          true,
                          LaneKind::main_music,
                          500,
                          "",
                          std::nullopt,
                          kQ32One,
                          0,
                          {1, 2}});
  }
  std::vector<uint8_t> state_bytes;
  std::vector<double> cap_ms;
  std::vector<double> res_ms;
  cap_ms.reserve(1000);
  res_ms.reserve(1000);
  size_t state_size = 0;
  for (int i = 0; i < 1000; ++i) {
    const auto c0 = Clock::now();
    (void)serialize_audio_state_v2(st, state_bytes);
    const auto c1 = Clock::now();
    state_size = state_bytes.size();
    cap_ms.push_back(to_ms(c1 - c0));

    AudioStateV2 restored;
    const auto r0 = Clock::now();
    const auto rr = restore_audio_state_transactional(
        state_bytes.data(), state_bytes.size(), "rnf3-max", restored, nullptr,
        nullptr);
    const auto r1 = Clock::now();
    (void)rr;
    res_ms.push_back(to_ms(r1 - r0));
  }
  const Stats cs = compute_stats(cap_ms);
  const Stats rs = compute_stats(res_ms);

  // 4. 32 HD voices + 32 SF2 voices simultaneous mix per frame (735 samples
  // @ 44.1 kHz).
  HdMixer mixer;
  auto pcm = std::make_shared<std::vector<int16_t>>(44100 * 2, 500);
  for (uint64_t k = 1; k <= 32; ++k) {
    mixer.start(k, pcm, 0, 0, 0.25f, true, false, 0, 0);
  }
  std::vector<uint8_t> sf2_bytes;
  if (!sf2_path.empty()) {
    std::ifstream ifs(sf2_path, std::ios::binary | std::ios::ate);
    if (ifs) {
      const auto sz = ifs.tellg();
      if (sz > 0) {
        sf2_bytes.resize(static_cast<size_t>(sz));
        ifs.seekg(0, std::ios::beg);
        ifs.read(reinterpret_cast<char *>(sf2_bytes.data()), sz);
      }
    }
  }
  if (sf2_bytes.empty()) {
    sf2_bytes = build_minimal_sf2();
  }
  AytherSf2 *sf2 = ayther_sf2_new(sf2_bytes.data(), sf2_bytes.size(), 44100);
  if (sf2) {
    ayther_sf2_program(sf2, 0, 26);
    for (int v = 0; v < 32; ++v) {
      ayther_sf2_note_on(sf2, v % 16, 48 + (v % 24), 100);
    }
  }
  std::vector<int16_t> mix_buf(735 * 2, 0);
  std::vector<float> sf2_buf(735 * 2, 0.0f);
  std::vector<double> mix_sf2_ms;
  mix_sf2_ms.reserve(1000);
  for (uint64_t iter = 0; iter < 1000; ++iter) {
    const auto m0 = Clock::now();
    mixer.mix_into(mix_buf.data(), 735, iter * 735);
    if (sf2) {
      ayther_sf2_render(sf2, sf2_buf.data(), 735);
    }
    const auto m1 = Clock::now();
    mix_sf2_ms.push_back(to_ms(m1 - m0));
  }
  const bool sf2_ok = sf2 != nullptr;
  if (sf2) {
    ayther_sf2_free(sf2);
  }
  const Stats ms = compute_stats(mix_sf2_ms);

  std::printf("RNF3_CATALOG_PREP_MS=%.3f RSS_START_KIB=%zu RSS_CAT_KIB=%zu "
              "RSS_PIPE_KIB=%zu\n",
              to_ms(t_cat1 - t_cat0), rss_start / 1024, rss_after_cat / 1024,
              rss_after_pipe / 1024);
  std::printf("RNF3_PIPELINE_FRAME_MS p50=%.4f p95=%.4f p99=%.4f max=%.4f\n",
              fs.p50, fs.p95, fs.p99, fs.max);
  std::printf(
      "RNF3_AUDIO_STATE_BYTES=%zu CAPTURE_MS p95=%.4f p99=%.4f max=%.4f\n",
      state_size, cs.p95, cs.p99, cs.max);
  std::printf("RNF3_AUDIO_STATE_RESTORE_MS p95=%.4f p99=%.4f max=%.4f\n",
              rs.p95, rs.p99, rs.max);
  std::printf(
      "RNF3_MIX_32HD_32SF2_MS sf2_ok=%d p50=%.4f p95=%.4f p99=%.4f max=%.4f\n",
      sf2_ok ? 1 : 0, ms.p50, ms.p95, ms.p99, ms.max);
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  std::string core_path;
  std::string rom_path;
  std::string pack_path;
  std::string trust_path;
  std::vector<std::string> take_paths;

  bool rnf3_bench = false;
  std::string sf2_path;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--rnf3-bench") {
      rnf3_bench = true;
    } else if (arg == "--sf2" && i + 1 < argc) {
      sf2_path = argv[++i];
    } else if (arg == "--core" && i + 1 < argc) {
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

  if (rnf3_bench) {
    return run_rnf3_bench(sf2_path);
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
