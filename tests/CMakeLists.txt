add_executable(link2midi-tests
    allocation-count.cpp allocation-count.hpp catch-main.cpp clock-scheduler-test.cpp
    copies-test.cpp jack-cycle-test.cpp options-test.cpp)
target_include_directories(link2midi-tests SYSTEM PRIVATE
    ${PROJECT_SOURCE_DIR}/external/link/third_party/catch)
target_compile_definitions(link2midi-tests PRIVATE
    LINK2MIDI_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(link2midi-tests PRIVATE link2midi-core)
link2midi_checks(link2midi-tests)
add_test(NAME link2midi-tests COMMAND link2midi-tests)

if(LINK2MIDI_LINT)
    add_test(NAME clang-tidy-config:tests COMMAND ${LINK2MIDI_CLANG_TIDY} --verify-config
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endif()
