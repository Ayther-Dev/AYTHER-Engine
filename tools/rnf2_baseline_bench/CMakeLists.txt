add_executable(rnf2_baseline_bench
    main.cpp
)

target_link_libraries(rnf2_baseline_bench PRIVATE
    Ayther::engine
    Ayther::core
)

target_include_directories(rnf2_baseline_bench PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/src"
)

target_compile_features(rnf2_baseline_bench PRIVATE cxx_std_20)
ayther_instrument_target(rnf2_baseline_bench)

if(WIN32)
    target_link_libraries(rnf2_baseline_bench PRIVATE psapi)
endif()

if(MSVC)
    target_compile_options(rnf2_baseline_bench PRIVATE /W4)
else()
    target_compile_options(rnf2_baseline_bench PRIVATE -Wall -Wextra)
endif()
