#pragma once

#include <array>
#include <atomic>

#include <juce_audio_basics/juce_audio_basics.h>

#include "Biquad.h"

namespace aa::dsp
{

/** Which side of the threshold the processor acts on.

    Together with a ratio that is allowed to fall below 1:1 this covers all four
    dynamics quadrants with two numbers rather than a mode switch per processor:

      loud  + ratio > 1   compressor        - pulls peaks down
      loud  + ratio < 1   upward expander   - pushes peaks further up
      quiet + ratio > 1   expander / gate   - pushes quiet parts further down
      quiet + ratio < 1   upward compressor - lifts quiet parts up
*/
enum class DynamicsTarget
{
    loud = 0,   ///< everything above the threshold
    quiet       ///< everything below it
};

/** One dynamics processor's settings, as read from the parameter tree.

    Times are the one-pole time constants themselves - the point at which the
    envelope has covered about 63% of the distance - rather than a 10-90% figure.
    The distinction matters when comparing against another compressor's markings,
    and it is the convention the tests assert against.
*/
/** The range of each setting, which the parameter layout and the tool's
    argument check both enforce. One table so a number cannot be accepted by
    one and refused by the other.
*/
namespace dynamicsLimits
{
    constexpr float thresholdDb[2]   = { -60.0f,    0.0f };
    constexpr float ratio[2]         = {   0.1f,   20.0f };
    constexpr float attackMs[2]      = {   0.1f,  200.0f };
    constexpr float releaseMs[2]     = {   5.0f, 2000.0f };
    constexpr float kneeDb[2]        = {   0.0f,   24.0f };
    constexpr float makeupDb[2]      = { -12.0f,   24.0f };
    constexpr float rangeDb[2]       = {   0.0f,   60.0f };
    constexpr float sidechainHpHz[2] = {  20.0f,  500.0f };   ///< 0 is off, outside the range on purpose
}

struct CompressorSettings
{
    bool  enabled       = false;
    float thresholdDb   = -18.0f;
    float ratio         = 4.0f;
    float attackMs      = 10.0f;
    float releaseMs     = 100.0f;
    float kneeDb        = 6.0f;
    float makeupDb      = 0.0f;

    /** Which side of the threshold is processed. */
    DynamicsTarget actsOn = DynamicsTarget::loud;

    /** How far the gain is ever allowed to move, in dB, in either direction.

        A downward expander without this is a hard gate: below the threshold the
        law runs away to the detector floor and takes every tail and room sound
        with it. The maximum is deliberately large enough to be "no limit" for
        compression, so it changes nothing for settings that predate it.
    */
    float rangeDb = 60.0f;

    /** Detector-only high-pass. Zero means off; the audio path never sees it. */
    float sidechainHpHz = 0.0f;
};

//==============================================================================
/*
    A feedforward dynamics processor with a soft knee and a program-dependent
    release. Compressor, expander, gate, upward compressor or upward expander,
    depending on `actsOn` and whether the ratio is above or below 1:1 - one gain
    law rather than a mode switch per processor, so there is one thing to explain
    to the user, to the model and to the tests.

    Feedforward, not feedback: the detector reads the input, so the gain law is
    exactly the one the transfer curve draws and the one the tests can predict.
    A feedback design would sound smoother and be impossible to state in a
    sentence to a language model, which is the wrong trade for this product.

    The detector is **stereo-linked** - one gain change, computed from the
    louder channel and applied to both. Independent per-channel compression pulls
    the image toward whichever side is quieter, which is a defect rather than a
    feature on a plugin meant to go on any track.

    Real-time contract, same as EqModule: process() never allocates, locks, or
    logs. The gain computer runs per sample because that is what a compressor is;
    everything derived from the settings is recomputed once per sub-block.
*/
class CompressorModule
{
public:
    static constexpr int maxChannels  = 2;

    /** Settings-derived values are refreshed this often. 32 samples is ~0.7 ms at
        44.1 kHz, well below anything audible as a step in the gain law.
    */
    static constexpr int subBlockSize = 32;

    /** Below this the detector is treated as silence, so a gap in the audio does
        not send the gain computer chasing a -300 dB input.
    */
    static constexpr float detectorFloorDb = -100.0f;

    CompressorModule() = default;

    void prepare (double sampleRate, int numChannels);
    void reset();

    /** Push the current settings. Safe to call every block from the audio thread;
        the values that would click are smoothed internally.
    */
    void setSettings (const CompressorSettings& settings);

    void process (juce::AudioBuffer<float>& buffer);

    /** The largest gain change applied during the last processed block, in dB:
        negative when the processor is pulling the signal down, positive when it is
        pushing it up. For the meter, and for saying what the processor is doing.
    */
    float getGainChangeDb() const noexcept { return lastGainChangeDb.load (std::memory_order_relaxed); }

    //==========================================================================
    /** The static gain law: the gain a steady input of this level receives, with
        no time constants involved. Negative is a reduction, positive a boost.

        Shared deliberately - the transfer curve draws it, the tests assert against
        it, and the offline analysis uses it to answer what a setting would do
        before it is committed. One definition, so those three cannot disagree.
    */
    static float computeGainDb (float inputDb, const CompressorSettings& settings);

private:
    void updateDerivedValues();

    CompressorSettings target;

    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> thresholdDb;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> makeupGain;

    /** Dry/wet ramp, used only to keep enable and disable click-free. */
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> mix;

    std::array<Biquad, maxChannels> sidechainFilters;
    bool  sidechainActive         = false;
    float sidechainFrequencyHz    = 0.0f;
    bool  needsSidechainUpdate    = true;

    /** The envelope, in dB of reduction: zero is open, negative is working. */
    float currentGainDb = 0.0f;

    /** A slow average of how hard it has been working, which is what makes the
        release program-dependent: a click lets go quickly, a sustained note that
        has held the gain down for a second lets go slowly. Without it a
        compressor set fast enough to catch transients breathes audibly on
        anything sustained.
    */
    float sustainDb = 0.0f;

    float attackCoefficient  = 1.0f;
    float releaseCoefficient = 1.0f;
    float sustainCoefficient = 1.0f;

    std::atomic<float> lastGainChangeDb { 0.0f };

    double sampleRate     = 44100.0;
    int    activeChannels = 2;
};

} // namespace aa::dsp
