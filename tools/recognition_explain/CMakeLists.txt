add_library(ayther_recognition_explain_lib STATIC
    explain_lib.cpp
    explain_lib.hpp
)

target_link_libraries(ayther_recognition_explain_lib PUBLIC
    Ayther::engine
    Ayther::core
)

target_include_directories(ayther_recognition_explain_lib PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/include/ayther"
    "${PROJECT_SOURCE_DIR}/src"
)

target_compile_features(ayther_recognition_explain_lib PUBLIC cxx_std_20)
ayther_instrument_target(ayther_recognition_explain_lib)

if(MSVC)
    target_compile_options(ayther_recognition_explain_lib PRIVATE /W4 /EHsc)
else()
    target_compile_options(ayther_recognition_explain_lib PRIVATE -Wall -Wextra)
endif()

add_executable(recognition_explain
    main.cpp
)

target_link_libraries(recognition_explain PRIVATE
    ayther_recognition_explain_lib
)

target_compile_features(recognition_explain PRIVATE cxx_std_20)
ayther_instrument_target(recognition_explain)

if(MSVC)
    target_compile_options(recognition_explain PRIVATE /W4 /EHsc)
else()
    target_compile_options(recognition_explain PRIVATE -Wall -Wextra)
endif()
