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

# The agent layer, listed once. The plugin, AgentTests and ChatProbe all build
# exactly these: a new file here used to mean editing three lists, and forgetting
# the third only showed up when someone next ran ChatProbe.
set(AA_DSP_SOURCES
    Source/dsp/CompressorModule.cpp
    Source/dsp/EqModule.cpp
    Source/dsp/OfflineAnalysis.cpp
    Source/dsp/OfflineChain.cpp
    Source/dsp/SpectrumAnalyser.cpp)

set(AA_AGENT_SOURCES
    Source/agent/Analysis.cpp
    Source/agent/AnthropicWire.cpp
    Source/agent/ApiKeyStore.cpp
    Source/agent/BandAllocator.cpp
    Source/agent/ChatAgent.cpp
    Source/agent/LlmClient.cpp
    Source/agent/Message.cpp
    Source/agent/OpenAiWire.cpp
    Source/agent/Provider.cpp
    Source/agent/SystemPrompt.cpp
    Source/agent/Tools.cpp
    Source/agent/Vocabulary.cpp)

juce_add_plugin(AudioAgents
    COMPANY_NAME                "audio_agents"
    BUNDLE_ID                   "com.audioagents.plugin"
    IS_SYNTH                    FALSE
    NEEDS_MIDI_INPUT            FALSE
    NEEDS_MIDI_OUTPUT           FALSE
    IS_MIDI_EFFECT              FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE      # the chat panel types
    COPY_PLUGIN_AFTER_BUILD     TRUE
    PLUGIN_MANUFACTURER_CODE    Aagt
    PLUGIN_CODE                 Aeq1
    FORMATS                     VST3 Standalone
    PRODUCT_NAME                "audio_agents")

target_sources(AudioAgents PRIVATE
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp
    Source/ApvtsEqAccess.cpp
    Source/Parameters.cpp
    Source/dsp/CaptureBuffer.cpp
    ${AA_DSP_SOURCES}
    Source/ui/BandStrip.cpp
    Source/ui/ChatPanel.cpp
    Source/ui/CompressorDisplay.cpp
    Source/ui/CompressorStrip.cpp
    Source/ui/CurveDisplay.cpp
    Source/ui/SettingsPanel.cpp
    Source/ui/ValueSlider.cpp
    # The agent layer. Compiled into the plugin as of the EqAccess bridge: before
    # it, none of this was in the shipped binary at all.
    ${AA_AGENT_SOURCES})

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

# Every console target has the same shape: sources, the Source include
# directory, the three JUCE defines a console app needs, and the recommended
# flags. The differences are the sources, the modules linked and any extra
# define, which is all a call states.
function(aa_console_app NAME)
    cmake_parse_arguments(APP "" "" "SOURCES;LIBS;DEFINES" ${ARGN})
    juce_add_console_app(${NAME} PRODUCT_NAME "${NAME}")
    target_sources(${NAME} PRIVATE ${APP_SOURCES})
    target_include_directories(${NAME} PRIVATE Source)
    target_compile_definitions(${NAME} PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_STANDALONE_APPLICATION=1
        ${APP_DEFINES})
    target_link_libraries(${NAME}
        PRIVATE ${APP_LIBS}
        PUBLIC  juce::juce_recommended_config_flags
                juce::juce_recommended_warning_flags)
endfunction()

# DSP checks. Biquad.h has no JUCE dependency, so these build and run in
# a couple of seconds without an audio device or a host.
add_executable(BiquadTests Tests/BiquadTests.cpp)
target_include_directories(BiquadTests PRIVATE Source)

# EqModule around the filters: the mix ramp, the sub-block scheme, and when the
# coefficients have to be rebuilt. Needs juce_audio_basics for AudioBuffer and
# SmoothedValue, so it is a console app rather than a bare executable.
aa_console_app(EqTests
    SOURCES Tests/EqTests.cpp Source/dsp/EqModule.cpp
    LIBS    juce::juce_audio_basics)

# The compressor needs juce_audio_basics for the same reason. No FFT, no audio
# device, no host.
aa_console_app(CompressorTests
    SOURCES Tests/CompressorTests.cpp Source/dsp/CompressorModule.cpp
    LIBS    juce::juce_audio_basics)

# The analyser needs juce_dsp for the FFT.
aa_console_app(SpectrumTests
    SOURCES Tests/SpectrumTests.cpp Source/dsp/CaptureBuffer.cpp
            Source/dsp/OfflineAnalysis.cpp Source/dsp/SpectrumAnalyser.cpp
    LIBS    juce::juce_dsp)

