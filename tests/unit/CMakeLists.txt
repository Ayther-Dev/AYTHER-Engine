# ---------------------------------------------------------------------------
# Pure logic and header-only components. No SDL device, no filesystem, no
# emulator core: every input is constructed in the test itself.
# ---------------------------------------------------------------------------

foreach(_source IN ITEMS
        animation_phase_test.cpp
        audio_baseline_p1_test.cpp
        audio_bus_balance_test.cpp
        audio_fixture_chip_writes_test.cpp
        audio_fixture_determinism_test.cpp
        audio_fixture_pack_builder_test.cpp
        audio_fixture_rnf3_build_test.cpp
        audio_fixture_smoke_test.cpp
        audio_pack_ffi_test.cpp
        audio_pack_builder_test.cpp
        audio_recognition_catalog_test.cpp
        audio_stream_v2_ffi_test.cpp
        audio_recognition_adapter_test.cpp
        audio_decision_player_test.cpp
        audio_span_render_test.cpp
        sound_track_test.cpp
        audio_write_cycle_contract_test.cpp
        band_carry_test.cpp
        bg_capture_window_test.cpp
        capabilities_test.cpp
        audio_fade_test.cpp
        audio_match_rule_test.cpp
        audio_playback_policy_test.cpp
        audio_sequence_lifetime_test.cpp
        cram_palette_test.cpp
        core_path_test.cpp
        decode_limits_test.cpp
        element_record_test.cpp
        element_scene_test.cpp
        emulation_generation_test.cpp
        failure_escalation_test.cpp
        frame_composability_test.cpp
        frame_obs_fixture_test.cpp
        frame_observation_planes_test.cpp
        frame_observation_sprites_test.cpp
        frame_view_digest_test.cpp
        identity_contract_kat_test.cpp
        log_test.cpp
        loop_region_test.cpp
        music_sequence_model_test.cpp
        output_profile_test.cpp
        pack_api_test.cpp
        pack_runtime_test.cpp
        pano_bands_test.cpp
        panorama_cover_test.cpp
        parallax_bands_test.cpp
        parsed_sprite_join_test.cpp
        plane_set_match_test.cpp
        plane_set_match_v2_test.cpp
        drawing_pair_match_v2_test.cpp
        plane_set_match_diag_test.cpp
        plane_set_order_test.cpp
        plane_bands_test.cpp
        raster_bands_test.cpp
        recognition_bench_test.cpp
        recognition_accept_test.cpp
        recognition_perf_synthetic_test.cpp
        recognition_diag_v2_test.cpp
        recognition_resolution_v2_test.cpp
        pack_v2_fields_test.cpp
        recorded_observation_test.cpp
        plane_set_split_test.cpp
        plane_sub_join_test.cpp
        pose_anchor_order_test.cpp
        pose_depth_test.cpp
        recording_controller_test.cpp
        reference_compositor_test.cpp
        rewind_buffer_test.cpp
        render_image_view_test.cpp
        render_observation_builder_test.cpp
        render_probe_json_test.cpp
        render_probe_o1_test.cpp
        render_probe_missing_test.cpp
        render_probe_o2_test.cpp
        render_probe_o3_test.cpp
        runtime_options_test.cpp
        sprite_line_limits_test.cpp
        texture_residency_test.cpp
        vdp_sprite_order_test.cpp
        visual_state_codec_test.cpp
        widescreen_test.cpp)
    ayther_add_native_test("${_source}" unit)
endforeach()

target_link_libraries(ayther_audio_fixture_smoke_test PRIVATE
    ayther_audio_fixture)

target_link_libraries(ayther_audio_fixture_determinism_test PRIVATE
    ayther_audio_fixture)

target_link_libraries(ayther_audio_fixture_chip_writes_test PRIVATE
    ayther_audio_fixture)

target_link_libraries(ayther_audio_fixture_pack_builder_test PRIVATE
    ayther_audio_fixture)

target_link_libraries(ayther_audio_baseline_p1_test PRIVATE
    ayther_audio_fixture)

