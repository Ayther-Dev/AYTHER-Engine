add_library(ayther_recognition_accept_lib STATIC
    accept_lib.cpp
    accept_lib.hpp
)

target_link_libraries(ayther_recognition_accept_lib PUBLIC
    Ayther::engine
)

target_include_directories(ayther_recognition_accept_lib PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${PROJECT_SOURCE_DIR}/include"
)

target_compile_features(ayther_recognition_accept_lib PUBLIC cxx_std_20)
ayther_instrument_target(ayther_recognition_accept_lib)

if(MSVC)
    target_compile_options(ayther_recognition_accept_lib PRIVATE /W4 /EHsc)
else()
    target_compile_options(ayther_recognition_accept_lib PRIVATE -Wall -Wextra)
endif()

add_executable(recognition_accept
    main.cpp
)

target_link_libraries(recognition_accept PRIVATE
    ayther_recognition_accept_lib
    Ayther::engine
    Ayther::core
)

target_include_directories(recognition_accept PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/src"
    "${PROJECT_SOURCE_DIR}/tools/parity_bench"
)

target_compile_features(recognition_accept PRIVATE cxx_std_20)
ayther_instrument_target(recognition_accept)

if(MSVC)
    target_compile_options(recognition_accept PRIVATE /W4 /EHsc)
else()
    target_compile_options(recognition_accept PRIVATE -Wall -Wextra)
endif()
