/*
    Describes an audio file the way the agent would be told about it.

    eval/fetch_clips.py --describe wants, per clip, the loudness, crest, PSR,
    loudness range, transient rate and the ten octave bands. All of that is
    dsp::analyseWindow, and the point of describing a corpus is to see what the
    model will see - so this prints that measurement rather than letting Python
    approximate it with a second implementation.

        ClipDescribe <file> [<file> ...]      one JSON object per line

    Reads whatever juce_audio_formats reads: WAV, FLAC, AIFF, Ogg.
*/

#include <cstdio>

#include <juce_audio_formats/juce_audio_formats.h>

#include "dsp/OfflineAnalysis.h"

int main (int argc, char* argv[])
{
    if (argc < 2)
    {
        std::printf ("usage: ClipDescribe <file> [<file> ...]\n");
        return 2;
    }

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();

    auto failures = 0;

    for (int i = 1; i < argc; ++i)
    {
        const juce::File file (juce::String::fromUTF8 (argv[i]));

        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));

        if (reader == nullptr)
        {
            std::printf ("{\"file\": %s, \"error\": \"unreadable\"}\n",
                         juce::JSON::toString (file.getFullPathName(), true).toRawUTF8());
            ++failures;
            continue;
        }

        const auto numSamples = static_cast<int> (reader->lengthInSamples);

        juce::AudioBuffer<float> audio (static_cast<int> (reader->numChannels), numSamples);
        reader->read (&audio, 0, numSamples, 0, true, true);

        const auto analysis = aa::dsp::analyseWindow (audio, reader->sampleRate);

        auto* o = new juce::DynamicObject();
        juce::var result (o);

        o->setProperty ("file",         file.getFullPathName());
        o->setProperty ("sample_rate",  reader->sampleRate);
        o->setProperty ("channels",     static_cast<int> (reader->numChannels));
        o->setProperty ("seconds",      analysis.seconds);
        o->setProperty ("valid",        analysis.valid);
        o->setProperty ("loudness_lufs", analysis.loudnessLufs);
        o->setProperty ("crest_db",     analysis.crestDb);
        o->setProperty ("plr_db",       analysis.plrDb);
        o->setProperty ("psr_db",       analysis.psrDb);
        o->setProperty ("transients_per_second", analysis.transientsPerSecond);

        if (analysis.hasLoudnessRange)
            o->setProperty ("loudness_range_lu", analysis.loudnessRangeLu);

        juce::Array<juce::var> average, peak;

        for (int band = 0; band < aa::dsp::WindowAnalysis::numOctaveBands; ++band)
        {
            average.add (analysis.octaveAverageDb[static_cast<size_t> (band)]);
            peak   .add (analysis.octavePeakDb   [static_cast<size_t> (band)]);
        }

        o->setProperty ("octave_average_db", average);
        o->setProperty ("octave_peak_db",    peak);

        std::printf ("%s\n", juce::JSON::toString (result, true).toRawUTF8());
    }

    return failures == 0 ? 0 : 1;
}
