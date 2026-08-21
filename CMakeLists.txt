cmake_minimum_required(VERSION 3.22)

project(audio_agents VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# JUCE is fetched automatically; no manual download or submodule needed.
# Bump GIT_TAG to move to a newer JUCE release.
include(FetchContent)
FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG        8.0.4
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(JUCE)

# JUCE's default post-build install path on Windows is
# "C:/Program Files/Common Files/VST3", which needs elevation and fails an
# ordinary build. Use the per-user location from the VST3 spec instead.
# Override with -DAUDIO_AGENTS_VST3_COPY_DIR=... if your DAW scans elsewhere.
if (WIN32 AND NOT DEFINED AUDIO_AGENTS_VST3_COPY_DIR)
    set(AUDIO_AGENTS_VST3_COPY_DIR "$ENV{LOCALAPPDATA}/Programs/Common/VST3")
endif()

if (DEFINED AUDIO_AGENTS_VST3_COPY_DIR)
    file(MAKE_DIRECTORY "${AUDIO_AGENTS_VST3_COPY_DIR}")
    set_property(GLOBAL PROPERTY JUCE_VST3_COPY_DIR "${AUDIO_AGENTS_VST3_COPY_DIR}")
    message(STATUS "VST3 will be installed to: ${AUDIO_AGENTS_VST3_COPY_DIR}")
endif()

juce_add_plugin(AudioAgents
    COMPANY_NAME                "audio_agents"
    BUNDLE_ID                   "com.audioagents.plugin"
    IS_SYNTH                    FALSE
    NEEDS_MIDI_INPUT            FALSE
    NEEDS_MIDI_OUTPUT           FALSE
    IS_MIDI_EFFECT              FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE      # the chat panel will need this in stage 2
    COPY_PLUGIN_AFTER_BUILD     TRUE
    PLUGIN_MANUFACTURER_CODE    Aagt
    PLUGIN_CODE                 Aeq1
    FORMATS                     VST3 Standalone
    PRODUCT_NAME                "audio_agents")

target_sources(AudioAgents PRIVATE
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp
    Source/Parameters.cpp
    Source/dsp/EqModule.cpp
    Source/dsp/SpectrumAnalyser.cpp
    Source/ui/BandStrip.cpp
    Source/ui/CurveDisplay.cpp)

target_include_directories(AudioAgents PRIVATE Source)

target_compile_definitions(AudioAgents PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(AudioAgents
    PRIVATE
        juce::juce_audio_utils
        juce::juce_dsp
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)

# DSP checks. Biquad.h has no JUCE dependency, so these build and run in
# a couple of seconds without an audio device or a host.
add_executable(BiquadTests Tests/BiquadTests.cpp)
target_include_directories(BiquadTests PRIVATE Source)

# The analyser needs juce_dsp for the FFT, so it is a JUCE console app rather
# than a bare executable.
juce_add_console_app(SpectrumTests PRODUCT_NAME "SpectrumTests")
target_sources(SpectrumTests PRIVATE
    Tests/SpectrumTests.cpp
    Source/dsp/SpectrumAnalyser.cpp)
target_include_directories(SpectrumTests PRIVATE Source)
target_compile_definitions(SpectrumTests PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_STANDALONE_APPLICATION=1)
target_link_libraries(SpectrumTests
    PRIVATE juce::juce_dsp
    PUBLIC  juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags)

# The agent layer: wire format, tool surface, band allocator. Needs juce_core for
# juce::var and JSON, but no audio device, no network and no API key.
juce_add_console_app(AgentTests PRODUCT_NAME "AgentTests")
target_sources(AgentTests PRIVATE
    Tests/AgentTests.cpp
    Source/agent/BandAllocator.cpp
    Source/agent/Message.cpp
    Source/agent/Tools.cpp)
target_include_directories(AgentTests PRIVATE Source)
target_compile_definitions(AgentTests PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_STANDALONE_APPLICATION=1)
target_link_libraries(AgentTests
    PRIVATE juce::juce_core
    PUBLIC  juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags)

enable_testing()
add_test(NAME biquad   COMMAND BiquadTests)
add_test(NAME spectrum COMMAND SpectrumTests)
add_test(NAME agent    COMMAND AgentTests)
