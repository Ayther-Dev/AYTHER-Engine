add_library(ayther_audio_fixture STATIC
    chip_write_generator.cpp
    note_stream_builder.cpp
    synthetic_pack_builder.cpp
)

target_include_directories(ayther_audio_fixture PUBLIC
    "${PROJECT_SOURCE_DIR}/tests/support"
    "${PROJECT_SOURCE_DIR}/include"
)

target_link_libraries(ayther_audio_fixture PUBLIC
    Ayther::core
)

target_compile_features(ayther_audio_fixture PUBLIC cxx_std_20)
ayther_instrument_target(ayther_audio_fixture)

if(MSVC)
    target_compile_options(ayther_audio_fixture PRIVATE /W4)
else()
    target_compile_options(ayther_audio_fixture PRIVATE -Wall -Wextra)
endif()

add_executable(ayther_rnf3_fixture_gen
    generate_rnf3_fixtures.cpp
)
target_link_libraries(ayther_rnf3_fixture_gen PRIVATE
    ayther_audio_fixture
    Ayther::core
)
target_compile_features(ayther_rnf3_fixture_gen PRIVATE cxx_std_20)
ayther_instrument_target(ayther_rnf3_fixture_gen)

if(MSVC)
    target_compile_options(ayther_rnf3_fixture_gen PRIVATE /W4)
else()
    target_compile_options(ayther_rnf3_fixture_gen PRIVATE -Wall -Wextra)
endif()

set(AYTHER_RNF3_FIXTURE_DIR "${CMAKE_BINARY_DIR}/generated/rnf3_limits" CACHE INTERNAL
    "Build-directory location of generated RNF-3 audio pack and take fixtures")

set(_rnf3_outputs
    "${AYTHER_RNF3_FIXTURE_DIR}/pack/audio/catalog.toml"
    "${AYTHER_RNF3_FIXTURE_DIR}/pack/audio/scores.bin"
    "${AYTHER_RNF3_FIXTURE_DIR}/take_stream.bin"
)

add_custom_command(
    OUTPUT ${_rnf3_outputs}
    COMMAND ayther_rnf3_fixture_gen "${AYTHER_RNF3_FIXTURE_DIR}"
    DEPENDS ayther_rnf3_fixture_gen
    COMMENT "Generating RNF-3 audio pack and synthetic take fixtures in build directory"
    VERBATIM
)

add_custom_target(ayther_generate_rnf3_fixtures
    DEPENDS ${_rnf3_outputs}
)
