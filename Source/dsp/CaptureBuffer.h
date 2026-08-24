#pragma once

#include <atomic>
#include <vector>

#include <juce_audio_basics/juce_audio_basics.h>

namespace aa::dsp
{

/*
    The last few seconds of audio that actually played, kept so the agent can be
    asked about a track that has already stopped.

    Why a buffer of audio rather than a running meter: a meter only knows what is
    happening now, and by the time someone has stopped the transport and typed a
    sentence, now is silence. This holds the material itself, so the measurement
    can be made later - and made again, through a different EQ curve, without
    anyone having to play the part twice.

    Only pre-EQ audio is stored. Anything post-EQ can be derived by running the
    current curve over it, and a stored post-EQ copy would be stale the moment the
    curve moved.

    Threading: write() is audio thread, lock-free, one memcpy per channel. read()
    is message thread. The two are not synchronised beyond an atomic write index -
    a read that loses the race gets torn audio, so read() checks afterwards and
    retries rather than analysing a splice.
*/
class CaptureBuffer
{
public:
    static constexpr int numChannels = 2;

    /** Ten seconds is a long musical phrase and 3.8 MB at 48 kHz. */
    static constexpr double defaultSeconds = 10.0;

    void prepare (double sampleRate, double seconds = defaultSeconds);

    /** Throws away what is held. Used when capture restarts after a gap, so two
        different takes never end up spliced together in one window.
    */
    void clear();

    //--- audio thread ---------------------------------------------------------
    /** Appends a block. Does nothing while capture is off, which is what keeps a
        stopped transport from overwriting the take with silence.
    */
    void write (const juce::AudioBuffer<float>&) noexcept;

    /** Driven by the host transport. Turning capture on after it has been off
        clears the buffer, since the audio either side of the gap is not
        continuous.
    */
    void setCapturing (bool shouldCapture) noexcept;

    bool isCapturing() const noexcept { return capturing.load(); }

    //--- message thread -------------------------------------------------------
    /** Copies out everything held, oldest sample first. Returns the number of
        samples per channel written into the destination, which is zero when
        nothing has been captured yet.
    */
    int read (juce::AudioBuffer<float>& destination) const;

    /** How much audio is held, in samples per channel. */
    int getNumSamplesHeld() const noexcept;

    /** How long ago the last sample went in. Zero while capture is running; this
        is what lets the model be told that a measurement describes a part that
        played two minutes ago rather than the one playing now.
    */
    float getSecondsSinceLastWrite() const noexcept;

    double getSampleRate() const noexcept { return sampleRate; }

private:
    juce::AudioBuffer<float> ring;

    double sampleRate = 44100.0;
    int    capacity   = 0;

    /** Total samples ever written; the ring position is this modulo capacity.
        Monotonic so a reader can tell whether it was overtaken mid-copy.
    */
    std::atomic<int64_t> samplesWritten { 0 };
    std::atomic<bool>    capturing      { false };

    /** Stamped by the audio thread. Reading the millisecond counter is a couple
        of instructions and no allocation, which is cheap enough to do per block.
    */
    std::atomic<juce::uint32> lastWriteMs { 0 };
    std::atomic<bool>    clearRequested { false };
};

} // namespace aa::dsp
