#pragma once

#include <atomic>
#include <juce_audio_processors/juce_audio_processors.h>

#include "Theme.h"
#include "../Parameters.h"
#include "../dsp/CompressorModule.h"

//==============================================================================
/*
    The compressor's half of the plugin: a transfer curve with a draggable knee
    point, and a gain reduction meter.

    The curve is drawn from CompressorModule::computeGainDb - the same static
    gain law the DSP applies and the tests assert against - rather than from a
    second copy of the maths here. A transfer curve that disagreed with the audio
    would be worse than none at all, and a display is exactly where that kind of
    drift goes unnoticed.

    The meter reads the module's atomic and is the only thing here that touches
    anything the audio thread wrote.
*/
class CompressorDisplay final : public juce::Component,
                                private juce::Timer,
                                private juce::AudioProcessorValueTreeState::Listener
{
public:
    CompressorDisplay (juce::AudioProcessorValueTreeState& stateToUse,
                       const aa::dsp::CompressorModule& compressorToUse);
    ~CompressorDisplay() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;

private:
    void timerCallback() override;
    void parameterChanged (const juce::String&, float) override;

    aa::dsp::CompressorSettings readSettings() const;

    //--- the axes -------------------------------------------------------------
    /** Both axes are dB, both run from -60 to 0, and both share a scale: that is
        what makes the 1:1 diagonal a diagonal, and what lets the eye read the
        distance from it as the amount of compression.
    */
    static constexpr float lowestDb = -60.0f;

    juce::Point<float> kneePointPosition (const aa::dsp::CompressorSettings&) const;

    float dbToX (float decibels) const;
    float xToDb (float x) const;
    float dbToY (float decibels) const;

    void drawGrid (juce::Graphics&) const;
    void drawCurve (juce::Graphics&, const aa::dsp::CompressorSettings&) const;
    void drawKneePoint (juce::Graphics&, const aa::dsp::CompressorSettings&) const;
    void drawMeter (juce::Graphics&) const;

    void setParameter (const char* id, float value);
    void beginGesture (const char* id);
    void endGesture (const char* id);

    juce::AudioProcessorValueTreeState& apvts;
    const aa::dsp::CompressorModule&    compressor;

    juce::Rectangle<float> plotArea;
    juce::Rectangle<float> meterArea;

    /** Set from whichever thread moved a parameter - host automation included -
        and acted on by the timer, which is the only thing that repaints.
    */
    std::atomic<bool> parametersDirty { true };

    /** The meter's own state. The reduction itself is instantaneous, so a peak
        that lasts one block would otherwise be invisible; the hold falls back
        slowly enough to read and fast enough not to lie about the present.
    */
    float displayedGainDb = 0.0f;
    float heldGainDb      = 0.0f;
    int   holdCountdown        = 0;

    //--- dragging the knee point ---------------------------------------------
    bool  dragging          = false;
    float dragStartRatio    = 4.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CompressorDisplay)
};
