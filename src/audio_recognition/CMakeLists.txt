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
    layers.cpp
    memory.cpp
    note_match.cpp
    observation.cpp
    opening.cpp
    order.cpp
    pipeline.cpp
    recognition_engine_api.cpp
    rivals.cpp
    soundfont.cpp
    tempo.cpp
    trace.cpp
    tracker.cpp
)

target_include_directories(audio_recognition PUBLIC
    "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>"
    "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
)

# Spec 015 AL-0.05: the session links the recognition model, so the
# installed Ayther::engine needs it too (exported with it, cmake/AytherInstall).
# Like ayther_engine: Ayther::core is linked only in the build tree; the
# installed package provides it (AytherConfig.cmake).
target_link_libraries(audio_recognition PRIVATE
    $<BUILD_INTERFACE:Ayther::core>
)
set_target_properties(audio_recognition PROPERTIES
    EXPORT_NAME audio_recognition
    OUTPUT_NAME ayther_audio_recognition)

target_compile_features(audio_recognition PUBLIC cxx_std_20)
ayther_instrument_target(audio_recognition)

if(MSVC)
    target_compile_options(audio_recognition PRIVATE /W4)
else()
    target_compile_options(audio_recognition PRIVATE -Wall -Wextra)
endif()
