#include "PluginProcessor.h"

#include "PluginEditor.h"
#include "agent/Vocabulary.h"

//==============================================================================
AudioAgentsProcessor::AudioAgentsProcessor()
    : juce::AudioProcessor (BusesProperties()
                                .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                                .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PARAMETERS", aa::params::createLayout())
{
    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
        bandParameters[static_cast<size_t> (band)].cache (apvts, band);

    compressorParameters.enabled     = apvts.getRawParameterValue (aa::params::compEnabledId);
    compressorParameters.threshold   = apvts.getRawParameterValue (aa::params::compThresholdId);
    compressorParameters.ratio       = apvts.getRawParameterValue (aa::params::compRatioId);
    compressorParameters.attack      = apvts.getRawParameterValue (aa::params::compAttackId);
    compressorParameters.release     = apvts.getRawParameterValue (aa::params::compReleaseId);
    compressorParameters.knee        = apvts.getRawParameterValue (aa::params::compKneeId);
    compressorParameters.makeup      = apvts.getRawParameterValue (aa::params::compMakeupId);
    compressorParameters.sidechainHp = apvts.getRawParameterValue (aa::params::compSidechainHpId);
    compressorParameters.actsOn      = apvts.getRawParameterValue (aa::params::compActsOnId);
    compressorParameters.range       = apvts.getRawParameterValue (aa::params::compRangeId);

    outputTrimParameter = apvts.getRawParameterValue (aa::params::outputTrimId);
    bypassParameter     = apvts.getRawParameterValue (aa::params::bypassId);

    // The word table the prompt teaches, from the user's file next to the
    // settings; written as a template the first time so there is something to
    // edit. A bad file keeps the defaults and says so in the log, never throws:
    // hosts instantiate plugins while scanning.
    aa::agent::vocabulary().loadOrCreate (aa::agent::Vocabulary::defaultFile());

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
    compressor.prepare (sampleRate, getTotalNumOutputChannels());
    analyser.prepare (sampleRate);
    capture.prepare (sampleRate);

    dryBuffer.setSize (juce::jmax (1, getTotalNumOutputChannels()),
                       juce::jmax (1, maximumExpectedSamplesPerBlock),
                       false, false, true);

    silentSamples = 0;

    bypassMix.reset (sampleRate, 0.02);
    bypassMix.setCurrentAndTargetValue (bypassParameter->load() > 0.5f ? 0.0f : 1.0f);

    currentOutputGain = juce::Decibels::decibelsToGain (outputTrimParameter->load());
}

void AudioAgentsProcessor::releaseResources()
{
    eq.reset();
    compressor.reset();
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
        Signal, or the transport - either one opens the gate.

        The transport alone is not enough. JUCE's standalone player installs a
        playhead that never sets isPlaying, and hosts report a parked transport in
        plenty of situations where audio is genuinely flowing through the plugin:
        a monitored input, a previewed clip, an audition path that does not move
        the play cursor. Gating on it alone meant the plugin sat deaf while the
        user listened to their track.

        Signal alone is not enough either. It cannot distinguish a buffer of zeros
        from a fade-in, so a quiet passage with the transport rolling would stop
        the capture and throw the take away.

        The hold-off is what keeps a rest in the music from counting as the end:
        capture continues for a second after the input goes quiet, and starting
        again after that clears the ring, because audio either side of a real gap
        is not one continuous take.
    */
    constexpr auto silenceThreshold = aa::dsp::CaptureBuffer::silenceThreshold;

    // Counted, not accumulated without end: the gate only cares whether the
    // silence has run past a second, and an unbounded int overflows after about
    // half a day of quiet and re-opens the gate when it wraps negative.
    const auto holdOffSamples = static_cast<int> (getSampleRate());

    if (buffer.getMagnitude (0, numSamples) > silenceThreshold)
        silentSamples = 0;
    else
        silentSamples = juce::jmin (silentSamples + numSamples, holdOffSamples + 1);

    auto shouldCapture = silentSamples < holdOffSamples;

    // Not "playHead": AudioProcessor has a member of that name.
    if (auto* transport = getPlayHead())
        if (const auto position = transport->getPosition())
            shouldCapture = shouldCapture || position->getIsPlaying();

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

    /*
        maximumExpectedSamplesPerBlock is a hint, not a contract: a host is
        allowed to hand over a longer block than it promised, and this buffer was
        sized from the promise. Growing it here would allocate on the audio
        thread, so the crossfade is skipped instead for a block that does not
        fit - the bypass lands one block early rather than writing past the end.
    */
    const bool crossfading = bypassMix.isSmoothing()
                          && numSamples <= dryBuffer.getNumSamples()
                          && numChannels <= dryBuffer.getNumChannels();

    if (crossfading)
        for (int channel = 0; channel < numChannels; ++channel)
            dryBuffer.copyFrom (channel, 0, buffer, channel, 0, numSamples);

    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
    {
        const auto& cached = bandParameters[static_cast<size_t> (band)];

        aa::dsp::BandSettings settings;
        settings.enabled     = cached.enabled->load() > 0.5f;
        settings.type        = aa::params::bandTypeFromValue (cached.type->load());
        settings.frequencyHz = cached.frequency->load();
        settings.gainDb      = cached.gain->load();
        settings.q           = cached.q->load();

        eq.setBand (band, settings);
    }

    eq.process (buffer);

    /*
        EQ then compressor, always in that order and never reorderable.

        It is the order a channel strip uses, and it is the one that makes the
        agent's job describable: the compressor reacts to what the EQ has already
        done, so "I cut the mud and backed the threshold off" is a sentence about
        two things in a known sequence. The sidechain high-pass covers the usual
        reason anyone reaches for the other order.
    */
    {
        aa::dsp::CompressorSettings settings;
        settings.enabled       = compressorParameters.enabled->load() > 0.5f;
        settings.thresholdDb   = compressorParameters.threshold->load();
        settings.ratio         = compressorParameters.ratio->load();
        settings.attackMs      = compressorParameters.attack->load();
        settings.releaseMs     = compressorParameters.release->load();
        settings.kneeDb        = compressorParameters.knee->load();
        settings.makeupDb      = compressorParameters.makeup->load();
        settings.sidechainHpHz = compressorParameters.sidechainHp->load();
        settings.rangeDb       = compressorParameters.range->load();

        // A choice parameter reads back as its index.
        settings.actsOn        = compressorParameters.actsOn->load() > 0.5f ? aa::dsp::DynamicsTarget::quiet
                                                                            : aa::dsp::DynamicsTarget::loud;

        compressor.setSettings (settings);
        compressor.process (buffer);
    }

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
        auto* agentXml = xml->createNewChildElement (agentStateTag);

        // An attribute rather than part of the agent's JSON: how much audio a
        // measurement covers belongs to the measurement, not to the conversation,
        // and this way ChatAgent's state format does not have to know about it.
        agentXml->setAttribute ("analysisSeconds", eqAccess.getAnalysisSeconds());
        agentXml->addTextElement (juce::JSON::toString (agent.toState()));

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

                eqAccess.setAnalysisSeconds (agentXml->getDoubleAttribute (
                    "analysisSeconds", aa::dsp::CaptureBuffer::defaultSeconds));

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
