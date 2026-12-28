cmake_minimum_required(VERSION 3.16)
project(voice-transducer VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(VT_BUILD_TESTS "Build pure-DSP and CLI verification executables" ON)

add_library(dsp STATIC
    src/dsp/percussion_tracker.cpp
    src/dsp/tonal_tracker.cpp
    src/dsp/percussion_synth.cpp
    src/dsp/tonal_synth.cpp
    src/dsp/safety_mixer.cpp
    src/dsp/transducer_engine.cpp
    src/dsp/wav_io.cpp
    src/dsp/vt_c_api.cpp
)
target_include_directories(dsp PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
    $<INSTALL_INTERFACE:include/voice_transducer>
)
target_compile_options(dsp PRIVATE -O2 -Wall -Wextra -Werror)

if(APPLE)
    add_executable(voice-transducer
        src/main.cpp
        src/audio/device_registry.cpp
        src/audio/midi_io.cpp
        src/audio/auhal_engine.cpp
    )
    target_link_libraries(voice-transducer PRIVATE
        dsp
        "-framework CoreAudio"
        "-framework AudioUnit"
        "-framework AudioToolbox"
        "-framework CoreFoundation"
        "-framework CoreMIDI"
    )
    target_compile_options(voice-transducer PRIVATE -O2 -Wall -Wextra -Werror)
    install(TARGETS voice-transducer RUNTIME DESTINATION bin)
endif()

install(TARGETS dsp ARCHIVE DESTINATION lib)
install(DIRECTORY src/dsp/ DESTINATION include/voice_transducer/dsp
    FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

if(VT_BUILD_TESTS)
    enable_testing()
    foreach(t
        test_causality_and_latency
        test_percussion_path
        test_tonal_path
        test_safety_and_bounds
        test_challenger_regressions
        test_features_and_c_api
    )
        add_executable(${t} tests/${t}.cpp)
        target_link_libraries(${t} PRIVATE dsp)
        target_compile_options(${t} PRIVATE -O2 -Wall -Wextra -Werror)
        add_test(NAME ${t} COMMAND ${t})
    endforeach()

    if(APPLE)
        add_executable(test_streaming_and_cli
            tests/test_streaming_and_cli.cpp
            src/audio/device_registry.cpp
        )
        target_link_libraries(test_streaming_and_cli PRIVATE
            dsp
            "-framework CoreAudio"
            "-framework AudioUnit"
            "-framework AudioToolbox"
            "-framework CoreFoundation"
            "-framework CoreMIDI"
        )
        target_compile_options(test_streaming_and_cli PRIVATE -O2 -Wall -Wextra -Werror)
        add_test(NAME test_streaming_and_cli COMMAND test_streaming_and_cli
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
        add_dependencies(test_streaming_and_cli voice-transducer)
    endif()
endif()
