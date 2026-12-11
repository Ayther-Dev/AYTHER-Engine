add_executable(generate_synthetic_obs
    main.cpp
)

target_link_libraries(generate_synthetic_obs PRIVATE
    Ayther::engine
    Ayther::core
)

target_include_directories(generate_synthetic_obs PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/src"
)

target_compile_features(generate_synthetic_obs PRIVATE cxx_std_20)
ayther_instrument_target(generate_synthetic_obs)

if(MSVC)
    target_compile_options(generate_synthetic_obs PRIVATE /W4 /EHsc)
else()
    target_compile_options(generate_synthetic_obs PRIVATE -Wall -Wextra)
endif()

add_custom_command(
    OUTPUT "${PROJECT_BINARY_DIR}/generated/synthetic_observations.ayob"
    COMMAND generate_synthetic_obs
        "${PROJECT_BINARY_DIR}/generated/synthetic_observations.ayob"
    DEPENDS generate_synthetic_obs
    COMMENT "Generating synthetic recorded observation sample for CI (T-16)"
)

add_custom_target(ayther_synthetic_observations ALL
    DEPENDS "${PROJECT_BINARY_DIR}/generated/synthetic_observations.ayob"
)