# The agent layer: wire format, tool surface, band allocator, the loop against a
# scripted model. Needs juce_core for juce::var and JSON, juce_events for the
# message thread the client delivers on and juce_data_structures for the key
# store's properties file. No audio device, no network and no API key.
aa_console_app(AgentTests
    SOURCES Tests/AgentTests.cpp ${AA_AGENT_SOURCES}
    LIBS    juce::juce_core juce::juce_data_structures juce::juce_events)

# A chat turn without a DAW: real prompt, real tools, real HTTP, fake EQ. Not
# registered with ctest - it talks to a provider, so it is run by hand.
# JUCE_MODAL_LOOPS_PERMITTED gates runDispatchLoopUntil, which is how a console
# app pumps the message thread so the client's reply is delivered without a host.
aa_console_app(ChatProbe
    SOURCES Tests/ChatProbe.cpp ${AA_AGENT_SOURCES}
    LIBS    juce::juce_core juce::juce_data_structures juce::juce_events
    DEFINES JUCE_MODAL_LOOPS_PERMITTED=1)

# The restore battery's metric and oracle (EVAL_PROPOSAL.md): degrade a synthetic
# clip with the plugin's own filters, undo it through the real tool surface, and
# check the score can tell the exact inverse from no move and from a random one.
# Offline, seeded, no key. Links the agent layer because the oracle goes through
# executeTool like a model's call would, and juce_dsp for the FFTs. The battery's
# item declarations are checked as data by the suite.
aa_console_app(RestoreTests
    SOURCES Tests/RestoreTests.cpp Tests/Restore.cpp ${AA_DSP_SOURCES} ${AA_AGENT_SOURCES}
    LIBS    juce::juce_dsp juce::juce_data_structures juce::juce_events
    DEFINES AA_EVAL_ITEMS="${CMAKE_SOURCE_DIR}/eval/items.json")

# Measures a clip on disk the way the agent would hear it: OfflineAnalysis over
# the whole file, printed as JSON. eval/fetch_clips.py --describe shells out to it
# so the corpus is described by the same code that describes it to the model.
# Not a test; nothing to assert.
aa_console_app(ClipDescribe
    SOURCES Tests/ClipDescribe.cpp Source/dsp/OfflineAnalysis.cpp Source/dsp/SpectrumAnalyser.cpp
    LIBS    juce::juce_dsp juce::juce_audio_formats)

enable_testing()
add_test(NAME biquad     COMMAND BiquadTests)
add_test(NAME eq         COMMAND EqTests)
add_test(NAME spectrum   COMMAND SpectrumTests)
add_test(NAME agent      COMMAND AgentTests)
add_test(NAME compressor COMMAND CompressorTests)
add_test(NAME restore    COMMAND RestoreTests)

# Calibration: does a spoken request land in the same place twice, and does it
# point the right way on material with a known defect? Synthesises its own audio,
# measures it with the real OfflineAnalysis and moves it with the real modules, so
# what the model is told is what the plugin would tell it. Talks to a provider and
# costs inference, so - like ChatProbe - it is not registered with ctest.
aa_console_app(CalibrationProbe
    SOURCES Tests/CalibrationProbe.cpp ${AA_DSP_SOURCES} ${AA_AGENT_SOURCES}
    LIBS    juce::juce_dsp juce::juce_data_structures juce::juce_events
    DEFINES JUCE_MODAL_LOOPS_PERMITTED=1)

# The restore battery against a live model: every selected item of
# eval/items.json, degraded, handed to the agent, scored with eval::score, one
# JSON line per run. Two transports - ChatAgent with a key, or the Claude Code
# CLI on a subscription with this executable serving the tools over MCP - and
# one scorer. Costs inference on either, so not registered with ctest.
# AA_SOURCE_DIR gives --items, --clips, --manifest and --out their defaults, so
# the probe can be run from any directory.
aa_console_app(RestoreProbe
    SOURCES Tests/RestoreProbe.cpp Tests/Restore.cpp ${AA_DSP_SOURCES} ${AA_AGENT_SOURCES}
    LIBS    juce::juce_dsp juce::juce_audio_formats juce::juce_cryptography
            juce::juce_data_structures juce::juce_events
    DEFINES JUCE_MODAL_LOOPS_PERMITTED=1 AA_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
