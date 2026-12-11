add_library(ayther_recognition_bench_lib STATIC
    bench_lib.cpp
    bench_lib.hpp
)

target_include_directories(ayther_recognition_bench_lib PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_compile_features(ayther_recognition_bench_lib PUBLIC cxx_std_20)
ayther_instrument_target(ayther_recognition_bench_lib)

if(WIN32)
    target_link_libraries(ayther_recognition_bench_lib PUBLIC powrprof)
endif()

if(MSVC)
    target_compile_options(ayther_recognition_bench_lib PRIVATE /W4 /EHsc)
else()
    target_compile_options(ayther_recognition_bench_lib PRIVATE -Wall -Wextra)
endif()

add_executable(recognition_bench
    main.cpp
)

target_link_libraries(recognition_bench PRIVATE
    ayther_recognition_bench_lib
    Ayther::engine
    Ayther::core
)

target_include_directories(recognition_bench PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/src"
)

target_compile_features(recognition_bench PRIVATE cxx_std_20)
ayther_instrument_target(recognition_bench)

if(MSVC)
    target_compile_options(recognition_bench PRIVATE /W4 /EHsc)
else()
    target_compile_options(recognition_bench PRIVATE -Wall -Wextra)
endif()
