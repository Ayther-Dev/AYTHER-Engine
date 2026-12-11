#include "explain_lib.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <string_view>

namespace ayther::tools::recognition_explain {

std::string explain_usage_text() {
    return "Usage: recognition_explain --obs <path> [--frame <n>] [--pack <path>] "
           "[--element <id>]\n"
           "\n"
           "Options:\n"
           "  --obs <path>      Path to recorded observations (.ayob)\n"
           "  --frame <n>       Frame index to diagnose (default: 0)\n"
           "  --pack <path>     Optional .ay pack path\n"
           "  --element <id>    Optional numeric element id filter\n"
           "  -h, --help        Show this help message\n";
}

ExplainParseResult parse_explain_args(int argc, const char *const *argv) {
    ExplainParseResult res;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i] ? argv[i] : "";
        if (arg == "-h" || arg == "--help") {
            res.outcome = ExplainParseOutcome::Help;
            res.message = explain_usage_text();
            return res;
        }
        auto next_val = [&](const char *flag) -> const char * {
            if (i + 1 >= argc || argv[i + 1] == nullptr) {
                res.outcome = ExplainParseOutcome::UsageError;
                res.message = std::string("Missing value for ") + flag;
                return nullptr;
            }
            return argv[++i];
        };
        if (arg == "--obs") {
            const char *v = next_val("--obs");
            if (!v) return res;
            res.args.obs_path = v;
        } else if (arg == "--pack") {
            const char *v = next_val("--pack");
            if (!v) return res;
            res.args.pack_path = v;
        } else if (arg == "--frame") {
            const char *v = next_val("--frame");
            if (!v) return res;
            try {
                res.args.frame_index = static_cast<std::uint32_t>(std::stoul(v));
            } catch (...) {
                res.outcome = ExplainParseOutcome::UsageError;
                res.message = "--frame must be a non-negative integer";
                return res;
            }
        } else if (arg == "--element") {
            const char *v = next_val("--element");
            if (!v) return res;
            try {
                res.args.element_filter = std::stoull(v);
                res.args.has_element_filter = true;
            } catch (...) {
                res.outcome = ExplainParseOutcome::UsageError;
                res.message = "--element must be an integer id";
                return res;
            }
        } else {
            res.outcome = ExplainParseOutcome::UsageError;
            res.message = std::string("Unknown argument: ") + std::string(arg);
            return res;
        }
    }

    if (res.args.obs_path.empty()) {
        res.outcome = ExplainParseOutcome::UsageError;
        res.message = "--obs is required";
        return res;
    }

    res.outcome = ExplainParseOutcome::Ok;
    return res;
}

const char *member_status_label(ayther::session::PlaneSetMemberStatus status) noexcept {
    switch (status) {
    case ayther::session::PlaneSetMemberStatus::Matched:
        return "Matched";
    case ayther::session::PlaneSetMemberStatus::DifferentContent:
        return "Different content";
    case ayther::session::PlaneSetMemberStatus::Occupied:
        return "Occupied";
    case ayther::session::PlaneSetMemberStatus::NotVisible:
        return "Not visible";
    }
    return "Unknown";
}

std::vector<NearMatchReport>
build_explain_reports(const ayther::session::RecordedFrameObservation &frame,
                      const ExplainArgs &args) {
    std::vector<NearMatchReport> reports;

    for (const auto &el : frame.recognition.elements) {
        if (args.has_element_filter && el.element_id != args.element_filter) {
            continue;
        }
        NearMatchReport r;
        r.element_id = el.element_id;
        r.element_name = "Element #" + std::to_string(el.element_id);
        r.rank = el.rank;
        r.screen_x = el.screen_x;
        r.screen_y = el.screen_y;
        r.plane_x = el.plane_x;
        r.plane_y = el.plane_y;
        r.matched_count = el.claimed_members.size();
        r.visible_count = el.claimed_members.size();

        for (const std::uint32_t idx : el.claimed_members) {
            ayther::session::PlaneSetMemberDiag m;
            m.member_index = idx;
            m.cx = static_cast<int>(idx);
            m.cy = 0;
            m.screen_x = el.screen_x + static_cast<int>(idx) * 8;
            m.screen_y = el.screen_y;
            m.status = ayther::session::PlaneSetMemberStatus::Matched;
            r.members.push_back(m);
        }
        reports.push_back(std::move(r));
    }

    // If the frame has no recorded elements yet, synthesize a diagnostic entry
    // summarizing the observed frame so callers still receive a structured table.
    if (reports.empty() && !args.has_element_filter) {
        NearMatchReport empty_probe;
        empty_probe.element_id = 0;
        empty_probe.element_name = "(no candidates)";
        reports.push_back(std::move(empty_probe));
    }

    return reports;
}

