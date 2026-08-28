#include "CaptureBuffer.h"

#include <algorithm>

namespace aa::dsp
{

void CaptureBuffer::prepare (double newSampleRate, double seconds)
{
    const juce::ScopedLock lock (allocationLock);

    sampleRate = newSampleRate > 0.0 ? newSampleRate : 44100.0;
    readable   = juce::jmax (1, static_cast<int> (sampleRate * seconds));
    capacity   = readable + juce::jmax (1, static_cast<int> (sampleRate * guardSeconds));

    ring.setSize (numChannels, capacity, false, true, true);

    clear();
}

void CaptureBuffer::clear()
{
    ring.clear();
    samplesWritten.store (0);
}

//==============================================================================
void CaptureBuffer::setCapturing (bool shouldCapture) noexcept
{
    const auto was = capturing.exchange (shouldCapture);

    // Starting again after a stop: the old audio and the new audio did not
    // happen next to each other, and analysing across the join would measure a
    // transition that never played.
    if (shouldCapture && ! was)
        clearRequested.store (true);
}

void CaptureBuffer::write (const juce::AudioBuffer<float>& source) noexcept
{
    // Noted before the gate, so a silent input and a stopped transport are
    // distinguishable from the outside.
    if (source.getNumSamples() > 0 && source.getNumChannels() > 0)
        lastInputMagnitude.store (source.getMagnitude (0, source.getNumSamples()));

    if (! capturing.load() || capacity <= 0)
        return;

    // Deferred to the audio thread so the ring is only ever mutated from here.
    if (clearRequested.exchange (false))
    {
        ring.clear();
        samplesWritten.store (0);
    }

    const auto numSamples = source.getNumSamples();

    if (numSamples <= 0)
        return;

    const auto sourceChannels = source.getNumChannels();

    if (sourceChannels <= 0)
        return;

    auto position = static_cast<int> (samplesWritten.load() % capacity);
    int  offset   = 0;
    auto remaining = numSamples;

    while (remaining > 0)
    {
        const auto chunk = std::min (remaining, capacity - position);

        for (int channel = 0; channel < numChannels; ++channel)
        {
            // A mono source feeds both sides rather than leaving one silent,
            // which would read as a 3 dB level drop and a hard-panned image.
            const auto sourceChannel = std::min (channel, sourceChannels - 1);

            ring.copyFrom (channel, position, source, sourceChannel, offset, chunk);
        }

        position  = (position + chunk) % capacity;
        offset   += chunk;
        remaining -= chunk;
    }

    samplesWritten.fetch_add (numSamples);
    lastWriteMs.store (juce::Time::getMillisecondCounter());
}

//==============================================================================
float CaptureBuffer::getSecondsSinceLastWrite() const noexcept
{
    const auto stamp = lastWriteMs.load();

    if (stamp == 0)
        return 0.0f;

    const auto now = juce::Time::getMillisecondCounter();

    return now > stamp ? static_cast<float> (now - stamp) * 0.001f : 0.0f;
}

int CaptureBuffer::getNumSamplesHeld() const noexcept
{
    return static_cast<int> (std::min<int64_t> (samplesWritten.load(), readable));
}

int CaptureBuffer::read (juce::AudioBuffer<float>& destination, int maxSamples) const
{
    const juce::ScopedLock lock (allocationLock);

    if (capacity <= 0)
        return 0;

    /*
        Two attempts, then give up and report nothing. The reader never asks for
        the whole ring - guardSeconds of it is held back precisely so the writer
        can advance during the copy - so losing twice means half a second of audio
        went past while copying ten, which is not a machine this plugin can help.
    */
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        const auto before = samplesWritten.load();
        auto held = static_cast<int> (std::min<int64_t> (before, readable));

        if (maxSamples > 0)
            held = std::min (held, maxSamples);

        if (held <= 0)
            return 0;

        destination.setSize (numChannels, held, false, false, true);

        const auto start = static_cast<int> ((before - held) % capacity);
        const auto first = std::min (held, capacity - start);

        for (int channel = 0; channel < numChannels; ++channel)
        {
            destination.copyFrom (channel, 0, ring, channel, start, first);

            if (held > first)
                destination.copyFrom (channel, first, ring, channel, 0, held - first);
        }

        // If the writer has not lapped the oldest sample we just copied, the
        // window is contiguous audio rather than a splice of two passes.
        if (samplesWritten.load() - before < capacity - held + 1)
            return held;
    }

    return 0;
}

} // namespace aa::dsp
