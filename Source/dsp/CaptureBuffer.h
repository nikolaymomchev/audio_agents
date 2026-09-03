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

    /** How much is kept, which is not how much is measured.

        The ring is allocated once at the longest window anyone can ask for and
        never resized: a reader takes as much of it as the analysis window calls
        for, so changing that window is a different read length rather than a
        reallocation. Resizing here would mean freeing a buffer the audio thread
        is writing into, and write() is deliberately not party to the lock that
        makes prepare() and read() safe against each other.

        Thirty seconds is 11 MB at 48 kHz stereo, which is nothing on a desktop
        and buys the window the loudness range measurement wants.
    */
    static constexpr double maximumSeconds = 30.0;

    /** The window measured unless the user says otherwise. Ten seconds is a long
        musical phrase and enough for a spectrum; the statistics that describe how
        a level moves over time want more, which is why it can be changed.
    */
    static constexpr double defaultSeconds = 10.0;

    /** What counts as audio reaching this plugin: -60 dBFS as a magnitude.

        The processor gates capture on it and the chat panel says so in words, and
        those two have to mean the same thing or the panel will claim the plugin
        is deaf while the ring is filling.
    */
    static constexpr float silenceThreshold = 0.001f;

    /** Slack at the end of the ring that is written but never handed out.

        A reader that asks for the whole ring cannot win: the oldest sample it
        copies is the next one the writer will overwrite, so any concurrent write
        invalidates the copy. Keeping half a second in reserve gives the copy room
        to finish while the audio thread carries on.
    */
    static constexpr double guardSeconds = 0.5;

    void prepare (double sampleRate, double seconds = maximumSeconds);

    /** Throws away what is held. Used when capture restarts after a gap, so two
        different takes never end up spliced together in one window.
    */
    void clear();

    //--- audio thread ---------------------------------------------------------
    /** Appends a block. Stores nothing while capture is off - which is what keeps
        a stopped transport from overwriting the take with silence - but always
        notes how loud the block was, so the UI can tell "no audio is reaching this
        plugin" apart from "audio is arriving but the transport says stopped".
    */
    void write (const juce::AudioBuffer<float>&) noexcept;

    /** Driven by the host transport. Turning capture on after it has been off
        clears the buffer, since the audio either side of the gap is not
        continuous.
    */
    void setCapturing (bool shouldCapture) noexcept;

    bool isCapturing() const noexcept { return capturing.load(); }

    /** Peak magnitude of the most recent block, captured or not. */
    float getLastInputMagnitude() const noexcept { return lastInputMagnitude.load(); }

    //--- message thread -------------------------------------------------------
    /** Copies out everything held, oldest sample first. Returns the number of
        samples per channel written into the destination, which is zero when
        nothing has been captured yet.

        maxSamples asks for only the newest part of the window - the UI wants a
        cheap look at what is playing, not the whole ten seconds.
    */
    int read (juce::AudioBuffer<float>& destination, int maxSamples = 0) const;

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

    /** Held by prepare() and by read(), and by nothing on the audio thread.

        prepare() reallocates the ring, and a reader part way through copying out
        of it would be reading freed memory - a sample rate change or a bus
        reconfiguration while a chat turn is measuring. write() is deliberately
        not a party to this: the host does not call prepareToPlay and processBlock
        at the same time, so the audio thread never has to wait for anything.
    */
    mutable juce::CriticalSection allocationLock;

    double sampleRate = 44100.0;
    int    capacity   = 0;   // what is allocated
    int    readable   = 0;   // what a reader may ask for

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
    std::atomic<float>   lastInputMagnitude { 0.0f };
};

} // namespace aa::dsp
