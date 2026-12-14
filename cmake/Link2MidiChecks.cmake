set(LINK2MIDI_WARNINGS
    -Weverything
    -Wno-c++98-compat -Wno-c++98-compat-pedantic
    -Wno-pre-c++14-compat -Wno-pre-c++17-compat -Wno-pre-c++20-compat -Wno-pre-c++23-compat
    -Wno-padded -Wno-switch-default -Wno-switch-enum -Wno-thread-safety-negative
    -Wno-poison-system-directories
)

if(LINK2MIDI_LINT)
    foreach(tool IN ITEMS clang-format clang-tidy)
        string(MAKE_C_IDENTIFIER "LINK2MIDI_${tool}" variable)
        string(TOUPPER "${variable}" variable)
        find_program(${variable} ${tool} HINTS "${LINK2MIDI_LLVM_BIN}" REQUIRED)
        execute_process(COMMAND ${${variable}} --version OUTPUT_VARIABLE version)
        if(NOT version MATCHES "version 22\\.")
            message(FATAL_ERROR "${${variable}} is not from LLVM 22:\n${version}")
        endif()
    endforeach()
    find_program(LINK2MIDI_SCLANG_LINT sclang-lint REQUIRED)
    add_test(NAME clang-tidy-config COMMAND ${LINK2MIDI_CLANG_TIDY} --verify-config
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
endif()

# link2midi_checks(<target>) gives a target of the project the warnings, and registers the format
# check of each of its files as a test.
function(link2midi_checks target)
    target_compile_options(${target} PRIVATE ${LINK2MIDI_WARNINGS})
    if(NOT LINK2MIDI_LINT)
        return()
    endif()
    get_target_property(sources ${target} SOURCES)
    get_target_property(source_dir ${target} SOURCE_DIR)
    foreach(source IN LISTS sources)
        cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY ${source_dir} OUTPUT_VARIABLE path)
        cmake_path(RELATIVE_PATH path BASE_DIRECTORY ${PROJECT_SOURCE_DIR} OUTPUT_VARIABLE name)
        add_test(NAME format:${name} COMMAND ${LINK2MIDI_CLANG_FORMAT} --dry-run --Werror ${path})
    endforeach()
endfunction()

# link2midi_lint_sclang(<file>...) registers sclang-lint of each file as a test. sclang-lint exits 0
# on warnings, so the test fails on its output.
function(link2midi_lint_sclang)
    if(NOT LINK2MIDI_LINT)
        return()
    endif()
    foreach(file IN LISTS ARGN)
        add_test(NAME sclang-lint:${file}
            COMMAND ${LINK2MIDI_SCLANG_LINT} ${PROJECT_SOURCE_DIR}/${file})
        set_tests_properties(sclang-lint:${file} PROPERTIES
            FAIL_REGULAR_EXPRESSION "(warning|error)\\[")
    endforeach()
endfunction()
