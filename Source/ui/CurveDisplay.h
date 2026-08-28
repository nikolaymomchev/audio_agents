#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <juce_audio_processors/juce_audio_processors.h>

#include "Theme.h"
#include "../Parameters.h"
#include "../dsp/EqModule.h"
#include "../dsp/SpectrumAnalyser.h"

//==============================================================================
/*
    The EQ curve: log frequency axis, linear dB axis, one draggable node per band.

    Magnitude is computed here from parameter values via BiquadCoefficients, so
    this component never touches the audio thread's filter state — no locking and
    nothing shared but the parameter tree itself.
*/
class CurveDisplay final : public juce::Component,
                           private juce::Timer,
                           private juce::AudioProcessorValueTreeState::Listener
{
public:
    CurveDisplay (juce::AudioProcessorValueTreeState& stateToUse,
                  const juce::AudioProcessor& processorToUse,
                  aa::dsp::SpectrumAnalyser& analyserToUse);
    ~CurveDisplay() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    /** Fired when the user selects a band, for the numeric strip to follow. */
    std::function<void (int)> onBandSelected;

    int getSelectedBand() const noexcept { return selectedBand; }

private:
    //==========================================================================
    struct BandSnapshot
    {
        bool             enabled = false;
        aa::dsp::BandType type    = aa::dsp::BandType::bell;
        float            frequency = 1000.0f;
        float            gainDb    = 0.0f;
        float            q         = 0.707f;
    };

    void timerCallback() override;
    void parameterChanged (const juce::String&, float) override;

    //==========================================================================
    float frequencyToX (float frequencyHz) const;
    float xToFrequency (float x) const;
    float decibelsToY (float decibels) const;
    float yToDecibels (float y) const;

    /** The spectrum has its own vertical scale in dBFS, mapped onto the same
        rectangle as the EQ curve's +/-18 dB.
    */
    float spectrumDbToY (float levelDb) const;

    BandSnapshot readBand (int index) const;
    juce::Point<float> nodePosition (const BandSnapshot&) const;
    int findBandAt (juce::Point<float> position) const;
    int findFreeBandNear (float frequencyHz) const;

    void setBandParameter (int band, const char* suffix, float value);
    void beginGesture (int band, const char* suffix);
    void endGesture (int band, const char* suffix);

    void showTypeMenuFor (int band);
    void drawSpectrum (juce::Graphics&) const;
    void drawGrid (juce::Graphics&) const;
    void drawCurves (juce::Graphics&) const;
    void drawNodes (juce::Graphics&) const;
    void drawEmptyStateHint (juce::Graphics&) const;

    bool anyBandEnabled() const;

    //==========================================================================
    juce::AudioProcessorValueTreeState& apvts;
    const juce::AudioProcessor& processor;
    aa::dsp::SpectrumAnalyser& analyser;

    std::array<aa::params::BandParameterCache, aa::dsp::EqModule::numBands> bandParameters;

    juce::Rectangle<float> plotArea;
    std::atomic<bool> parametersDirty { true };

    /** The processor drains the analyser now, so the display watches its frame
        count instead of doing the arithmetic itself.
    */
    int lastFrameCount = -1;

    int selectedBand = -1;
    int draggingBand = -1;
    int hoveredBand  = -1;

    static constexpr float minFrequency = 20.0f;
    static constexpr float maxFrequency = 20000.0f;
    static constexpr float rangeDb      = 18.0f;
    static constexpr float nodeRadius   = 6.0f;
    static constexpr float grabRadius   = 12.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CurveDisplay)
};
