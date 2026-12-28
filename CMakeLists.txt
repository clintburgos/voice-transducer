cmake_minimum_required(VERSION 3.16)
project(voice-transducer VERSION 1.0.0 LANGUAGES C CXX)

include(CMakePackageConfigHelpers)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(VT_BUILD_TESTS "Build pure-DSP and CLI verification executables" ON)
option(VT_BUILD_EXAMPLES "Build C API embedding example" ON)
option(VT_BUILD_SHARED "Build shared libvoice_transducer_dsp library for FFI embedding" OFF)
option(VT_BUILD_VST3 "Build zero-dependency multi-out VoiceTransducer.vst3 plugin" ON)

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
set_target_properties(dsp PROPERTIES OUTPUT_NAME voice_transducer_dsp)
add_library(voice-transducer::dsp ALIAS dsp)

target_include_directories(dsp PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
    $<INSTALL_INTERFACE:include/voice_transducer>
)
if(MSVC)
    target_compile_options(dsp PRIVATE /O2 /W4)
else()
    target_compile_options(dsp PRIVATE -O2 -Wall -Wextra -Werror)
endif()

if(VT_BUILD_SHARED)
    add_library(dsp_shared SHARED
        src/dsp/percussion_tracker.cpp
        src/dsp/tonal_tracker.cpp
        src/dsp/percussion_synth.cpp
        src/dsp/tonal_synth.cpp
        src/dsp/safety_mixer.cpp
        src/dsp/transducer_engine.cpp
        src/dsp/wav_io.cpp
        src/dsp/vt_c_api.cpp
    )
    target_compile_definitions(dsp_shared PRIVATE VT_BUILDING_SHARED)
    target_include_directories(dsp_shared PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
        $<INSTALL_INTERFACE:include/voice_transducer>
    )
    set_target_properties(dsp_shared PROPERTIES
        OUTPUT_NAME voice_transducer_dsp
        VERSION ${PROJECT_VERSION}
        SOVERSION 2
    )
    if(MSVC)
        target_compile_options(dsp_shared PRIVATE /O2 /W4)
    else()
        target_compile_options(dsp_shared PRIVATE -O2 -Wall -Wextra -Werror)
    endif()
    install(TARGETS dsp_shared
        ARCHIVE DESTINATION lib
        LIBRARY DESTINATION lib
        RUNTIME DESTINATION bin
    )
endif()

add_executable(vt-offline src/offline_main.cpp)
target_link_libraries(vt-offline PRIVATE dsp)
if(MSVC)
    target_compile_options(vt-offline PRIVATE /O2 /W4)
else()
    target_compile_options(vt-offline PRIVATE -O2 -Wall -Wextra -Werror)
endif()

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
elseif(WIN32)
    add_executable(voice-transducer
        src/platform/windows_wasapi_main.cpp
    )
    target_link_libraries(voice-transducer PRIVATE dsp ole32 avrt winmm ksuser)
    if(MSVC)
        target_compile_options(voice-transducer PRIVATE /O2 /W4)
    else()
        target_compile_options(voice-transducer PRIVATE -O2 -Wall -Wextra -Werror)
    endif()
    install(TARGETS voice-transducer RUNTIME DESTINATION bin)
elseif(UNIX)
    find_package(ALSA QUIET)
    if(ALSA_FOUND)
        add_executable(voice-transducer src/platform/linux_alsa_main.cpp)
        target_include_directories(voice-transducer PRIVATE ${ALSA_INCLUDE_DIRS})
        target_link_libraries(voice-transducer PRIVATE dsp ${ALSA_LIBRARIES} pthread m)
        target_compile_options(voice-transducer PRIVATE -O2 -Wall -Wextra -Werror)
        install(TARGETS voice-transducer RUNTIME DESTINATION bin)
    endif()
endif()

