#pragma once

#include <array>
#include <juce_audio_basics/juce_audio_basics.h>

#include "Biquad.h"

namespace aa::dsp
{

/** One band's target settings, as read from the parameter tree. */
struct BandSettings
{
    bool     enabled     = false;
    BandType type        = BandType::bell;
    float    frequencyHz = 1000.0f;
    float    gainDb      = 0.0f;
    float    q           = defaultQ;
};

//==============================================================================
/*
    Eight identical band slots, each of which can be any BandType. Keeping every
    slot general (rather than fixing slot 0 as "the high-pass") is what makes the
    stage-2 band allocator simple: the agent asks for a move in a frequency
    region, and any free slot can serve it.

    Real-time contract: process() never allocates, locks, or logs. Coefficients
    are recomputed once per sub-block and only for bands that are actually
    moving, so a static EQ costs almost nothing while an agent move glides.
*/
class EqModule
{
public:
    static constexpr int numBands     = 8;
    static constexpr int maxChannels  = 2;

    /** Coefficients are refreshed this often while a parameter is in motion.
        32 samples is ~0.7 ms at 44.1 kHz — well below anything audible as a step.
    */
    static constexpr int subBlockSize = 32;

    EqModule();

    void prepare (double sampleRate, int numChannels);
    void reset();

    /** Push a band's target settings. Safe to call every block from the audio
        thread; smoothing is handled internally.
    */
    void setBand (int index, const BandSettings& settings);

    void process (juce::AudioBuffer<float>& buffer);

    /** The default eight-slot layout: everything disabled, so the plugin is
        inaudible until the user (or the agent) touches something.
    */
    /** In the header so the agent layer, which links no DSP, can read the slots'
        home frequencies from the one table rather than a mirror of it.
    */
    static std::array<BandSettings, numBands> defaultLayout()
    {
        return { BandSettings { false, BandType::highPass,     30.0f, 0.0f, defaultQ },
                 BandSettings { false, BandType::lowShelf,    100.0f, 0.0f, defaultQ },
                 BandSettings { false, BandType::bell,        250.0f, 0.0f, 1.0f   },
                 BandSettings { false, BandType::bell,        800.0f, 0.0f, 1.0f   },
                 BandSettings { false, BandType::bell,       2500.0f, 0.0f, 1.0f   },
                 BandSettings { false, BandType::bell,       6000.0f, 0.0f, 1.0f   },
                 BandSettings { false, BandType::highShelf, 10000.0f, 0.0f, defaultQ },
                 BandSettings { false, BandType::lowPass,   18000.0f, 0.0f, defaultQ } };
    }

private:
    struct BandState
    {
        BandSettings target;

        // Frequency smooths multiplicatively so a sweep sounds linear in pitch.
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Multiplicative> frequency;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear>         gainDb;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear>         q;

        // Dry/wet ramp used only to make enable/disable and bypass click-free.
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear>         mix;

        std::array<Biquad, maxChannels> filters;

        bool needsCoefficientUpdate = true;
        bool needsFilterReset       = true;
    };

    std::array<BandState, numBands> bands;

    double sampleRate     = 44100.0;
    int    activeChannels = 2;
};

} // namespace aa::dsp