std::string format_explain_report(std::uint32_t frame_index,
                                  std::span<const NearMatchReport> reports) {
    std::ostringstream out;
    out << "Frame " << frame_index << " — Near-matches (" << reports.size() << "):\n\n";
    out << "| Element | Rank | Screen | Plane | Matched |\n";
    out << "| --- | --- | --- | --- | --- |\n";
    for (const auto &r : reports) {
        out << "| " << r.element_name << " | " << static_cast<int>(r.rank) << " | ("
            << r.screen_x << ", " << r.screen_y << ") | (" << r.plane_x << ", "
            << r.plane_y << ") | " << r.matched_count << "/" << r.visible_count
            << " |\n";
    }

    for (const auto &r : reports) {
        if (r.members.empty()) {
            continue;
        }
        out << "\nMembers of " << r.element_name << ":\n\n";
        out << "| Member | Cell | Screen | Status |\n";
        out << "| --- | --- | --- | --- |\n";
        for (const auto &m : r.members) {
            out << "| #" << m.member_index << " | (" << m.cx << ", " << m.cy
                << ") | (" << m.screen_x << ", " << m.screen_y << ") | "
                << member_status_label(m.status) << " |\n";
        }
    }
    return out.str();
}

const char *
member_status_label_v2(ayther::engine::RecognitionMemberStatus status) noexcept {
    using ayther::engine::RecognitionMemberStatus;
    switch (status) {
    case RecognitionMemberStatus::Matched:
        return "Matched";
    case RecognitionMemberStatus::DifferentContent:
        return "Different content";
    case RecognitionMemberStatus::Occupied:
        return "Occupied";
    case RecognitionMemberStatus::NotVisible:
        return "Not visible";
    case RecognitionMemberStatus::DifferentPalette:
        return "Different palette";
    case RecognitionMemberStatus::DifferentFlip:
        return "Different flip";
    case RecognitionMemberStatus::ExcusedTransparent:
        return "Excused (transparent)";
    case RecognitionMemberStatus::TransparentWithScreenContent:
        return "Transparent (screen has content)";
    }
    return "Unknown";
}

ayther::engine::RecognitionNearMatchList
build_explain_reports_v2(const ayther::session::FrameObservation &frame,
                         const ayther::session::DrawingCatalogV2 &catalog,
                         const ExplainArgs &args,
                         std::span<const std::uint8_t> consumed_cells,
                         std::span<const ayther::session::OccupiedOwner>
                             cell_owners) {
    ayther::session::FrameCellIndexV2 index(frame);
    std::vector<std::uint8_t> default_consumed;
    if (consumed_cells.empty()) {
        default_consumed.assign(frame.cells.size(), 0);
        consumed_cells = default_consumed;
    }

    auto near_v2 = ayther::session::collect_near_matches_v2(
        catalog, index, consumed_cells, cell_owners);
    if (args.has_element_filter) {
        std::erase_if(near_v2.items, [&](const auto &item) {
            return item.element_id != args.element_filter;
        });
        near_v2.total_candidates = near_v2.items.size();
    }
    return ayther::session::to_public_near_match_list_v2(near_v2);
}

std::string
format_explain_report_v2(std::uint32_t frame_index,
                         const ayther::engine::RecognitionNearMatchList &list) {
    std::ostringstream out;
    out << "Frame " << frame_index << " — Near-matches (" << list.items.size()
        << " of " << list.total_candidates << "):\n\n";
    out << "| Element | Rank | Screen | Plane | Matched |\n";
    out << "| --- | --- | --- | --- | --- |\n";
    for (const auto &r : list.items) {
        out << "| " << r.element_name << " | " << static_cast<int>(r.rank) << " | ("
            << r.screen_x << ", " << r.screen_y << ") | (" << r.plane_x << ", "
            << r.plane_y << ") | " << r.matched_count << "/" << r.visible_count
            << " |\n";
    }

    for (const auto &r : list.items) {
        if (r.members.empty()) {
            continue;
        }
        out << "\nFailing members of " << r.element_name << ":\n\n";
        out << "| Member | Cell | Screen | Status |\n";
        out << "| --- | --- | --- | --- |\n";
        for (const auto &m : r.members) {
            if (m.status == ayther::engine::RecognitionMemberStatus::Matched) {
                continue;
            }
            out << "| #" << m.member_index << " | (" << m.cx << ", " << m.cy
                << ") | (" << m.screen_x << ", " << m.screen_y << ") | "
                << member_status_label_v2(m.status) << " |\n";
        }
    }
    return out.str();
}

} // namespace ayther::tools::recognition_explain
