#include "explain_lib.hpp"

#include <cstdio>

int main(int argc, char **argv) {
    using namespace ayther::tools::recognition_explain;

    const ExplainParseResult parsed = parse_explain_args(argc, argv);
    if (parsed.outcome == ExplainParseOutcome::Help) {
        std::printf("%s", parsed.message.c_str());
        return 0;
    }
    if (parsed.outcome == ExplainParseOutcome::UsageError) {
        std::fprintf(stderr, "Error: %s\n\n%s", parsed.message.c_str(),
                     explain_usage_text().c_str());
        return 2;
    }

    ayther::session::RecordedObservationFile file;
    const auto read_res =
        ayther::session::read_recorded_observations(parsed.args.obs_path, file);
    if (!read_res.ok) {
        std::fprintf(stderr, "Failed to read recorded observations: %s\n",
                     read_res.error.c_str());
        return 1;
    }

    const ayther::session::RecordedFrameObservation *target_frame = nullptr;
    for (const auto &frame : file.frames) {
        if (frame.frame_index == parsed.args.frame_index) {
            target_frame = &frame;
            break;
        }
    }
    if (!target_frame) {
        std::fprintf(stderr, "Frame %u not found in %s\n",
                     parsed.args.frame_index, parsed.args.obs_path.c_str());
        return 1;
    }

    const auto reports = build_explain_reports(*target_frame, parsed.args);
    const std::string output = format_explain_report(parsed.args.frame_index, reports);
    std::printf("%s", output.c_str());
    return 0;
}
