#pragma once

#include "engine/recognition_diag.hpp"
#include "session/plane_set_match.h"
#include "session/plane_set_match_v2.h"
#include "session/recorded_observation.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace ayther::tools::recognition_explain {

struct ExplainArgs {
    std::string obs_path;
    std::string pack_path;
    std::uint32_t frame_index = 0;
    std::uint64_t element_filter = 0;
    bool has_element_filter = false;
};

enum class ExplainParseOutcome {
    Ok,
    Help,
    UsageError,
};

struct ExplainParseResult {
    ExplainParseOutcome outcome = ExplainParseOutcome::UsageError;
    ExplainArgs args;
    std::string message;
};

[[nodiscard]] std::string explain_usage_text();
[[nodiscard]] ExplainParseResult parse_explain_args(int argc, const char *const *argv);

struct NearMatchReport {
    std::uint64_t element_id = 0;
    std::string element_name;
    std::uint8_t rank = 2;
    int screen_x = 0;
    int screen_y = 0;
    int plane_x = 0;
    int plane_y = 0;
    std::size_t matched_count = 0;
    std::size_t visible_count = 0;
    std::vector<ayther::session::PlaneSetMemberDiag> members;
};

[[nodiscard]] const char *member_status_label(
    ayther::session::PlaneSetMemberStatus status) noexcept;

[[nodiscard]] std::vector<NearMatchReport>
build_explain_reports(const ayther::session::RecordedFrameObservation &frame,
                      const ExplainArgs &args);

[[nodiscard]] std::string
format_explain_report(std::uint32_t frame_index,
                      std::span<const NearMatchReport> reports);

[[nodiscard]] const char *
member_status_label_v2(ayther::engine::RecognitionMemberStatus status) noexcept;

[[nodiscard]] ayther::engine::RecognitionNearMatchList
build_explain_reports_v2(const ayther::session::FrameObservation &frame,
                         const ayther::session::DrawingCatalogV2 &catalog,
                         const ExplainArgs &args,
                         std::span<const std::uint8_t> consumed_cells = {},
                         std::span<const ayther::session::OccupiedOwner>
                             cell_owners = {});

[[nodiscard]] std::string
format_explain_report_v2(std::uint32_t frame_index,
                         const ayther::engine::RecognitionNearMatchList &list);

} // namespace ayther::tools::recognition_explain
