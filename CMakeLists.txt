cmake_minimum_required(VERSION 3.20)
project(link2midi LANGUAGES CXX)

set(LINK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/link" CACHE PATH "Ableton Link checkout (Link-4.1.1)")
include(${LINK_DIR}/AbletonLinkConfig.cmake)

add_executable(link2midi link2midi.cpp)
target_link_libraries(link2midi PRIVATE Ableton::Link "-framework CoreMIDI" "-framework CoreFoundation")