if(VT_BUILD_VST3)
    add_library(vt_vst3 MODULE src/vst3/vt_vst3_plugin.cpp)
    target_link_libraries(vt_vst3 PRIVATE dsp)
    if(MSVC)
        target_compile_options(vt_vst3 PRIVATE /O2 /W4)
        set_target_properties(vt_vst3 PROPERTIES
            PREFIX ""
            OUTPUT_NAME "VoiceTransducer"
            SUFFIX ".vst3"
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/VoiceTransducer.vst3/Contents/x86_64-win"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/VoiceTransducer.vst3/Contents/x86_64-win"
        )
        foreach(cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
            set_target_properties(vt_vst3 PROPERTIES
                LIBRARY_OUTPUT_DIRECTORY_${cfg} "${CMAKE_CURRENT_BINARY_DIR}/VoiceTransducer.vst3/Contents/x86_64-win"
                RUNTIME_OUTPUT_DIRECTORY_${cfg} "${CMAKE_CURRENT_BINARY_DIR}/VoiceTransducer.vst3/Contents/x86_64-win"
            )
        endforeach()
    elseif(APPLE)
        target_compile_options(vt_vst3 PRIVATE -O2 -Wall -Wextra -Werror)
        set(_vst3_contents "${CMAKE_CURRENT_BINARY_DIR}/VoiceTransducer.vst3/Contents")
        set_target_properties(vt_vst3 PROPERTIES
            PREFIX ""
            OUTPUT_NAME "VoiceTransducer"
            SUFFIX ""
            LIBRARY_OUTPUT_DIRECTORY "${_vst3_contents}/MacOS"
        )
        file(MAKE_DIRECTORY "${_vst3_contents}")
        file(WRITE "${_vst3_contents}/PkgInfo" "BNDLClBu")
        file(WRITE "${_vst3_contents}/Info.plist"
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">
<plist version=\"1.0\">
<dict>
    <key>CFBundleName</key><string>VoiceTransducer</string>
    <key>CFBundleDisplayName</key><string>Voice Transducer</string>
    <key>CFBundleIdentifier</key><string>com.clintburgos.voice-transducer.vst3</string>
    <key>CFBundleVersion</key><string>${PROJECT_VERSION}</string>
    <key>CFBundleShortVersionString</key><string>${PROJECT_VERSION}</string>
    <key>CFBundleExecutable</key><string>VoiceTransducer</string>
    <key>CFBundlePackageType</key><string>BNDL</string>
    <key>CFBundleSignature</key><string>ClBu</string>
    <key>LSMinimumSystemVersion</key><string>13.0</string>
</dict>
</plist>
")
    else()
        target_compile_options(vt_vst3 PRIVATE -O2 -Wall -Wextra -Werror)
        set_target_properties(vt_vst3 PROPERTIES
            PREFIX ""
            OUTPUT_NAME "VoiceTransducer"
            SUFFIX ".so"
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/VoiceTransducer.vst3/Contents/x86_64-linux"
        )
    endif()
endif()

if(VT_BUILD_EXAMPLES)
    add_executable(c_api_embed examples/c_api_embed.c)
    target_link_libraries(c_api_embed PRIVATE dsp)
    if(NOT MSVC)
        target_compile_options(c_api_embed PRIVATE -O2 -Wall -Wextra -Werror)
        target_link_libraries(c_api_embed PRIVATE m)
    endif()
endif()

install(TARGETS dsp vt-offline
    EXPORT voice-transducerTargets
    ARCHIVE DESTINATION lib
    RUNTIME DESTINATION bin
)
# Install libdsp.a alias for backwards compatibility with pre-1.0 build scripts.
install(CODE "
    set(_lib \"\${CMAKE_INSTALL_PREFIX}/lib/libvoice_transducer_dsp.a\")
    set(_alias \"\${CMAKE_INSTALL_PREFIX}/lib/libdsp.a\")
    if(EXISTS \"\${_lib}\")
        configure_file(\"\${_lib}\" \"\${_alias}\" COPYONLY)
    endif()
")
install(DIRECTORY src/dsp/ DESTINATION include/voice_transducer/dsp
    FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

install(EXPORT voice-transducerTargets
    FILE voice-transducerTargets.cmake
    NAMESPACE voice-transducer::
    DESTINATION lib/cmake/voice-transducer
)
configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/cmake/voice-transducerConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/voice-transducerConfig.cmake
    INSTALL_DESTINATION lib/cmake/voice-transducer
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/voice-transducerConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/voice-transducerConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/voice-transducerConfigVersion.cmake
    DESTINATION lib/cmake/voice-transducer
)

if(APPLE)
    set(VT_PC_STDLIB "-lc++")
elseif(WIN32)
    set(VT_PC_STDLIB "")
else()
    set(VT_PC_STDLIB "-lstdc++")
endif()
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/cmake/voice-transducer.pc.in
    ${CMAKE_CURRENT_BINARY_DIR}/voice-transducer.pc
    @ONLY
)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/voice-transducer.pc
    DESTINATION lib/pkgconfig
)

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
        if(MSVC)
            target_compile_options(${t} PRIVATE /O2 /W4)
        else()
            target_compile_options(${t} PRIVATE -O2 -Wall -Wextra -Werror)
        endif()
        add_test(NAME ${t} COMMAND ${t})
    endforeach()

    if(VT_BUILD_VST3)
        add_executable(test_vst3_host tests/test_vst3_host.cpp)
        target_include_directories(test_vst3_host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
        if(MSVC)
            target_compile_options(test_vst3_host PRIVATE /O2 /W4)
        else()
            target_compile_options(test_vst3_host PRIVATE -O2 -Wall -Wextra -Werror)
            if(NOT APPLE)
                target_link_libraries(test_vst3_host PRIVATE dl)
            endif()
        endif()
        add_dependencies(test_vst3_host vt_vst3)
        add_test(NAME test_vst3_host COMMAND test_vst3_host "$<TARGET_FILE:vt_vst3>")
    endif()

    add_test(NAME vt_offline_list_presets COMMAND vt-offline --list-presets)
    if(VT_BUILD_EXAMPLES)
        add_test(NAME c_api_embed_smoke COMMAND c_api_embed)
    endif()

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
        add_dependencies(test_streaming_and_cli voice-transducer vt-offline)
    endif()
endif()
