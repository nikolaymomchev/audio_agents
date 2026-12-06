#pragma once

/*
    A window's analysis as the agent is told it. The plugin's bridge and the
    probes' fake both measure through the offline chain and both fill the same
    snapshot from the result; this is the one place that says how.
*/

#include "agent/Analysis.h"
#include "dsp/OfflineAnalysis.h"
#include "dsp/OfflineChain.h"

namespace aa
{

/** The snapshot for a valid analysis, with the dynamics pass folded in when one
    ran. Liveness and age are the caller's: the fake is always live, the plugin
    asks its capture buffer.
*/
inline agent::AnalysisSnapshot snapshotFrom (const dsp::WindowAnalysis& analysis, const dsp::DynamicsPass* dynamics)
{
    // Straight across: the octave bands are measured from the FFT bins in the
    // analysis itself, so there is nothing to fold here.
    static_assert (dsp::WindowAnalysis::numOctaveBands == agent::AnalysisSnapshot::numBands,
                   "the analysis and the snapshot must agree on how many bands the model is told about");

    agent::AnalysisSnapshot snapshot;

    snapshot.hasAudio            = true;
    snapshot.isLive              = true;
    snapshot.capturedSeconds     = analysis.seconds;
    snapshot.secondsSinceCapture = 0.0f;
    snapshot.averageDb           = analysis.octaveAverageDb;
    snapshot.peakDb              = analysis.octavePeakDb;
    snapshot.crestDb             = analysis.crestDb;
    snapshot.loudnessLufs        = analysis.loudnessLufs;
    snapshot.transientsPerSecond = analysis.transientsPerSecond;
    snapshot.psrDb               = analysis.psrDb;
    snapshot.loudnessRangeLu     = analysis.loudnessRangeLu;
    snapshot.hasLoudnessRange    = analysis.hasLoudnessRange;

    if (dynamics != nullptr && dynamics->blocks > 0)
    {
        snapshot.dynamics.measured            = true;
        snapshot.dynamics.psrBefore           = dynamics->before.psrDb;
        snapshot.dynamics.psrAfter            = dynamics->after.psrDb;
        snapshot.dynamics.loudnessBefore      = dynamics->before.loudnessLufs;
        snapshot.dynamics.loudnessAfter       = dynamics->after.loudnessLufs;
        snapshot.dynamics.deepestGainChangeDb = dynamics->deepestGainChangeDb;
        snapshot.dynamics.workingPercent      = dynamics->workingPercent;

        // Both sides or neither: a range that exists before and not after would
        // read as the processor having removed it, when it only means the window
        // was too short to measure one of them.
        if (dynamics->before.hasRange && dynamics->after.hasRange)
        {
            snapshot.dynamics.hasRange    = true;
            snapshot.dynamics.rangeBefore = dynamics->before.loudnessRangeLu;
            snapshot.dynamics.rangeAfter  = dynamics->after.loudnessRangeLu;
        }
    }

    return snapshot;
}

} // namespace aa