add_dependencies(ayther_audio_fixture_rnf3_build_test
    ayther_generate_rnf3_fixtures)
target_compile_definitions(ayther_audio_fixture_rnf3_build_test PRIVATE
    AYTHER_RNF3_FIXTURE_DIR="${AYTHER_RNF3_FIXTURE_DIR}")

add_dependencies(ayther_audio_pack_ffi_test
    ayther_generate_rnf3_fixtures)
target_compile_definitions(ayther_audio_pack_ffi_test PRIVATE
    AYTHER_RNF3_FIXTURE_DIR="${AYTHER_RNF3_FIXTURE_DIR}")

target_compile_definitions(ayther_audio_write_cycle_contract_test PRIVATE
    AYTHER_TEST_CORE_PATH="$<TARGET_FILE:ayther_test_core>")
add_dependencies(ayther_audio_write_cycle_contract_test ayther_test_core)

target_link_libraries(ayther_audio_stream_v2_ffi_test PRIVATE
    ayther_audio_fixture)

# Spec 015 AL-0.04: the session's audio adapter against the model.
target_link_libraries(ayther_audio_recognition_adapter_test PRIVATE
    ayther_audio_fixture audio_recognition)

# Spec 015 AL-0.05: what the session plays for each decision of the model.
target_link_libraries(ayther_audio_decision_player_test PRIVATE
    audio_recognition)

add_dependencies(ayther_audio_recognition_catalog_test
    ayther_generate_rnf3_fixtures)
target_compile_definitions(ayther_audio_recognition_catalog_test PRIVATE
    AYTHER_RNF3_FIXTURE_DIR="${AYTHER_RNF3_FIXTURE_DIR}")

