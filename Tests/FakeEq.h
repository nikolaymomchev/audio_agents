#pragma once

/*
    The fake parameter tree the agent layer is tested against.

    One fake implements all three seams - EqAccess, DynamicsAccess, PluginAccess -
    the same way ApvtsEqAccess does on the plugin side, so a tool call can be run
    without an AudioProcessor anywhere near it. AgentTests and ChatProbe both need
    exactly this, and each used to carry its own copy: every new PluginAccess
    method had to be added to both by hand, and a divergence would show up as one
    of them simply failing to compile.

    ChatProbe leaves `live` and `ageSeconds` alone; they cost nothing to carry.
*/

#include "agent/Tools.h"

namespace aa::tests
{

using namespace aa::agent;

// Not final: CalibrationProbe subclasses it to put real audio behind the
// measurement seam while keeping the other two.
struct FakeEq : EqAccess,
                      DynamicsAccess,
                      PluginAccess
{
    /** What a tool call is run against. One fake implements all three seams,
        the same way the parameter tree does on the plugin side.
    */
    ToolContext context() noexcept { return { *this, *this, *this }; }

    DynamicsState dynamics {};

    DynamicsState readDynamics() const override                   { return dynamics; }
    void          writeDynamics (const DynamicsState& d) override { dynamics = d; }

    BandStates              bands {};
    bool                    bypassed      = false;
    std::vector<BandStates> undoStack;
    int                     autoGainCalls = 0;
    BandStates              held {};
    int                     holdCalls     = 0;

    BandStates readBands() const override                 { return bands; }
    void       writeBand (int i, const BandState& s) override { bands[static_cast<size_t> (i)] = s; }

    bool isBypassed() const override    { return bypassed; }
    void setBypassed (bool b) override  { bypassed = b; }

    void snapshotForUndo() override     { undoStack.push_back (bands); }

    bool undoLastMove() override
    {
        if (undoStack.empty())
            return false;

        bands = undoStack.back();
        undoStack.pop_back();
        return true;
    }

    /** The A/B reference: what the curve looked like before the last move. */
    void holdComparisonState() override { held = bands; ++holdCalls; }

    void applyAutoGain() override { ++autoGainCalls; }

    /** Defaults, the same way the parameter tree gets them: a fresh state. */
    int resetCalls = 0;

    void resetToDefaults (ResetScope scope) override
    {
        ++resetCalls;

        if (scope != ResetScope::dynamics)
            bands = BandStates {};

        if (scope != ResetScope::eq)
            dynamics = DynamicsState {};

        if (scope == ResetScope::all)
            bypassed = false;
    }

    /** Stands in for the capture buffer. The numbers are arbitrary but
        distinct, so a test can tell the three measurement points apart, and the
        age can be moved to check what gets said about it.
    */
    bool  audioCaptured   = true;
    bool  live            = true;
    float ageSeconds      = 0.0f;
    float outputLevelDb   = -20.0f;
    float preDynamicsDb   = -18.0f;
    float preLevelDb      = -14.0f;

    /** How much the dynamics processor moved things, in dB. The fake derives a
        whole before-and-after picture from it so a test can assert on the shape of
        the line without generating audio.
    */
    float gainChangeDb = -3.0f;

    AnalysisSnapshot measureAnalysis (MeasurePoint point) const override
    {
        AnalysisSnapshot snapshot;
        snapshot.hasAudio = audioCaptured;

        if (! audioCaptured)
            return snapshot;

        const auto level = point == MeasurePoint::input       ? preLevelDb
                         : point == MeasurePoint::preDynamics ? preDynamicsDb
                                                              : outputLevelDb;

        snapshot.averageDb.fill (level);
        snapshot.peakDb  .fill (level + 6.0f);

        snapshot.crestDb             = 12.0f;
        snapshot.loudnessLufs        = -14.0f;
        snapshot.transientsPerSecond = 4.0f;
        snapshot.capturedSeconds     = 10.0f;
        snapshot.isLive              = live;
        snapshot.secondsSinceCapture = ageSeconds;

        if (point == MeasurePoint::output && dynamics.enabled)
        {
            snapshot.dynamics.measured            = true;
            snapshot.dynamics.psrBefore           = 12.0f;
            snapshot.dynamics.psrAfter            = 12.0f + gainChangeDb * 0.5f;
            snapshot.dynamics.loudnessBefore      = -14.0f;
            snapshot.dynamics.loudnessAfter       = -14.0f + gainChangeDb;
            snapshot.dynamics.hasRange            = true;
            snapshot.dynamics.rangeBefore         = 9.0f;
            snapshot.dynamics.rangeAfter          = 9.0f + gainChangeDb;
            snapshot.dynamics.deepestGainChangeDb = gainChangeDb * 2.0f;
            snapshot.dynamics.workingPercent      = 40.0f;
        }

        return snapshot;
    }
};

} // namespace aa::tests
