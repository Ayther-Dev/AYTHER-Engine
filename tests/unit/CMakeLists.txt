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
        audio_golden_axe_rules_1_3_test.cpp
        audio_golden_axe_rules_4_6_test.cpp
        audio_pack_ffi_test.cpp
        audio_recognition_catalog_test.cpp
        audio_stream_v2_ffi_test.cpp
        audio_write_cycle_contract_test.cpp
        band_carry_test.cpp
        bg_capture_window_test.cpp
        capabilities_test.cpp
        audio_fade_test.cpp
        audio_match_rule_test.cpp
        audio_playback_policy_test.cpp
        audio_sequence_lifetime_test.cpp
        audio_seq_anchor_test.cpp
        cram_palette_test.cpp
        core_path_test.cpp
        decode_limits_test.cpp
        element_record_test.cpp
        element_scene_test.cpp
        emulation_generation_test.cpp
        failure_escalation_test.cpp
        frame_composability_test.cpp
        frame_view_digest_test.cpp
        identity_contract_kat_test.cpp
        log_test.cpp
        loop_region_test.cpp
        music_sequence_model_test.cpp
        music_sequence_validation_test.cpp
        music_event_normalization_test.cpp
        music_event_scoring_test.cpp
        music_pattern_analysis_test.cpp
        music_proposal_assessment_test.cpp
        music_analysis_snapshot_test.cpp
        music_analysis_limits_test.cpp
        music_analysis_determinism_test.cpp
        music_corpus_quality_test.cpp
        music_pack_contract_test.cpp
        music_identity_state_test.cpp
        music_causal_recognizer_test.cpp
        music_recognition_candidate_test.cpp
        music_late_entry_test.cpp
        music_transition_arbiter_test.cpp
        music_live_recognition_test.cpp
        music_position_recovery_test.cpp
        music_golden_axe_battle_authorization_test.cpp
        music_golden_axe_traversal_test.cpp
        music_recognition_load_test.cpp
        music_asset_owner_test.cpp
        music_audio_math_test.cpp
        music_transition_span_test.cpp
        music_source_lifecycle_test.cpp
        music_transition_queue_test.cpp
        music_transition_cancel_test.cpp
        music_pause_signal_test.cpp
        music_pause_state_test.cpp
        music_pause_cycles_test.cpp
        music_voice_budget_test.cpp
        output_profile_test.cpp
        pack_api_test.cpp
        pack_runtime_test.cpp
        pano_bands_test.cpp
        panorama_cover_test.cpp
        parallax_bands_test.cpp
        parsed_sprite_join_test.cpp
        plane_set_match_test.cpp
        plane_set_order_test.cpp
        plane_bands_test.cpp
        raster_bands_test.cpp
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

target_compile_definitions(ayther_music_corpus_quality_test PRIVATE
    AYTHER_RF18_EVIDENCE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/rf18/evidence")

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

target_compile_definitions(ayther_audio_golden_axe_rules_1_3_test PRIVATE
    AYTHER_TEST_DATA_DIR="${CMAKE_SOURCE_DIR}/tests/data")

target_compile_definitions(ayther_audio_golden_axe_rules_4_6_test PRIVATE
    AYTHER_TEST_DATA_DIR="${CMAKE_SOURCE_DIR}/tests/data")

add_dependencies(ayther_audio_pack_ffi_test
    ayther_generate_rnf3_fixtures)
target_compile_definitions(ayther_audio_pack_ffi_test PRIVATE
    AYTHER_RNF3_FIXTURE_DIR="${AYTHER_RNF3_FIXTURE_DIR}")

target_compile_definitions(ayther_audio_write_cycle_contract_test PRIVATE
    AYTHER_TEST_CORE_PATH="$<TARGET_FILE:ayther_test_core>")
add_dependencies(ayther_audio_write_cycle_contract_test ayther_test_core)

target_link_libraries(ayther_audio_stream_v2_ffi_test PRIVATE
    ayther_audio_fixture)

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

target_compile_definitions(ayther_music_pause_cycles_test PRIVATE
    AYTHER_RF18_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}")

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
    if(_symptom STREQUAL "A1" OR _symptom STREQUAL "A3" OR
       _symptom STREQUAL "A5" OR _symptom STREQUAL "A6" OR
       _symptom STREQUAL "A9" OR _symptom STREQUAL "A11" OR
       _symptom STREQUAL "A12")
        set_tests_properties("ayther.unit.audio_known_issue.${_symptom}" PROPERTIES
            TIMEOUT   30
            LABELS    "engine;native;unit;known_issue")
    else()
        set_tests_properties("ayther.unit.audio_known_issue.${_symptom}" PROPERTIES
            TIMEOUT   30
            WILL_FAIL TRUE
            LABELS    "engine;native;unit;known_issue")
    endif()
endforeach()
