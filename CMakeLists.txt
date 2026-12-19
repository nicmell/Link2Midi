cmake_minimum_required(VERSION 3.28)

project(link2midi LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

option(LINK2MIDI_LINT "Register the lints of each source file as tests" OFF)
option(LINK2MIDI_GATE "Run clang-tidy in the build" OFF)
set(LINK2MIDI_LLVM_BIN "" CACHE PATH "Folder of clang-format and clang-tidy from LLVM 22")
include(cmake/Link2MidiChecks.cmake)

if(PROJECT_IS_TOP_LEVEL AND EXISTS ${PROJECT_SOURCE_DIR}/.git)
    execute_process(COMMAND git config core.hooksPath .githooks
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
endif()

# AbletonLinkConfig.cmake sets CMAKE_CXX_STANDARD to 17 and the policies to CMake 3.16.
block()
    include(external/link/AbletonLinkConfig.cmake)
endblock()

if(LINK2MIDI_GATE)
    set(CMAKE_CXX_CLANG_TIDY ${LINK2MIDI_CLANG_TIDY})
endif()

enable_testing()

add_library(link2midi-core STATIC
    src/clock-scheduler.cpp src/clock-scheduler.hpp src/jack-cycle.cpp src/jack-cycle.hpp
    src/options.cpp src/options.hpp src/session.cpp src/session.hpp)
target_include_directories(link2midi-core PUBLIC src)
target_link_libraries(link2midi-core PUBLIC Ableton::Link)
link2midi_checks(link2midi-core)

find_package(PkgConfig REQUIRED)
pkg_check_modules(JACK REQUIRED IMPORTED_TARGET jack)

add_executable(link2midi-jack src/jack-main.cpp)
target_link_libraries(link2midi-jack PRIVATE link2midi-core PkgConfig::JACK)
link2midi_checks(link2midi-jack)

if(APPLE)
    add_executable(link2midi src/main.cpp)
    target_link_libraries(link2midi PRIVATE
        link2midi-core "-framework CoreMIDI" "-framework CoreFoundation")
    link2midi_checks(link2midi)

    add_executable(clockprobe tools/clockprobe.cpp)
    target_link_libraries(clockprobe PRIVATE
        link2midi-core "-framework CoreMIDI" "-framework CoreFoundation")
    link2midi_checks(clockprobe)
endif()

add_subdirectory(tests)

link2midi_lint_sclang(examples/sync.scd examples/tempo.scd tools/linkclock-test.scd)
