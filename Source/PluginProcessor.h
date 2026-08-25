#pragma once

#include <array>
#include <juce_audio_processors/juce_audio_processors.h>

#include "ApvtsEqAccess.h"
#include "Parameters.h"
#include "agent/ChatAgent.h"
#include "dsp/CompressorModule.h"
#include "dsp/EqModule.h"
#include "dsp/CaptureBuffer.h"
#include "dsp/SpectrumAnalyser.h"

//==============================================================================
class AudioAgentsProcessor final : public juce::AudioProcessor,
                                   private juce::Timer
{
public:
    AudioAgentsProcessor();
    ~AudioAgentsProcessor() override = default;

    //==========================================================================
    void prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    //==========================================================================
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override                          { return true; }

    const juce::String getName() const override              { return "audio_agents"; }
    bool acceptsMidi() const override                        { return false; }
    bool producesMidi() const override                       { return false; }
    bool isMidiEffect() const override                       { return false; }
    double getTailLengthSeconds() const override             { return 0.0; }

    int getNumPrograms() override                            { return 1; }
    int getCurrentProgram() override                         { return 0; }
    void setCurrentProgram (int) override                    {}
    const juce::String getProgramName (int) override         { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    //==========================================================================
    juce::AudioProcessorValueTreeState apvts;

    /** Measured after the EQ, so it shows what is actually leaving the plugin. */
    aa::dsp::SpectrumAnalyser& getAnalyser() noexcept { return analyser; }

    /** The conversation. Lives here rather than in the editor so that closing the
        plugin window does not abandon a turn in flight or lose the transcript.
    */
    aa::agent::ChatAgent& getAgent() noexcept { return agent; }

    /** Exposed for the undo/A-B controls, which need to know whether there is
        anything to undo.
    */
    aa::ApvtsEqAccess& getEqAccess() noexcept { return eqAccess; }

    /** For the transfer curve and the gain reduction meter. Const: the display
        reads what it is doing and never sets anything on it - settings reach the
        module through the parameter tree like everything else.
    */
    const aa::dsp::CompressorModule& getCompressor() const noexcept { return compressor; }

private:
    /** Raw atomic pointers, cached once, so the audio thread never does a
        string lookup in the parameter tree.
    */
    struct BandParameters
    {
        std::atomic<float>* enabled   = nullptr;
        std::atomic<float>* type      = nullptr;
        std::atomic<float>* frequency = nullptr;
        std::atomic<float>* gain      = nullptr;
        std::atomic<float>* q         = nullptr;
    };

    std::array<BandParameters, aa::dsp::EqModule::numBands> bandParameters;
    struct CompressorParameters
    {
        std::atomic<float>* enabled     = nullptr;
        std::atomic<float>* threshold   = nullptr;
        std::atomic<float>* ratio       = nullptr;
        std::atomic<float>* attack      = nullptr;
        std::atomic<float>* release     = nullptr;
        std::atomic<float>* knee        = nullptr;
        std::atomic<float>* makeup      = nullptr;
        std::atomic<float>* sidechainHp = nullptr;
    };

    CompressorParameters compressorParameters;

    std::atomic<float>* outputTrimParameter = nullptr;
    std::atomic<float>* bypassParameter     = nullptr;

    /** Drains the display's analyser on the message thread, thirty times a second,
        open window or not. The audio thread only ever fills its FIFO.
    */
    void timerCallback() override;

    aa::dsp::EqModule          eq;
    aa::dsp::CompressorModule  compressor;
    aa::dsp::SpectrumAnalyser  analyser;

    /** The last ten seconds of audio that actually played, pre-EQ. Everything the
        agent is told is measured from this rather than from the meter above, so a
        stopped transport does not make the plugin deaf.
    */
    aa::dsp::CaptureBuffer     capture;

    /* Declared after apvts, which is what they are built on: members initialise in
       declaration order, and both of these take a reference to it. */
    aa::ApvtsEqAccess    eqAccess { apvts, capture };
    aa::agent::ChatAgent agent    { eqAccess.toolContext() };

    /** Untouched copy of the input, kept so bypass can crossfade instead of
        cutting. Sized in prepareToPlay so processBlock never allocates.
    */
    juce::AudioBuffer<float> dryBuffer;

    /** 1 = effect fully in, 0 = fully bypassed. */
    juce::SmoothedValue<float> bypassMix;

    float currentOutputGain = 1.0f;

    /** How long the input has been quiet. Capture continues for a second past
        that, so a rest in the music does not end the take.
    */
    int silentSamples = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioAgentsProcessor)
};
