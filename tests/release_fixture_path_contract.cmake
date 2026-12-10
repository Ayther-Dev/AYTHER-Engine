file(READ "${SOURCE_FILE}" source_text)
file(READ "${CMAKE_FILE}" cmake_text)

if(source_text MATCHES "__FILE__")
    message(FATAL_ERROR
        "Release tests must not derive fixture paths from __FILE__; "
        "release builds remap source paths for reproducibility.")
endif()
