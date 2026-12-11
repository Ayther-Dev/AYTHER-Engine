#include "accept_lib.hpp"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <map>
#include <string_view>
#include <tuple>
#include <unordered_map>

namespace ayther::tools::recognition_accept {
namespace {

using engine::AcceptanceReference;

bool in_ranges(
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> &ranges,
    std::uint32_t frame) {
  return std::ranges::any_of(ranges, [&](const auto &r) {
    return frame >= r.first && frame <= r.second;
  });
}

bool is_doubtful(const AcceptanceReference &ref, std::uint32_t frame) {
  return std::ranges::any_of(ref.doubtful, [&](const auto &d) {
    return frame >= d.first && frame <= d.last;
  });
}

/// The reason of the accepted entry covering (element, frame, kind), or null.
const std::string *accepted_reason(const AcceptanceReference &ref,
                                   std::uint64_t element, std::uint32_t frame,
                                   DiscrepancyKind kind) {
  for (const auto &a : ref.accepted) {
    if (a.element == element && a.kind == kind && frame >= a.first &&
        frame <= a.last) {
      return &a.reason;
    }
  }
  return nullptr;
}

/// One discrepancy in one frame, before the runs are merged.
struct FrameHit {
  DiscrepancyKind kind;
  std::uint64_t element;
  bool new_vs_v1;
  std::uint32_t frame;
};

std::string name_of(const AcceptanceReference &ref, std::uint64_t element) {
  for (const auto &e : ref.elements) {
    if (e.id == element) {
      return e.name;
    }
  }
  return {};
}

/// Groups per-frame hits into runs of consecutive frames with the same
/// element, kind, origin and acceptance; sorted, so the report is stable.
void merge_hits(const AcceptanceReference &ref, std::vector<FrameHit> hits,
                AcceptanceReport &report) {
  std::ranges::sort(hits, [](const FrameHit &a, const FrameHit &b) {
    return std::tuple(a.element, a.kind, a.new_vs_v1, a.frame) <
           std::tuple(b.element, b.kind, b.new_vs_v1, b.frame);
  });
  // Overlapping intervals give the same hit twice.
  const auto same = [](const FrameHit &a, const FrameHit &b) {
    return a.element == b.element && a.kind == b.kind &&
           a.new_vs_v1 == b.new_vs_v1 && a.frame == b.frame;
  };
  hits.erase(std::unique(hits.begin(), hits.end(), same), hits.end());
  Discrepancy run;
  const std::string *run_reason = nullptr;
  bool open_run = false;
  const auto flush = [&] {
    if (!open_run) {
      return;
    }
    if (run_reason) {
      run.accepted_reason = *run_reason;
      report.accepted.push_back(run);
    } else {
      report.open.push_back(run);
    }
    open_run = false;
  };
  for (const FrameHit &h : hits) {
    const std::string *reason =
        accepted_reason(ref, h.element, h.frame, h.kind);
    const bool continues = open_run && run.element == h.element &&
                           run.kind == h.kind && run.new_vs_v1 == h.new_vs_v1 &&
                           run.last + 1 == h.frame && reason == run_reason;
    if (continues) {
      run.last = h.frame;
      continue;
    }
    flush();
    run = Discrepancy{h.kind,  h.element, name_of(ref, h.element),
                      h.frame, h.frame,   h.new_vs_v1,
                      {}};
    run_reason = reason;
    open_run = true;
  }
  flush();
  const auto order = [](const Discrepancy &a, const Discrepancy &b) {
    return std::tuple(a.first, a.element, a.kind, a.new_vs_v1) <
           std::tuple(b.first, b.element, b.kind, b.new_vs_v1);
  };
  std::ranges::sort(report.open, order);
  std::ranges::sort(report.accepted, order);
}

using FrameMap = std::map<std::uint32_t, const std::vector<std::uint64_t> *>;

FrameMap index_frames(std::span<const FrameElements> frames) {
  FrameMap map;
  for (const FrameElements &f : frames) {
    map[f.frame] = &f.elements;
  }
  return map;
}

bool recognized(const FrameMap &map, std::uint32_t frame,
                std::uint64_t element) {
  const auto it = map.find(frame);
  return it != map.end() &&
         std::ranges::find(*it->second, element) != it->second->end();
}

} // namespace

AcceptanceReport compare_with_reference(const AcceptanceReference &reference,
                                        std::span<const FrameElements> frames) {
  AcceptanceReport report;
  report.take_id = reference.take_id;
  report.take = reference.take;
  const FrameMap map = index_frames(frames);
  for (const auto &[frame, elements] : map) {
    (void)elements;
    if (is_doubtful(reference, frame)) {
      ++report.frames_doubtful;
    } else {
      ++report.frames_compared;
    }
  }

  std::vector<FrameHit> hits;
  for (const auto &e : reference.elements) {
    // Missing: inside an interval, not doubtful, not recognized.
    for (const auto &[first, last] : e.intervals) {
      for (std::uint64_t f = first; f <= last; ++f) {
        const auto frame = static_cast<std::uint32_t>(f);
        if (!is_doubtful(reference, frame) && !recognized(map, frame, e.id)) {
          hits.push_back({DiscrepancyKind::missing, e.id, false, frame});
        }
      }
    }
    // Extra: recognized outside its intervals, not doubtful.
    for (const auto &[frame, elements] : map) {
      if (!in_ranges(e.intervals, frame) && !is_doubtful(reference, frame) &&
          std::ranges::find(*elements, e.id) != elements->end()) {
        hits.push_back({DiscrepancyKind::extra, e.id, false, frame});
      }
    }
  }
  merge_hits(reference, std::move(hits), report);
  return report;
}

void add_new_extras_v2_vs_v1(const AcceptanceReference &reference,
                             std::span<const FrameElements> v1,
                             std::span<const FrameElements> v2,
                             AcceptanceReport &report) {
  const FrameMap v1_map = index_frames(v1);
  std::unordered_map<std::uint64_t, const engine::AcceptanceElement *> corpus;
  for (const auto &e : reference.elements) {
    corpus.emplace(e.id, &e);
  }
  std::vector<FrameHit> hits;
  for (const FrameElements &f : v2) {
    if (is_doubtful(reference, f.frame)) {
      continue;
    }
    for (const std::uint64_t element : f.elements) {
      if (recognized(v1_map, f.frame, element)) {
        continue;
      }
      if (const auto it = corpus.find(element);
          it != corpus.end() && in_ranges(it->second->intervals, f.frame)) {
        continue; // the reference marks it visible there
      }
      hits.push_back({DiscrepancyKind::extra, element, true, f.frame});
    }
  }
  // Merge into the report, keeping its order rule.
  AcceptanceReport extra;
  merge_hits(reference, std::move(hits), extra);
  report.open.insert(report.open.end(), extra.open.begin(), extra.open.end());
  report.accepted.insert(report.accepted.end(), extra.accepted.begin(),
                         extra.accepted.end());
  const auto order = [](const Discrepancy &a, const Discrepancy &b) {
    return std::tuple(a.first, a.element, a.kind, a.new_vs_v1) <
           std::tuple(b.first, b.element, b.kind, b.new_vs_v1);
  };
  std::ranges::sort(report.open, order);
  std::ranges::sort(report.accepted, order);
}

namespace {

std::string describe(const Discrepancy &d) {
  char buf[160];
  std::string frames = std::to_string(d.first);
  if (d.last != d.first) {
    frames += "-" + std::to_string(d.last);
  }
  std::snprintf(buf, sizeof(buf), "%s%s 0x%016" PRIx64,
                d.kind == DiscrepancyKind::missing ? "missing" : "extra",
                d.new_vs_v1 ? " (new vs v1)" : "", d.element);
  std::string line = buf;
  if (!d.name.empty()) {
    line += " " + d.name;
  }
  line += " @" + frames;
  return line;
}

} // namespace

std::string format_report(const AcceptanceReport &report) {
  std::string out;
  out += "# Recognition acceptance\n\n";
  out += "take: " + report.take_id;
  if (!report.take.empty()) {
    out += " (" + report.take + ")";
  }
  out += "\nframes compared: " + std::to_string(report.frames_compared) +
         "\nframes doubtful: " + std::to_string(report.frames_doubtful) + "\n";
  out += "\nopen discrepancies: " + std::to_string(report.open.size()) + "\n";
  for (const Discrepancy &d : report.open) {
    out += "- " + describe(d) + "\n";
  }
  out += "\naccepted discrepancies: " + std::to_string(report.accepted.size()) +
         "\n";
  for (const Discrepancy &d : report.accepted) {
    out += "- " + describe(d) + " -- " + d.accepted_reason + "\n";
  }
  out += std::string("\nresult: ") + (report.passed() ? "PASS" : "FAIL") + "\n";
  return out;
}

std::string usage_text() {
  return "Usage: recognition_accept --reference <ref.toml> (--obs <file.ayob> "
         "|\n"
         "         --rom <rom> --take <take.arp> --pack <pack.ay>) [options]\n"
         "\n"
         "Compares the recognition of every frame of a take with its "
         "acceptance\n"
         "reference (spec 014, RF-19). Exit code 0 when no discrepancy is "
         "left\n"
         "unaccepted, 1 when one is, 2 on a usage error and 3 on an input "
         "error.\n"
         "\n"
         "  --reference <path>       Acceptance reference (format 1)\n"
         "  --obs <path>             Recorded observation with its "
         "recognition\n"
         "  --rom <path>             ROM, to replay the take with Tessera\n"
         "  --take <path>            Recorded .arp take\n"
         "  --pack <path>            .ay pack to recognize with\n"
         "  --trust-registry <path>  Trust registry for signed packs\n"
         "  --v1-obs <path>          v1 recorded observation: also list v2 "
         "extras\n"
         "  --v1-pack <path>         v1 pack replayed on the same take: same\n"
         "  --out <path>             Write the report here (default: stdout)\n"
         "  -h, --help               Print this help\n";
}

ParseResult parse_accept_args(int argc, const char *const *argv) {
  ParseResult r;
  const std::pair<std::string_view, std::string AcceptArgs::*> options[] = {
      {"--reference", &AcceptArgs::reference_path},
      {"--obs", &AcceptArgs::obs_path},
      {"--rom", &AcceptArgs::rom_path},
      {"--take", &AcceptArgs::take_path},
      {"--pack", &AcceptArgs::pack_path},
      {"--trust-registry", &AcceptArgs::trust_registry},
      {"--v1-obs", &AcceptArgs::v1_obs_path},
      {"--v1-pack", &AcceptArgs::v1_pack_path},
      {"--out", &AcceptArgs::out_path},
  };
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "-h" || arg == "--help") {
      r.outcome = ParseOutcome::Help;
      r.message = usage_text();
      return r;
    }
    const auto opt = std::ranges::find(
        options, arg,
        &std::pair<std::string_view, std::string AcceptArgs::*>::first);
    if (opt == std::end(options)) {
      r.message = "unknown argument: " + std::string(arg);
      return r;
    }
    if (i + 1 >= argc) {
      r.message = std::string(arg) + " needs a value";
      return r;
    }
    r.args.*(opt->second) = argv[++i];
  }
  const AcceptArgs &a = r.args;
  const bool live =
      !a.rom_path.empty() || !a.take_path.empty() || !a.pack_path.empty();
  if (a.reference_path.empty()) {
    r.message = "--reference is required";
  } else if (a.obs_path.empty() == !live) {
    r.message = "give either --obs or --rom, --take and --pack";
  } else if (live && (a.rom_path.empty() || a.take_path.empty() ||
                      a.pack_path.empty())) {
    r.message = "--rom, --take and --pack go together";
  } else if (!a.v1_obs_path.empty() && live) {
    r.message = "--v1-obs goes with --obs; use --v1-pack with a take";
  } else if (!a.v1_pack_path.empty() && !live) {
    r.message = "--v1-pack goes with --rom, --take and --pack; use --v1-obs";
  } else {
    r.outcome = ParseOutcome::Ok;
  }
  return r;
}

} // namespace ayther::tools::recognition_accept
