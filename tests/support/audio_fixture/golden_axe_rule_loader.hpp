#pragma once

#include <ayther/audio_seq_anchor.h>

#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace ayther::test::audio_fixture {

struct GoldenAxeEvent {
  uint64_t signature = 0;
  uint32_t start_frame = 0;
  uint32_t end_frame = 0;
};

struct GoldenAxeExpectation {
  uint64_t seq_key = 0;
  std::vector<uint32_t> anchors;
};

struct GoldenAxeRuleCase {
  std::string name;
  std::vector<ayther::SeqAnchorSub> subs;
  std::vector<GoldenAxeEvent> events;
  std::vector<GoldenAxeExpectation> expectations;
};

inline std::vector<uint64_t> parse_hex_list(const std::string &csv) {
  std::vector<uint64_t> out;
  std::stringstream ss(csv);
  std::string item;
  while (std::getline(ss, item, ',')) {
    if (!item.empty()) {
      out.push_back(std::stoull(item, nullptr, 0));
    }
  }
  return out;
}

inline std::vector<uint32_t> parse_u32_list(const std::string &csv) {
  std::vector<uint32_t> out;
  if (csv == "-") {
    return out;
  }
  std::stringstream ss(csv);
  std::string item;
  while (std::getline(ss, item, ',')) {
    if (!item.empty()) {
      out.push_back(static_cast<uint32_t>(std::stoul(item)));
    }
  }
  return out;
}

inline std::vector<GoldenAxeRuleCase>
load_golden_axe_rule_cases(const std::string &path) {
  std::ifstream ifs(path);
  std::vector<GoldenAxeRuleCase> cases;
  std::string line;
  while (std::getline(ifs, line)) {
    if (line.empty() || line[0] == '#') {
      continue;
    }
    if (line.rfind("[case ", 0) == 0 && line.back() == ']') {
      GoldenAxeRuleCase c;
      c.name = line.substr(6, line.size() - 7);
      cases.push_back(std::move(c));
      continue;
    }
    if (cases.empty()) {
      continue;
    }
    auto &cur = cases.back();
    std::istringstream iss(line);
    std::string tag;
    iss >> tag;
    if (tag == "seq") {
      ayther::SeqAnchorSub sub;
      int looping = 0;
      int enabled = 1;
      std::string members_csv;
      std::string head_csv;
      iss >> sub.key >> std::hex >> sub.trigger_signature >> std::dec >>
          sub.duration_frames >> sub.span_frames >> looping >> enabled >>
          members_csv;
      sub.looping = (looping != 0);
      sub.enabled = (enabled != 0);
      sub.exclusive = true;
      for (const uint64_t sig : parse_hex_list(members_csv)) {
        sub.signatures.push_back(sig);
      }
      if (iss >> head_csv) {
        for (const uint64_t sig : parse_hex_list(head_csv)) {
          sub.head.push_back(sig);
        }
      }
      cur.subs.push_back(std::move(sub));
    } else if (tag == "ev") {
      GoldenAxeEvent ev;
      iss >> std::hex >> ev.signature >> std::dec >> ev.start_frame >>
          ev.end_frame;
      cur.events.push_back(ev);
    } else if (tag == "expect") {
      GoldenAxeExpectation exp;
      std::string anchors_csv;
      iss >> exp.seq_key >> anchors_csv;
      exp.anchors = parse_u32_list(anchors_csv);
      cur.expectations.push_back(std::move(exp));
    }
  }
  return cases;
}

inline bool verify_golden_axe_rule_cases(const std::string &path,
                                         const bool with_voice_state) {
  const auto cases = load_golden_axe_rule_cases(path);
  if (cases.empty()) {
    std::fprintf(stderr, "FAIL: no cases loaded from %s\n", path.c_str());
    return false;
  }
  int failures = 0;
  for (const auto &c : cases) {
    std::unordered_map<uint64_t, std::vector<uint32_t>> actual;
    if (with_voice_state) {
      const auto decided = ayther::seq_anchor_table_decided_with_ends(
          c.events.size(), [&](size_t i) { return c.events[i].signature; },
          [&](size_t i) { return c.events[i].start_frame; },
          [&](size_t i) { return c.events[i].end_frame; }, c.subs,
          [](const ayther::SeqAnchorFrameView &) noexcept {},
          [](const ayther::SeqAnchorCandidateView &) noexcept {},
          [](const ayther::SeqAnchorDecisionView &) noexcept {},
          [](const ayther::SeqAnchorResolutionView &) noexcept {});
      for (const auto &[k, pairs] : decided) {
        auto &vec = actual[k];
        for (const auto &[anchor, end] : pairs) {
          (void)end;
          vec.push_back(anchor);
        }
      }
    } else {
      actual = ayther::seq_anchor_table(
          c.events.size(), [&](size_t i) { return c.events[i].signature; },
          [&](size_t i) { return c.events[i].start_frame; }, c.subs);
    }

    for (const auto &exp : c.expectations) {
      const auto it = actual.find(exp.seq_key);
      const std::vector<uint32_t> got =
          it != actual.end() ? it->second : std::vector<uint32_t>{};
      if (got != exp.anchors) {
        std::fprintf(
            stderr, "FAIL [%s] seq %llu: mismatch (got %zu, expected %zu)\n",
            c.name.c_str(), static_cast<unsigned long long>(exp.seq_key),
            got.size(), exp.anchors.size());
        ++failures;
      }
    }
  }
  return failures == 0;
}

} // namespace ayther::test::audio_fixture