# T-2.01: pure domain target compiles without Ayther::engine, session, mixer, or files.
add_executable(ayther_audio_recognition_domain_types_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_domain_types_test.cpp")
target_link_libraries(ayther_audio_recognition_domain_types_test PRIVATE
    audio_recognition)
target_compile_features(ayther_audio_recognition_domain_types_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_domain_types_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_domain_types_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_domain_types_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_domain_types_test
    COMMAND ayther_audio_recognition_domain_types_test)
set_tests_properties(ayther.unit.audio_recognition_domain_types_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_filter_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_filter_test.cpp")
target_link_libraries(ayther_audio_recognition_filter_test PRIVATE
    audio_recognition)
target_compile_features(ayther_audio_recognition_filter_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_filter_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_filter_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_filter_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_filter_test
    COMMAND ayther_audio_recognition_filter_test)
set_tests_properties(ayther.unit.audio_recognition_filter_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_trace_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_trace_test.cpp")
target_link_libraries(ayther_audio_recognition_trace_test PRIVATE
    audio_recognition)
target_compile_features(ayther_audio_recognition_trace_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_trace_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_trace_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_trace_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_trace_test
    COMMAND ayther_audio_recognition_trace_test)
set_tests_properties(ayther.unit.audio_recognition_trace_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_opening_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_opening_test.cpp")
target_link_libraries(ayther_audio_recognition_opening_test PRIVATE
    audio_recognition)
target_compile_features(ayther_audio_recognition_opening_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_opening_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_opening_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_opening_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_opening_test
    COMMAND ayther_audio_recognition_opening_test)
set_tests_properties(ayther.unit.audio_recognition_opening_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_order_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_order_test.cpp")
target_link_libraries(ayther_audio_recognition_order_test PRIVATE
    audio_recognition)
target_compile_features(ayther_audio_recognition_order_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_order_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_order_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_order_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_order_test
    COMMAND ayther_audio_recognition_order_test)
set_tests_properties(ayther.unit.audio_recognition_order_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_window_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_window_test.cpp")
target_link_libraries(ayther_audio_recognition_window_test PRIVATE
    audio_recognition)
target_compile_features(ayther_audio_recognition_window_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_window_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_window_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_window_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_window_test
    COMMAND ayther_audio_recognition_window_test)
set_tests_properties(ayther.unit.audio_recognition_window_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_lanes_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_lanes_test.cpp")
target_link_libraries(ayther_audio_recognition_lanes_test PRIVATE
    audio_recognition)
target_compile_features(ayther_audio_recognition_lanes_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_lanes_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_lanes_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_lanes_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_lanes_test
    COMMAND ayther_audio_recognition_lanes_test)
set_tests_properties(ayther.unit.audio_recognition_lanes_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_tracker_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_tracker_test.cpp")
target_link_libraries(ayther_audio_recognition_tracker_test PRIVATE
    audio_recognition)
target_compile_features(ayther_audio_recognition_tracker_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_tracker_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_tracker_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_tracker_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_tracker_test
    COMMAND ayther_audio_recognition_tracker_test)
set_tests_properties(ayther.unit.audio_recognition_tracker_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_late_entry_memory_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_late_entry_memory_test.cpp")
target_link_libraries(ayther_audio_recognition_late_entry_memory_test PRIVATE
    audio_recognition)
target_compile_features(ayther_audio_recognition_late_entry_memory_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_late_entry_memory_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_late_entry_memory_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_late_entry_memory_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_late_entry_memory_test
    COMMAND ayther_audio_recognition_late_entry_memory_test)
set_tests_properties(ayther.unit.audio_recognition_late_entry_memory_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_conditions_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_conditions_test.cpp")
target_link_libraries(ayther_audio_recognition_conditions_test PRIVATE
    audio_recognition)
target_compile_features(ayther_audio_recognition_conditions_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_conditions_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_conditions_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_conditions_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_conditions_test
    COMMAND ayther_audio_recognition_conditions_test)
set_tests_properties(ayther.unit.audio_recognition_conditions_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_mixer_sf_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_mixer_sf_test.cpp")
target_link_libraries(ayther_audio_recognition_mixer_sf_test PRIVATE
    Ayther::engine
    audio_recognition)
target_include_directories(ayther_audio_recognition_mixer_sf_test PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/src")
target_compile_features(ayther_audio_recognition_mixer_sf_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_mixer_sf_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_mixer_sf_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_mixer_sf_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_mixer_sf_test
    COMMAND ayther_audio_recognition_mixer_sf_test)
set_tests_properties(ayther.unit.audio_recognition_mixer_sf_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_state_chip_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_state_chip_test.cpp")
target_link_libraries(ayther_audio_recognition_state_chip_test PRIVATE
    audio_recognition)
target_compile_features(ayther_audio_recognition_state_chip_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_state_chip_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_state_chip_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_state_chip_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_state_chip_test
    COMMAND ayther_audio_recognition_state_chip_test)
set_tests_properties(ayther.unit.audio_recognition_state_chip_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_unified_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_unified_test.cpp")
target_link_libraries(ayther_audio_recognition_unified_test PRIVATE
    Ayther::engine
    audio_recognition)
target_include_directories(ayther_audio_recognition_unified_test PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/src")
target_compile_features(ayther_audio_recognition_unified_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_unified_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_unified_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_unified_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_unified_test
    COMMAND ayther_audio_recognition_unified_test)
set_tests_properties(ayther.unit.audio_recognition_unified_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

add_executable(ayther_audio_recognition_rnf3_loc_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_recognition_rnf3_loc_test.cpp")
target_link_libraries(ayther_audio_recognition_rnf3_loc_test PRIVATE
    audio_recognition)
target_compile_features(ayther_audio_recognition_rnf3_loc_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_recognition_rnf3_loc_test)
if(MSVC)
    target_compile_options(ayther_audio_recognition_rnf3_loc_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_recognition_rnf3_loc_test PRIVATE -Wall -Wextra)
endif()
add_test(
    NAME ayther.unit.audio_recognition_rnf3_loc_test
    COMMAND ayther_audio_recognition_rnf3_loc_test)
set_tests_properties(ayther.unit.audio_recognition_rnf3_loc_test PROPERTIES
    TIMEOUT 30
    LABELS  "engine;native;unit")

target_compile_definitions(ayther_capabilities_test PRIVATE
    AYTHER_EXPECTED_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    AYTHER_EXPECTED_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    AYTHER_EXPECTED_VERSION_PATCH=${PROJECT_VERSION_PATCH}
    AYTHER_EXPECTED_VULKAN=$<BOOL:${AYTHER_BUILD_RENDERER}>)

set_tests_properties(ayther.unit.capabilities_test PROPERTIES
    ENVIRONMENT
        "DISPLAY=;WAYLAND_DISPLAY=;SDL_VIDEODRIVER=dummy;VK_ICD_FILENAMES=__ayther_missing_icd__")

# Baseline known issues A1..A12 (spec 013, T-0.08 and T-0.09): expected to fail
# on the current model until the new audio recognition model replaces it.
add_executable(ayther_audio_known_issues_test
    "${PROJECT_SOURCE_DIR}/tests/unit/audio_known_issues_test.cpp")
target_link_libraries(ayther_audio_known_issues_test PRIVATE
    Ayther::engine
    Ayther::core
    ayther_test_support)
target_include_directories(ayther_audio_known_issues_test PRIVATE
    "${PROJECT_SOURCE_DIR}/include/ayther"
    "${PROJECT_SOURCE_DIR}/src")
target_compile_features(ayther_audio_known_issues_test PRIVATE cxx_std_20)
ayther_instrument_target(ayther_audio_known_issues_test)
if(MSVC)
    target_compile_options(ayther_audio_known_issues_test PRIVATE /W4)
else()
    target_compile_options(ayther_audio_known_issues_test PRIVATE -Wall -Wextra)
endif()

foreach(_symptom IN ITEMS A1 A2 A3 A4 A5 A6 A7 A8 A9 A10 A11 A12)
    add_test(
        NAME "ayther.unit.audio_known_issue.${_symptom}"
        COMMAND ayther_audio_known_issues_test "${_symptom}")
    set_tests_properties("ayther.unit.audio_known_issue.${_symptom}" PROPERTIES
        TIMEOUT   30
        LABELS    "engine;native;unit;known_issue")
endforeach()

set_property(TEST ayther.unit.identity_contract_kat_test APPEND PROPERTY
    LABELS "identity-v2")
set_property(TEST ayther.unit.plane_set_match_test APPEND PROPERTY
    LABELS "recognition")
# T-19 (IR-8.02): the F-11 worst case; it reports the p95 and never fails on
# time (RF-17.9). The CI prints its output in an informative step.
set_property(TEST ayther.unit.recognition_perf_synthetic_test APPEND PROPERTY
    LABELS "recognition-perf-synthetic")
set_tests_properties(ayther.unit.recognition_perf_synthetic_test PROPERTIES
    TIMEOUT 600)
set_property(TEST ayther.unit.frame_obs_fixture_test APPEND PROPERTY
    LABELS "recognition")
set_property(TEST ayther.unit.frame_observation_planes_test APPEND PROPERTY
    LABELS "recognition")
set_property(TEST ayther.unit.frame_observation_sprites_test APPEND PROPERTY
    LABELS "recognition")
target_link_libraries(ayther_recognition_bench_test PRIVATE
    ayther_recognition_bench_lib)
set_property(TEST ayther.unit.recognition_bench_test APPEND PROPERTY
    LABELS "recognition")
target_link_libraries(ayther_recognition_accept_test PRIVATE
    ayther_recognition_accept_lib)
set_property(TEST ayther.unit.recognition_accept_test APPEND PROPERTY
    LABELS "recognition")
target_link_libraries(ayther_recognition_diag_v2_test PRIVATE
    ayther_recognition_explain_lib)
set_property(TEST ayther.unit.recognition_diag_v2_test APPEND PROPERTY
    LABELS "recognition")
set_property(TEST ayther.unit.recorded_observation_test APPEND PROPERTY
    LABELS "recognition")
set_property(TEST ayther.unit.plane_set_match_diag_test APPEND PROPERTY
    LABELS "recognition")
set_property(TEST ayther.unit.plane_set_match_v2_test APPEND PROPERTY
    LABELS "recognition")
set_property(TEST ayther.unit.drawing_pair_match_v2_test APPEND PROPERTY
    LABELS "recognition")
set_property(TEST ayther.unit.recognition_resolution_v2_test APPEND PROPERTY
    LABELS "recognition")
set_property(TEST ayther.unit.pack_v2_fields_test APPEND PROPERTY
    LABELS "recognition;pack-v2")

add_test(
    NAME ayther.unit.recognition_explain_synthetic
    COMMAND recognition_explain
        --obs "${PROJECT_BINARY_DIR}/generated/synthetic_observations.ayob"
        --frame 0)
set_tests_properties(ayther.unit.recognition_explain_synthetic PROPERTIES
    TIMEOUT 15
    LABELS "engine;native;unit;recognition"
    PASS_REGULAR_EXPRESSION "Near-matches.*Members of")

# Spec 014, IR-7.07/IR-7.08: the acceptance runner on the synthetic sample.
set(_ayther_accept_dir "${PROJECT_SOURCE_DIR}/tests/support/acceptance")
set(_ayther_accept_obs "${PROJECT_BINARY_DIR}/generated/synthetic_observations.ayob")
add_test(
    NAME ayther.unit.recognition_accept_cli_help
    COMMAND recognition_accept --help)
set_tests_properties(ayther.unit.recognition_accept_cli_help PROPERTIES
    TIMEOUT 15
    LABELS "engine;native;unit;recognition"
    PASS_REGULAR_EXPRESSION "--reference.*--obs.*--rom.*--take.*--pack")
foreach(_case
        "synthetic_pass|f14_valid.toml|0"
        "synthetic_accepted|f14_accepted.toml|0"
        "synthetic_missing|synthetic_missing.toml|1"
        "invalid_reference|f14_truncated.toml|3")
    string(REPLACE "|" ";" _case "${_case}")
    list(GET _case 0 _name)
    list(GET _case 1 _ref)
    list(GET _case 2 _exit)
    add_test(
        NAME ayther.unit.recognition_accept_${_name}
        COMMAND "${CMAKE_COMMAND}"
            "-DACCEPT=$<TARGET_FILE:recognition_accept>"
            "-DREFERENCE=${_ayther_accept_dir}/${_ref}"
            "-DOBS=${_ayther_accept_obs}"
            "-DEXPECTED_EXIT=${_exit}"
            -P "${_ayther_accept_dir}/check_accept.cmake")
    set_tests_properties(ayther.unit.recognition_accept_${_name} PROPERTIES
        TIMEOUT 30
        LABELS "engine;native;unit;recognition")
endforeach()
add_test(
    NAME ayther.unit.recognition_accept_deterministic
    COMMAND "${CMAKE_COMMAND}"
        "-DACCEPT=$<TARGET_FILE:recognition_accept>"
        "-DREFERENCE=${_ayther_accept_dir}/synthetic_missing.toml"
        "-DOBS=${_ayther_accept_obs}"
        -DEXPECTED_EXIT=1
        "-DREPEAT_DIR=${CMAKE_CURRENT_BINARY_DIR}/recognition_accept_reports"
        -P "${_ayther_accept_dir}/check_accept.cmake")
set_tests_properties(ayther.unit.recognition_accept_deterministic PROPERTIES
    TIMEOUT 30
    LABELS "engine;native;unit;recognition")

add_test(
    NAME ayther.unit.recognition_bench_cli_help
    COMMAND recognition_bench --help)
set_tests_properties(ayther.unit.recognition_bench_cli_help PROPERTIES
    TIMEOUT 15
    LABELS "engine;native;unit;recognition"
    PASS_REGULAR_EXPRESSION "--rom.*--take.*--pack.*--runs.*--out")

add_test(
    NAME ayther.unit.recognition_bench_cli_invalid
    COMMAND recognition_bench --unknown-flag)
set_tests_properties(ayther.unit.recognition_bench_cli_invalid PROPERTIES
    TIMEOUT 15
    LABELS "engine;native;unit;recognition"
    WILL_FAIL TRUE)
set_property(TEST ayther.unit.pack_api_test APPEND PROPERTY
    LABELS "pack-v2")
