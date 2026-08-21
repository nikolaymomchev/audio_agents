#pragma once

#include <array>
#include <juce_audio_processors/juce_audio_processors.h>

#include "Parameters.h"
#include "dsp/EqModule.h"
#include "dsp/SpectrumAnalyser.h"

//==============================================================================
class AudioAgentsProcessor final : public juce::AudioProcessor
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
    std::atomic<float>* outputTrimParameter = nullptr;
    std::atomic<float>* bypassParameter     = nullptr;

    aa::dsp::EqModule          eq;
    aa::dsp::SpectrumAnalyser  analyser;

    /** Untouched copy of the input, kept so bypass can crossfade instead of
        cutting. Sized in prepareToPlay so processBlock never allocates.
    */
    juce::AudioBuffer<float> dryBuffer;

    /** 1 = effect fully in, 0 = fully bypassed. */
    juce::SmoothedValue<float> bypassMix;

    float currentOutputGain = 1.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioAgentsProcessor)
};
