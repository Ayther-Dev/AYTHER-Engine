#include "session/recorded_observation.h"

#include <cstdio>
#include <filesystem>

int main(int argc, char **argv) {
    if (argc != 2 || argv[1] == nullptr) {
        std::fprintf(stderr, "Usage: generate_synthetic_obs <output_path>\n");
        return 2;
    }

    const std::filesystem::path out_path(argv[1]);
    std::error_code ec;
    if (out_path.has_parent_path()) {
        std::filesystem::create_directories(out_path.parent_path(), ec);
    }

    const auto sample = ayther::session::make_synthetic_recorded_observation_sample();
    const auto res = ayther::session::write_recorded_observations(out_path.string(), sample);
    if (!res.ok) {
        std::fprintf(stderr, "Failed to write synthetic observation sample: %s\n",
                     res.error.c_str());
        return 1;
    }
    return 0;
}
