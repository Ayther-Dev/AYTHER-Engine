add_library(audio_recognition STATIC
    audio_state.cpp
    candidate_filter.cpp
    catalog.cpp
    chip_settings.cpp
    completeness.cpp
    conditions.cpp
    game_volume.cpp
    lanes.cpp
    late_entry.cpp
    memory.cpp
    note_match.cpp
    observation.cpp
    opening.cpp
    pipeline.cpp
    recognition_engine_api.cpp
    soundfont.cpp
    tempo.cpp
    tracker.cpp
)

target_include_directories(audio_recognition PUBLIC
    "${PROJECT_SOURCE_DIR}/src"
    "${PROJECT_SOURCE_DIR}/include"
)

target_link_libraries(audio_recognition PUBLIC
    Ayther::core
)

target_compile_features(audio_recognition PUBLIC cxx_std_20)
ayther_instrument_target(audio_recognition)

if(MSVC)
    target_compile_options(audio_recognition PRIVATE /W4)
else()
    target_compile_options(audio_recognition PRIVATE -Wall -Wextra)
endif()
