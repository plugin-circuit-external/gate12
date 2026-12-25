# GATE-12 as a WCLAP, see circuit-forge/cmake/circuit-forge.cmake for the two configurations. It needs no submodules.
cmake_minimum_required(VERSION 3.25)
project(gate12-wclap VERSION 1.3.3 LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CIRCUIT_FORGE "${CMAKE_CURRENT_LIST_DIR}/../../circuit-forge" CACHE PATH "circuit-forge checkout")

# The original also sends MIDI, which the kit can't
set(CIRCUIT_FORGE_JUCE_DEFINITIONS
    JucePlugin_Name="GATE-12" JucePlugin_Desc="GATE-12" JucePlugin_Manufacturer="Tilr"
    JucePlugin_VersionString="${PROJECT_VERSION}" JucePlugin_IsSynth=0 JucePlugin_WantsMidiInput=1
    JucePlugin_ProducesMidiOutput=0 JucePlugin_IsMidiEffect=0 JucePlugin_EditorRequiresKeyboardFocus=0)
include("${CIRCUIT_FORGE}/cmake/circuit-forge-juce.cmake")

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
set(SRC "${ROOT}/src")
set(BUNDLE "${CMAKE_BINARY_DIR}/gate12.wclap")
circuit_forge_binary_data(BINARY_DATA BinaryData "${ROOT}/resources/Ubuntu-Medium.ttf")

# The sequencer is part of the processor
file(GLOB DSP_SOURCES "${SRC}/dsp/*.cpp")
add_library(gate12_processor OBJECT "${SRC}/PluginProcessor.cpp" "${SRC}/ui/Sequencer.cpp" ${DSP_SOURCES} ${BINARY_DATA})
target_include_directories(gate12_processor PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/shim"
    "${CMAKE_CURRENT_BINARY_DIR}/generated" "${SRC}")
target_compile_definitions(gate12_processor PUBLIC PROJECT_VERSION="${PROJECT_VERSION}"
    $<$<NOT:$<STREQUAL:${CIRCUIT_FORGE_VARIANT},editor>>:GATE12_HEADLESS=1>)
target_compile_options(gate12_processor PRIVATE -w)
target_link_libraries(gate12_processor PUBLIC circuit_forge_juce)

if(CIRCUIT_FORGE_VARIANT STREQUAL "editor")
    file(GLOB UI_SOURCES "${SRC}/ui/*.cpp")
    list(FILTER UI_SOURCES EXCLUDE REGEX "/Sequencer\\.cpp$")
    set(FONTS "${CIRCUIT_FORGE}/.toolchains/fonts/DejaVuSans.ttf" "${CIRCUIT_FORGE}/.toolchains/fonts/DejaVuSans-Bold.ttf")
    circuit_forge_binary_data(WEB_FONTS WebFonts ${FONTS})
    add_executable(gate12_editor editor.cpp "${SRC}/PluginEditor.cpp" "${SRC}/utils/PatternManager.cpp" ${UI_SOURCES} ${WEB_FONTS})
    target_compile_options(gate12_editor PRIVATE -w)
    target_link_libraries(gate12_editor PRIVATE gate12_processor)
    circuit_forge_editor(gate12_editor BUNDLE "${BUNDLE}" PAGE "${CMAKE_CURRENT_LIST_DIR}/index.html")
else()
    add_executable(gate12_module module.cpp pattern_files.cpp "${CIRCUIT_FORGE}/modules/wclap_juce/plugin.cpp")
    target_link_libraries(gate12_module PRIVATE gate12_processor)
    circuit_forge_module(gate12_module BUNDLE "${BUNDLE}")
    add_custom_command(TARGET gate12_module POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy "${ROOT}/LICENSE" "${BUNDLE}/LICENSE" VERBATIM)
endif()
