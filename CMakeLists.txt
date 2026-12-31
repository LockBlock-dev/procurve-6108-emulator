cmake_minimum_required(VERSION 3.25)

project(hp_procurve_6108_emulator
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(EMULATOR_SOURCES
    src/state.cpp
    src/render.cpp
    src/config_io.cpp
    src/backend.cpp
    src/cli.cpp
    src/console.cpp
)

add_library(emulator_lib STATIC ${EMULATOR_SOURCES})
target_include_directories(emulator_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(emulator_lib PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wshadow
    -Werror
)

add_executable(emulator src/main.cpp)
target_link_libraries(emulator PRIVATE emulator_lib)
target_compile_options(emulator PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wshadow
    -Werror
)

enable_testing()

add_executable(transcript_tests tests/transcript_runner.cpp)
target_link_libraries(transcript_tests PRIVATE emulator_lib)
target_compile_options(transcript_tests PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wshadow
    -Werror
)

add_test(NAME transcript_tests COMMAND transcript_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/transcripts)

find_program(CLANG_FORMAT_EXE NAMES clang-format)
if(CLANG_FORMAT_EXE)
    file(GLOB_RECURSE FORMAT_FILES RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}
        src/*.hpp
        src/*.cpp
        tests/*.cpp
    )
    add_custom_target(format
        COMMAND "${CLANG_FORMAT_EXE}" -i ${FORMAT_FILES}
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM
        COMMENT "Formatting C++ sources with clang-format"
    )
    add_custom_target(format-check
        COMMAND "${CLANG_FORMAT_EXE}" --dry-run --Werror ${FORMAT_FILES}
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM
        COMMENT "Checking C++ source formatting with clang-format"
    )
endif()
