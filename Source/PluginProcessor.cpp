#include "PluginProcessor.h"

#include "PluginEditor.h"

//==============================================================================
AudioAgentsProcessor::AudioAgentsProcessor()
    : juce::AudioProcessor (BusesProperties()
                                .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                                .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PARAMETERS", aa::params::createLayout())
{
    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
    {
        auto& cached = bandParameters[static_cast<size_t> (band)];

        cached.enabled   = apvts.getRawParameterValue (aa::params::bandId (band, "enabled"));
        cached.type      = apvts.getRawParameterValue (aa::params::bandId (band, "type"));
        cached.frequency = apvts.getRawParameterValue (aa::params::bandId (band, "freq"));
        cached.gain      = apvts.getRawParameterValue (aa::params::bandId (band, "gain"));
        cached.q         = apvts.getRawParameterValue (aa::params::bandId (band, "q"));
    }

    outputTrimParameter = apvts.getRawParameterValue (aa::params::outputTrimId);
    bypassParameter     = apvts.getRawParameterValue (aa::params::bypassId);

    // The analysers are drained here rather than by the editor, so the agent can
    // be asked what the track sounds like with the window shut.
    startTimerHz (30);
}

void AudioAgentsProcessor::timerCallback()
{
    analyser.update();
}

//==============================================================================
void AudioAgentsProcessor::prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock)
{
    eq.prepare (sampleRate, getTotalNumOutputChannels());
    analyser.prepare (sampleRate);
    capture.prepare (sampleRate);

    dryBuffer.setSize (juce::jmax (1, getTotalNumOutputChannels()),
                       juce::jmax (1, maximumExpectedSamplesPerBlock),
                       false, false, true);

    bypassMix.reset (sampleRate, 0.02);
    bypassMix.setCurrentAndTargetValue (bypassParameter->load() > 0.5f ? 0.0f : 1.0f);

    currentOutputGain = juce::Decibels::decibelsToGain (outputTrimParameter->load());
}

void AudioAgentsProcessor::releaseResources()
{
    eq.reset();
}

bool AudioAgentsProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto& output = layouts.getMainOutputChannelSet();

    // Mono and stereo only: this plugin is meant to go on any ordinary track.
    if (output != juce::AudioChannelSet::mono() && output != juce::AudioChannelSet::stereo())
        return false;

    return output == layouts.getMainInputChannelSet();
}

void AudioAgentsProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    for (int channel = getTotalNumInputChannels(); channel < getTotalNumOutputChannels(); ++channel)
        buffer.clear (channel, 0, buffer.getNumSamples());

    const auto numSamples  = buffer.getNumSamples();
    const auto numChannels = buffer.getNumChannels();

    /*
        Capture is gated on the host transport, not on the level of the signal.

        The callback keeps running whether or not the transport is rolling: some
        hosts hand us buffers of zeros, some suspend after a while, and Cubase
        waits twelve seconds before it does - by which time a ten second buffer
        has already eaten itself. A level gate cannot tell zeros from the room
        tone of a monitored input, so the only reliable answer is the one the host
        already knows.

        No playhead means the standalone build, where there is no transport and
        whatever arrives at the input is the take.
    */
    auto shouldCapture = true;

    if (wrapperType == wrapperType_Standalone)
    {
        /*
            The standalone has no transport to ask. JUCE's AudioProcessorPlayer
            does install a playhead, but it only fills in host time and sample
            count - isPlaying is never set, so asking it would mean never
            capturing anything at all.

            Here the input is the take, so signal is the only available answer.
            The hold-off matters: without it a gap between phrases would stop
            capture, and starting again clears the buffer, so a rest in the music
            would throw the take away.
        */
        constexpr float silenceThreshold = 0.001f;   // -60 dBFS

        if (buffer.getMagnitude (0, numSamples) > silenceThreshold)
            silentSamples = 0;
        else
            silentSamples += numSamples;

        shouldCapture = static_cast<double> (silentSamples) < getSampleRate();
    }
    else if (auto* playHead = getPlayHead())
    {
        if (const auto position = playHead->getPosition())
            shouldCapture = position->getIsPlaying();
    }

    capture.setCapturing (shouldCapture);

    // Pre-EQ, before anything touches it. What leaves the plugin is derived from
    // this by running the curve over it; a stored copy of the output would be
    // stale the moment a band moved.
    capture.write (buffer);

    bypassMix.setTargetValue (bypassParameter->load() > 0.5f ? 0.0f : 1.0f);

    if (bypassMix.getCurrentValue() <= 0.0f && ! bypassMix.isSmoothing())
    {
        // Settled into bypass: pass through untouched. Leaving the gain at unity
        // means the first block after un-bypassing ramps from 1.0 rather than
        // jumping.
        currentOutputGain = 1.0f;
        analyser.pushBuffer (buffer);
        return;
    }

    const bool crossfading = bypassMix.isSmoothing();

    if (crossfading)
        for (int channel = 0; channel < numChannels; ++channel)
            dryBuffer.copyFrom (channel, 0, buffer, channel, 0, numSamples);

    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
    {
        const auto& cached = bandParameters[static_cast<size_t> (band)];

        aa::dsp::BandSettings settings;
        settings.enabled     = cached.enabled->load() > 0.5f;
        settings.type        = static_cast<aa::dsp::BandType> (
                                   juce::jlimit (0,
                                                 static_cast<int> (aa::dsp::BandType::numTypes) - 1,
                                                 juce::roundToInt (cached.type->load())));
        settings.frequencyHz = cached.frequency->load();
        settings.gainDb      = cached.gain->load();
        settings.q           = cached.q->load();

        eq.setBand (band, settings);
    }

    eq.process (buffer);

    const auto startGain  = currentOutputGain;
    const auto targetGain = juce::Decibels::decibelsToGain (outputTrimParameter->load());

    currentOutputGain = targetGain;

    if (juce::approximatelyEqual (startGain, targetGain))
    {
        if (! juce::approximatelyEqual (targetGain, 1.0f))
            buffer.applyGain (targetGain);
    }
    else
    {
        buffer.applyGainRamp (0, numSamples, startGain, targetGain);
    }

    if (crossfading)
    {
        for (int channel = 0; channel < numChannels; ++channel)
        {
            auto* wet = buffer.getWritePointer (channel);
            const auto* dry = dryBuffer.getReadPointer (channel);

            // Each channel walks the same ramp, so copy it and advance the
            // shared one once at the end.
            auto ramp = bypassMix;

            for (int i = 0; i < numSamples; ++i)
                wet[i] = dry[i] + ramp.getNextValue() * (wet[i] - dry[i]);
        }
    }

    bypassMix.skip (numSamples);

    analyser.pushBuffer (buffer);
}

//==============================================================================
juce::AudioProcessorEditor* AudioAgentsProcessor::createEditor()
{
    return new AudioAgentsEditor (*this);
}

namespace
{
    /** The agent's half of the session, carried alongside the parameter tree as a
        child element holding one JSON string. A child rather than an attribute
        because the transcript is long, and JSON rather than a ValueTree because
        ChatAgent already speaks var everywhere else.
    */
    const juce::Identifier agentStateTag { "AGENT" };
}

void AudioAgentsProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    if (auto xml = apvts.copyState().createXml())
    {
        // Transcript, move chips, track description, provider and model - but no
        // key. This block lands in the DAW project file, and project files get
        // mailed to collaborators.
        xml->createNewChildElement (agentStateTag)
           ->addTextElement (juce::JSON::toString (agent.toState()));

        copyXmlToBinary (*xml, destData);
    }
}

void AudioAgentsProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
    {
        if (xml->hasTagName (apvts.state.getType()))
        {
            // Lifted out before the tree reaches the APVTS, which would otherwise
            // carry a stray child around and write it back out twice.
            juce::var agentState;

            if (auto* agentXml = xml->getChildByName (agentStateTag))
            {
                agentState = juce::JSON::parse (agentXml->getAllSubText());
                xml->removeChildElement (agentXml, true);
            }

            apvts.replaceState (juce::ValueTree::fromXml (*xml));

            // The undo snapshots describe the session that was open a moment ago.
            // Keeping them would let "undo that" restore a curve from a different
            // project entirely.
            eqAccess.clearUndoHistory();
            eqAccess.clearComparisonState();

            // Absent in projects saved before the transcript was part of state, and
            // in a host handing us a bare parameter tree. Both leave the agent as
            // it is rather than wiping a conversation that is already open.
            if (agentState.isObject())
                agent.fromState (agentState);
        }
    }
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new AudioAgentsProcessor();
}
