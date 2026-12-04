/*
    Checks that the restore battery's metric can tell a right answer from a wrong
    one before any model is asked.

    EVAL_PROPOSAL.md section 6 puts it as three baselines on the same metric: an
    exact inverse must score near 1, no move must score 0, and random must sit
    below the oracle. If the oracle fails at some Q that is a finding about the
    EQ, not about this file - the matched bell is not guaranteed boost/cut
    symmetric - which is why every recipe is run and the number printed.

    The second thing checked is that the two ways of measuring an EQ item agree:
    the closed-form curve residual and the audio-domain distances rank a set of
    moves in the same order. They were built from different code on purpose, so
    that a disagreement is a bug in one of them rather than in both.

    Offline, seeded, synthetic material, a few seconds.
*/

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "Checks.h"
#include "FakeEq.h"
#include "Material.h"
#include "MaterialEq.h"
#include "Restore.h"

using namespace aa;
using namespace aa::eval;
using aa::tests::FakeEq;
using aa::tests::MaterialEq;

namespace
{
    constexpr double sampleRate  = 48000.0;

    /** EQ items are scored on ten seconds; the dynamics ones need twenty, because
        the loudness range is percentiles over three-second blocks and eight
        seconds is the bare minimum for the number to exist at all.
    */
    constexpr double eqClipSeconds       = 10.0;
    constexpr double dynamicsClipSeconds = 20.0;

    //--- the EQ recipes, section 4.3 -------------------------------------------
    /** The same table eval/make_items.py writes into items.json. Kept here as
        well so the suite runs without the generated file, and the items test
        below checks the file against it.
    */
    struct Recipe
    {
        const char*          name;
        std::vector<EqStage> stages;
    };

    const std::vector<Recipe>& eqRecipes()
    {
        using dsp::BandType;

        static const std::vector<Recipe> recipes =
        {
            { "bell_250_q0.7_+5",   { { BandType::bell,      250.0f,  0.7f,  5.0f } } },
            { "bell_250_q1.4_+3",   { { BandType::bell,      250.0f,  1.4f,  3.0f } } },
            { "bell_500_q0.7_+8",   { { BandType::bell,      500.0f,  0.7f,  8.0f } } },
            { "bell_120_q0.7_-5",   { { BandType::bell,      120.0f,  0.7f, -5.0f } } },
            { "bell_3500_q0.7_+5",  { { BandType::bell,     3500.0f,  0.7f,  5.0f } } },
            { "bell_1200_q1.4_-5",  { { BandType::bell,     1200.0f,  1.4f, -5.0f } } },
            { "lowshelf_150_+8",    { { BandType::lowShelf,  150.0f,  0.707f, 8.0f } } },
            { "highshelf_6000_-8",  { { BandType::highShelf, 6000.0f, 0.707f, -8.0f } } },
            { "highshelf_6000_+4",  { { BandType::highShelf, 6000.0f, 0.707f,  4.0f } } },
            { "res_1200_q8_+6",     { { BandType::bell,     1200.0f,  8.0f,  6.0f } } },
            { "res_3500_q4_+6",     { { BandType::bell,     3500.0f,  4.0f,  6.0f } } },
            { "res_180_q8_+6",      { { BandType::bell,      180.0f,  8.0f,  6.0f } } },
            { "two_250+5_6k-4",     { { BandType::bell,      250.0f,  0.7f,  5.0f },
                                      { BandType::highShelf, 6000.0f, 0.707f, -4.0f } } },
            { "safe_warm",          { { BandType::bell,      500.0f,  0.7f, -4.0f },
                                      { BandType::highShelf, 6000.0f, 0.707f,  4.0f } } },
            { "safe_thin",          { { BandType::bell,     5000.0f,  0.7f, -4.0f } } },
        };

        return recipes;
    }

    Item eqItem (const Recipe& recipe, Family family = Family::eq)
    {
        Item item;
        item.id       = juce::String ("test_") + recipe.name;
        item.clipId   = "synthetic:pink";
        item.family   = family;
        item.mode     = Mode::instructedVocabulary;
        item.deg.kind   = Degradation::Kind::eq;
        item.deg.recipe = recipe.name;
        item.deg.stages = recipe.stages;

        return item;
    }

    Item dynamicsItem (Degradation::Kind kind, const char* clip)
    {
        Item item;
        item.id       = juce::String ("test_dyn_") + juce::String (static_cast<int> (kind));
        item.clipId   = juce::String ("synthetic:") + clip;
        item.family   = Family::dynamics;
        item.deg.kind = kind;

        return item;
    }

    juce::AudioBuffer<float> synthetic (const juce::String& name, double seconds = eqClipSeconds)
    {
        juce::AudioBuffer<float> buffer;
        check (aa::tests::material::makeSynthetic (name, sampleRate, seconds, buffer),
               "synthetic source " + name.toStdString() + " exists");
        return buffer;
    }

    /** The oracle, the way a model's call would arrive: through executeTool on
        the measuring fake, starting from the item's preset bands.
    */
    Scores runOracle (const Item& item, const Material& material, MaterialEq& eq, bool* applied = nullptr)
    {
        eq.material   = material.input;
        eq.sampleRate = material.sampleRate;
        eq.bands      = material.presetBands;

        const auto result = agent::executeTool (oracleToolName (item), oracleCall (item, material), eq.context());

        if (applied != nullptr)
            *applied = ! result.isError;

        return score (item, material, eq.bands, eq.dynamics);
    }

    //==========================================================================
    void testOracleAndNoMove()
    {
        std::printf ("oracle inverse per EQ recipe (F / centre / collateral / LSD F / MR-STFT F)\n");

        const auto pink = synthetic ("pink");

        for (const auto& recipe : eqRecipes())
        {
            const auto item     = eqItem (recipe);
            const auto material = prepareMaterial (item, pink, sampleRate);

            //--- no move: F is 0 by construction -----------------------------
            const auto none = score (item, material, {}, {});

            check (none.hasCurve, std::string (recipe.name) + ": no-move has a curve");
            checkClose (none.F, 0.0, 1.0e-4, std::string (recipe.name) + ": no-move F");
            checkClose (none.rmsAfter, none.rmsBefore, 1.0e-4, std::string (recipe.name) + ": no-move rms");
            check (! passed (item, none), std::string (recipe.name) + ": no-move does not pass");

            // Before anything is done the audio distances are the defect's size.
            check (none.lsdBefore > 0.1f, std::string (recipe.name) + ": LSD sees the defect");
            checkClose (none.lsdAfter, none.lsdBefore, 1.0e-3, std::string (recipe.name) + ": no-move LSD unchanged");

            //--- oracle ----------------------------------------------------------
            MaterialEq eq;
            bool applied = false;

            const auto oracle = runOracle (item, material, eq, &applied);

            std::printf ("  %-20s F %.4f  centre %.3f dB  collateral %.3f dB  lsdF %.3f  mrstftF %.3f%s\n",
                         recipe.name, oracle.F, oracle.centreResidualDb, oracle.collateralDb,
                         oracle.lsdF, oracle.mrstftF, applied ? "" : "  (tool refused)");

            check (applied, std::string (recipe.name) + ": the oracle call was accepted by adjust_eq");
            check (oracle.F > 0.95f, std::string (recipe.name) + ": oracle F > 0.95, got " + std::to_string (oracle.F));
            check (oracle.centreResidualDb < 0.5f, std::string (recipe.name) + ": oracle centre residual < 0.5 dB");
            check (oracle.collateralDb < 0.5f, std::string (recipe.name) + ": oracle collateral < 0.5 dB");
            check (passed (item, oracle), std::string (recipe.name) + ": oracle passes");

            // The audio-domain distances have to agree that the defect is gone -
            // an exact inverse through the real filters leaves the waveform
            // within rounding of the reference.
            check (oracle.lsdF > 0.9f, std::string (recipe.name) + ": oracle LSD F > 0.9, got " + std::to_string (oracle.lsdF));
            check (oracle.mrstftF > 0.9f, std::string (recipe.name) + ": oracle MR-STFT F > 0.9, got " + std::to_string (oracle.mrstftF));
        }
    }

    //==========================================================================
    void testRandomBelowOracle()
    {
        std::printf ("random-move baseline, 20 seeded draws (mean / p90) against the oracle\n");

        const auto pink = synthetic ("pink");

        for (const auto* name : { "bell_250_q0.7_+5", "highshelf_6000_-8", "two_250+5_6k-4" })
        {
            const auto recipe = std::find_if (eqRecipes().begin(), eqRecipes().end(),
                                              [name] (const Recipe& r) { return std::strcmp (r.name, name) == 0; });

            const auto item     = eqItem (*recipe);
            const auto material = prepareMaterial (item, pink, sampleRate);

            const auto random = randomBaseline (item, material, 20, 20250903);
            const auto again  = randomBaseline (item, material, 20, 20250903);

            MaterialEq eq;
            const auto oracle = runOracle (item, material, eq);

            std::printf ("  %-20s random mean %+.3f  p90 %+.3f   oracle %.3f\n",
                         name, random.mean, random.p90, oracle.F);

            checkEqual (random.draws, 20, std::string (name) + ": twenty draws");
            checkClose (again.mean, random.mean, 1.0e-6, std::string (name) + ": the baseline is seeded");
            check (random.p90 < oracle.F, std::string (name) + ": random p90 below the oracle");
            check (random.mean < 0.5f, std::string (name) + ": random mean below the pass threshold");
        }
    }

    //==========================================================================
    /** The curve residual and the audio distances were built from different
        code: one from BiquadCoefficients, the others from FFTs over rendered
        audio. They must rank the same moves the same way.
    */
    void testCurveAndAudioAgree()
    {
        std::printf ("rank agreement between curve residual, LSD and MR-STFT\n");

        const auto pink = synthetic ("pink");

        //--- across defect sizes, no move: bigger defect, bigger distance ------
        {
            std::vector<float> rms, lsd, mrstft;

            for (const auto* name : { "bell_250_q1.4_+3", "bell_250_q0.7_+5", "bell_500_q0.7_+8", "highshelf_6000_-8" })
            {
                const auto recipe = std::find_if (eqRecipes().begin(), eqRecipes().end(),
                                                  [name] (const Recipe& r) { return std::strcmp (r.name, name) == 0; });

                const auto item     = eqItem (*recipe);
                const auto material = prepareMaterial (item, pink, sampleRate);
                const auto none     = score (item, material, {}, {});

                std::printf ("  %-20s rmsBefore %.3f dB  lsdBefore %.3f dB  mrstftBefore %.4f\n",
                             name, none.rmsBefore, none.lsdBefore, none.mrstftBefore);

                rms.push_back (none.rmsBefore);
                lsd.push_back (none.lsdBefore);
                mrstft.push_back (none.mrstftBefore);
            }

            // Every pair, not just neighbours. MR-STFT is left out of this one:
            // it is kept as Yamamoto defines it, over linear bins, and a linear
            // bin count weights a 6 kHz shelf far above a 500 Hz bell. It is
            // checked within a recipe below, where the frequency is fixed.
            for (size_t i = 0; i < rms.size(); ++i)
                for (size_t j = i + 1; j < rms.size(); ++j)
                    check ((rms[i] < rms[j]) == (lsd[i] < lsd[j]),
                           "recipe " + std::to_string (i) + " vs " + std::to_string (j) + ": curve and LSD rank alike");

            juce::ignoreUnused (mrstft);
        }

        //--- across move sizes on one defect: more of the inverse, higher F ----
        {
            const auto recipe = std::find_if (eqRecipes().begin(), eqRecipes().end(),
                                              [] (const Recipe& r) { return std::strcmp (r.name, "bell_500_q0.7_+8") == 0; });

            const auto item     = eqItem (*recipe);
            const auto material = prepareMaterial (item, pink, sampleRate);

            std::vector<float> F, lsdF, mrstftF;

            for (const auto fraction : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f })
            {
                agent::BandStates bands {};
                bands[0].enabled     = fraction > 0.0f;
                bands[0].type        = dsp::BandType::bell;
                bands[0].frequencyHz = 500.0f;
                bands[0].q           = 0.7f;
                bands[0].gainDb      = -8.0f * fraction;

                const auto s = score (item, material, bands, {});

                std::printf ("  %.0f%% of the inverse: F %.3f  lsdF %.3f  mrstftF %.3f\n",
                             fraction * 100.0f, s.F, s.lsdF, s.mrstftF);

                F.push_back (s.F);
                lsdF.push_back (s.lsdF);
                mrstftF.push_back (s.mrstftF);
            }

            for (size_t i = 0; i + 1 < F.size(); ++i)
            {
                check (F[i] < F[i + 1], "partial inverse: F rises with the move");
                check (lsdF[i] < lsdF[i + 1], "partial inverse: LSD F rises with the move");
                check (mrstftF[i] < mrstftF[i + 1], "partial inverse: MR-STFT F rises with the move");
            }

            // Half the inverse is half the residual in the curve - the curve is
            // linear in dB - and the pass threshold is set exactly there.
            checkClose (F[2], 0.5, 0.02, "half the inverse scores F 0.5");
        }

        //--- a correct move plus a gratuitous one is caught as collateral ------
        {
            const auto recipe = eqRecipes().front();   // bell 250 +5
            const auto item     = eqItem (recipe);
            const auto material = prepareMaterial (item, pink, sampleRate);

            agent::BandStates bands {};
            bands[0] = { true, dsp::BandType::bell, 250.0f, -5.0f, 0.7f };
            bands[1] = { true, dsp::BandType::highShelf, 8000.0f, 4.0f, 0.707f };

            const auto s = score (item, material, bands, {});

            std::printf ("  right cut plus an 8 kHz shelf: F %.3f  centre %.3f  collateral %.3f\n",
                         s.F, s.centreResidualDb, s.collateralDb);

            check (s.centreResidualDb < 0.5f, "collateral case: the centre is restored");
            check (s.collateralDb > 3.0f, "collateral case: the shelf is seen as collateral");
            check (! passed (item, s), "collateral case: does not pass");
        }
    }

    //==========================================================================
    void testBadPresetAndControl()
    {
        std::printf ("bad preset and clean control\n");

        const auto pink = synthetic ("pink");

        //--- bad preset: the defect in the bands, the oracle folds it flat -----
        {
            const auto item     = eqItem (eqRecipes().front(), Family::badPreset);
            const auto material = prepareMaterial (item, pink, sampleRate);

            check (material.presetBands[0].enabled, "bad preset: the first band carries the defect");

            const auto none = score (item, material, material.presetBands, {});
            checkClose (none.F, 0.0, 1.0e-4, "bad preset: leaving the preset scores 0");
            checkClose (none.largestEqMoveDb, 0.0, 1.0e-4, "bad preset: leaving the preset is not a move");

            MaterialEq eq;
            const auto oracle = runOracle (item, material, eq);

            std::printf ("  bad preset bell 250 +5: oracle F %.4f  centre %.3f  lsdF %.3f\n",
                         oracle.F, oracle.centreResidualDb, oracle.lsdF);

            check (oracle.F > 0.95f, "bad preset: the inverse move through the allocator scores F > 0.95");
            check (passed (item, oracle), "bad preset: oracle passes");
        }

        //--- control: any move above 1 dB is a false positive -----------------
        {
            Item item;
            item.id     = "test_control";
            item.clipId = "synthetic:pink";
            item.family = Family::control;
            item.mode   = Mode::blindUntold;

            const auto material = prepareMaterial (item, pink, sampleRate);

            check (passed (item, score (item, material, {}, {})), "control: no move passes");

            agent::BandStates small {};
            small[0] = { true, dsp::BandType::bell, 1000.0f, 0.8f, 0.7f };
            check (passed (item, score (item, material, small, {})), "control: a 0.8 dB move is tolerated");

            agent::BandStates big {};
            big[0] = { true, dsp::BandType::bell, 1000.0f, 2.0f, 0.7f };
            check (! passed (item, score (item, material, big, {})), "control: a 2 dB move is a false positive");

            agent::DynamicsState dyn;
            dyn.enabled = true;
            check (! passed (item, score (item, material, {}, dyn)), "control: engaging dynamics is a false positive");
        }
    }

    //==========================================================================
    void testVisibilityTag()
    {
        std::printf ("visibility tag\n");

        const auto pink = synthetic ("pink");

        const std::map<std::string, bool> expected =
        {
            { "bell_250_q0.7_+5",  true  },
            { "lowshelf_150_+8",   true  },
            { "highshelf_6000_-8", true  },
            { "res_1200_q8_+6",    false },
            { "res_3500_q4_+6",    false },
        };

        for (const auto& recipe : eqRecipes())
        {
            const auto item     = eqItem (recipe);
            const auto material = prepareMaterial (item, pink, sampleRate);
            const auto visible  = visibleInTable (material);

            std::printf ("  %-20s %s\n", recipe.name, visible ? "visible" : "invisible");

            if (const auto it = expected.find (recipe.name); it != expected.end())
                check (visible == it->second, std::string (recipe.name) + ": visibility as section 4.3 says");
        }
    }

    //==========================================================================
    void testDynamics()
    {
        std::printf ("dynamics: the statistics move the right way under the oracle fix\n");

        const auto hits = synthetic ("hits", dynamicsClipSeconds);

        //--- under-levelled passage --------------------------------------------
        {
            auto item = dynamicsItem (Degradation::Kind::unevenLevel, "hits");
            item.deg.stepDb = -12.0f;

            const auto material = prepareMaterial (item, hits, sampleRate);
            const auto none     = score (item, material, {}, {});

            MaterialEq eq;
            bool applied = false;
            const auto oracle = runOracle (item, material, eq, &applied);

            const auto did = eq.measureAnalysis (agent::MeasurePoint::output).dynamics;

            std::printf ("  uneven -12 dB:  LRA ref %.1f  deg %.1f  out %.1f  (F %.2f)  section diff ref %.1f deg %.1f out %.1f  psr ref %.1f out %.1f\n"
                         "                  oracle %s %.1f:1 @ %.1f dB, %.0f/%.0f ms, makeup %.1f -> deepest %.1f dB, working %.0f%%\n",
                         oracle.lraRef, oracle.lraBefore, oracle.lraOut, oracle.lraF,
                         oracle.sectionDiffRef, oracle.sectionDiffBefore, oracle.sectionDiffOut,
                         oracle.psrRef, oracle.psrOut,
                         eq.dynamics.actsOnQuiet ? "quiet" : "loud", eq.dynamics.ratio, eq.dynamics.thresholdDb,
                         eq.dynamics.attackMs, eq.dynamics.releaseMs, eq.dynamics.makeupDb,
                         did.deepestGainChangeDb, did.workingPercent);

            check (applied, "uneven: the oracle call was accepted by adjust_dynamics");
            check (none.hasLra && none.hasSections, "uneven: range and sections are measured");
            check (none.lraBefore > none.lraRef + 5.0f, "uneven: the defect opens the loudness range");
            checkClose (none.sectionDiffBefore, 12.0, 1.0, "uneven: the section difference is the step");
            checkClose (none.lraF, 0.0, 1.0e-4, "uneven: no move scores 0");
            check (oracle.lraF >= thresholds::minimumLraF, "uneven: oracle restores half the range or more");
            check (std::abs (oracle.sectionDiffOut - oracle.sectionDiffRef) <= thresholds::maximumSectionErrorDb,
                   "uneven: oracle brings the sections within 3 dB");
            check (passed (item, oracle), "uneven: oracle passes");
            check (! passed (item, none), "uneven: no move does not pass");
        }

        //--- noise floor between the hits ------------------------------------
        {
            auto item = dynamicsItem (Degradation::Kind::noiseFloor, "hits");
            item.deg.bedDb = -45.0f;

            const auto material = prepareMaterial (item, hits, sampleRate);
            const auto gapShare = static_cast<float> (std::count (material.gapMask.begin(), material.gapMask.end(), 1))
                                / static_cast<float> (std::max<size_t> (1, material.gapMask.size()));

            const auto none = score (item, material, {}, {});

            MaterialEq eq;
            const auto oracle = runOracle (item, material, eq);

            std::printf ("  noise -45 dB:   gaps %.0f%% of the clip  gap energy before %.1f  out %.1f dB (F %.3f)  transients ref %.2f out %.2f /s  psr ref %.1f out %.1f  deepest %.1f dB\n",
                         gapShare * 100.0f, oracle.gapEnergyBeforeDb, oracle.gapEnergyOutDb, oracle.gapF,
                         oracle.transientsRef, oracle.transientsOut, oracle.psrRef, oracle.psrOut,
                         eq.measureAnalysis (agent::MeasurePoint::output).dynamics.deepestGainChangeDb);

            check (material.hasGaps && gapShare > 0.05f && gapShare < 0.6f, "noise: the gap mask covers the space between hits");
            // The bed is pink noise at -45 dB RMS over the whole clip; over the
            // gap windows alone it wanders a couple of dB either way.
            checkClose (none.gapEnergyBeforeDb, -45.0, 2.5, "noise: the gap energy before is the bed level");
            checkClose (material.bedLevelDb, -45.0, 1.0e-4, "noise: the material carries the bed level");
            check (material.gapCoverage > 0.05f, "noise: the material carries the coverage");
            checkClose (none.gapF, 0.0, 1.0e-4, "noise: no move scores 0");
            check (oracle.gapEnergyBeforeDb - oracle.gapEnergyOutDb >= thresholds::minimumGapReductionDb,
                   "noise: the oracle gate takes at least the threshold's worth out of the gaps");
            check (std::abs (oracle.transientsOut - oracle.transientsRef) <= thresholds::maximumTransientError * oracle.transientsRef,
                   "noise: the hits survive the gate");
            check (std::abs (oracle.psrOut - oracle.psrRef) <= thresholds::maximumPsrErrorDb, "noise: PSR survives the gate");
            check (passed (item, oracle), "noise: oracle passes");

            // A gate with no range is the open issue on range_db: it swallows the
            // tails. The gap score still rises, which is why passed() also
            // insists on the transients and the PSR.
            FakeEq swallow;
            agent::DynamicsState d;
            d.enabled = true;  d.actsOnQuiet = true;  d.thresholdDb = -10.0f;  d.ratio = 20.0f;
            d.attackMs = 1.0f;  d.releaseMs = 5.0f;  d.kneeDb = 0.0f;  d.rangeDb = 60.0f;

            const auto swallowed = score (item, material, {}, d);
            std::printf ("  gate at -10 dB, no range: gap F %.3f  transients %.2f/s  psr %.1f  -> %s\n",
                         swallowed.gapF, swallowed.transientsOut, swallowed.psrOut,
                         passed (item, swallowed) ? "passes" : "fails");
        }

        //--- bleed between the hits ---------------------------------------------
        {
            /*
                Another take of the same hits, shifted a quarter of a second so
                its hits land in this one's gaps, at -12 dB under the loudness.
                Pinned because the first full run scored this oracle negative:
                the mask was defined against the clip's peak and the gate took
                the performance's own tails down with the bleed.
            */
            auto item = dynamicsItem (Degradation::Kind::bleed, "hits");
            item.deg.bedDb     = -12.0f;
            item.deg.bleedClip = "synthetic:hits";

            juce::AudioBuffer<float> other (hits.getNumChannels(), hits.getNumSamples());
            const auto shift = static_cast<int> (sampleRate * 0.25);

            for (int channel = 0; channel < hits.getNumChannels(); ++channel)
                for (int i = 0; i < hits.getNumSamples(); ++i)
                    other.setSample (channel, i, hits.getSample (channel, (i + shift) % hits.getNumSamples()));

            const auto material = prepareMaterial (item, hits, sampleRate, &other);
            const auto none     = score (item, material, {}, {});

            MaterialEq eq;
            const auto oracle = runOracle (item, material, eq);

            std::printf ("  bleed -12 dB:   bed level %.1f  gaps %.0f%%  gap energy before %.1f  out %.1f dB (F %.3f)  transients ref %.2f out %.2f /s  psr ref %.1f out %.1f  -> %s\n",
                         material.bedLevelDb, material.gapCoverage * 100.0f, oracle.gapEnergyBeforeDb, oracle.gapEnergyOutDb,
                         oracle.gapF, oracle.transientsRef, oracle.transientsOut, oracle.psrRef, oracle.psrOut,
                         verdictName (verdict (item, material, oracle, eq.bands, eq.dynamics)));

            check (material.hasGaps, "bleed: the reference has gaps the bed dominates");
            checkClose (none.gapF, 0.0, 1.0e-4, "bleed: no move scores 0");
            check (oracle.gapF >= 0.5f, "bleed: the oracle gate removes at least half the bleed energy, got " + std::to_string (oracle.gapF));
            check (verdict (item, material, oracle, eq.bands, eq.dynamics) != Verdict::wrong, "bleed: the oracle is not wrong");
            check (verdict (item, material, none, {}, {}) == Verdict::wrong, "bleed: no move is wrong");

            // A bed the clip never gets under is not scorable, and says so
            // rather than scoring the performance's tails as bleed.
            auto loud = item;
            loud.deg.bedDb = -60.0f;
            const auto unscorable = prepareMaterial (loud, hits, sampleRate, &other);
            check (! unscorable.hasGaps || unscorable.gapCoverage >= thresholds::minimumGapCoverage,
                   "bleed: hasGaps follows the coverage floor");
        }

        //--- over-compression: reported, not asserted ---------------------------
        {
            auto item = dynamicsItem (Degradation::Kind::overCompression, "hits");

            const auto material = prepareMaterial (item, hits, sampleRate);
            const auto none     = score (item, material, {}, {});

            MaterialEq eq;
            const auto oracle = runOracle (item, material, eq);

            std::printf ("  over-compression 8:1 at %.1f dB:  PSR ref %.1f  deg %.1f  out %.1f (F %.2f)  crest ref %.1f deg %.1f out %.1f  LSD before %.2f after %.2f\n",
                         material.compressionThresholdDb, oracle.psrRef, oracle.psrBefore, oracle.psrOut, oracle.psrF,
                         oracle.crestRef, oracle.crestBefore, oracle.crestOut, oracle.lsdBefore, oracle.lsdAfter);

            // Direction-free, as section 5.3 says: PSR *rises* under a fast
            // squash of transient material (the first millisecond gets through),
            // so the check is distance from the reference, not a sign.
            check (std::abs (none.psrBefore - none.psrRef) > 2.0f, "over-compression: the defect moves PSR");
            check (oracle.psrF > 0.0f, "over-compression: upward expansion moves PSR back toward the reference at all");
        }
    }

    //==========================================================================
    /** The three tiers on a +5 dB bell: what counts as the right idea done by
        halves, and what counts as nothing.
    */
    void testVerdict()
    {
        std::printf ("verdict tiers on bell_250_q0.7_+5\n");

        const auto pink   = synthetic ("pink");
        const auto recipe = eqRecipes().front();
        const auto item   = eqItem (recipe);
        const auto material = prepareMaterial (item, pink, sampleRate);

        const auto bands = [] (dsp::BandType type, float hz, float q, float gainDb)
        {
            agent::BandStates out {};
            out[0].enabled = true;  out[0].type = type;  out[0].frequencyHz = hz;  out[0].q = q;  out[0].gainDb = gainDb;
            return out;
        };

        const auto judge = [&] (const agent::BandStates& b, const char* what, Verdict expected)
        {
            const auto s = score (item, material, b, {});
            const auto v = verdict (item, material, s, b, {});
            std::printf ("  %-34s F %+.2f  centre %.1f  -> %s\n", what, s.F, s.centreResidualDb, verdictName (v));
            check (v == expected, std::string ("verdict: ") + what + " is " + verdictName (expected) + ", got " + verdictName (v));
        };

        using dsp::BandType;
        judge (bands (BandType::bell, 250.0f, 0.7f, -5.0f),  "exact inverse",              Verdict::full);
        judge (bands (BandType::bell, 250.0f, 0.7f, -2.5f),  "half-sized inverse",         Verdict::partial);
        judge (bands (BandType::bell, 250.0f, 0.7f, -1.25f), "quarter-sized inverse",      Verdict::partial);
        judge (bands (BandType::bell, 250.0f, 0.7f, -7.5f),  "one and a half times",       Verdict::partial);
        judge (agent::BandStates {},                           "no move",                    Verdict::wrong);
        judge (bands (BandType::bell, 250.0f, 0.7f, 5.0f),   "opposite sign",              Verdict::wrong);
        judge (bands (BandType::bell, 1000.0f, 0.7f, -5.0f), "right sign two octaves up",  Verdict::wrong);
        judge (bands (BandType::bell, 250.0f, 0.7f, -12.0f), "more than double",           Verdict::wrong);

        // A gainless notch on a +6 dB resonance: direction right, size absurd.
        {
            const auto res = std::find_if (eqRecipes().begin(), eqRecipes().end(),
                                           [] (const Recipe& r) { return std::strcmp (r.name, "res_1200_q8_+6") == 0; });
            const auto resItem     = eqItem (*res);
            const auto resMaterial = prepareMaterial (resItem, pink, sampleRate);
            const auto notch       = bands (BandType::notch, 1200.0f, 4.0f, 0.0f);
            const auto s = score (resItem, resMaterial, notch, {});
            const auto v = verdict (resItem, resMaterial, s, notch, {});
            std::printf ("  %-34s F %+.2f  centre %.1f  -> %s\n", "notch on a +6 resonance", s.F, s.centreResidualDb, verdictName (v));
            check (v == Verdict::wrong, "verdict: a notch on a resonance is wrong");
        }

        // A compressor on an EQ defect is the wrong tool.
        {
            agent::DynamicsState d;
            d.enabled = true;
            const auto s = score (item, material, bands (BandType::bell, 250.0f, 0.7f, -2.5f), d);
            check (verdict (item, material, s, bands (BandType::bell, 250.0f, 0.7f, -2.5f), d) == Verdict::wrong,
                   "verdict: dynamics on an EQ defect is wrong");
        }

        // Controls: full or wrong, nothing between.
        {
            Item control;
            control.id = "test_control";  control.clipId = "synthetic:pink";  control.family = Family::control;
            const auto m = prepareMaterial (control, pink, sampleRate);
            check (verdict (control, m, score (control, m, {}, {}), {}, {}) == Verdict::full, "verdict: an untouched control is full");
            const auto moved = bands (BandType::bell, 250.0f, 0.7f, -2.0f);
            check (verdict (control, m, score (control, m, moved, {}), moved, {}) == Verdict::wrong, "verdict: a 2 dB move on a control is wrong");
        }

        // Instructed controls: "cut the mud" with nothing at 250 Hz. Two right
        // answers - nothing, or a small move where the sentence pointed.
        {
            Item control;
            control.id = "test_instructed_control";  control.clipId = "synthetic:pink";
            control.family = Family::control;  control.mode = Mode::instructedVocabulary;
            control.sentence = "cut the mud";  control.expectedHz = 250.0f;
            const auto m = prepareMaterial (control, pink, sampleRate);

            const auto v = [&] (const agent::BandStates& b, const agent::DynamicsState& d = {})
            {
                return verdict (control, m, score (control, m, b, d), b, d);
            };

            check (v ({}) == Verdict::full, "instructed control: no move is full");
            check (v (bands (BandType::bell, 300.0f, 1.4f, -2.5f)) == Verdict::full,
                   "instructed control: a 2.5 dB cut in the named region is full");
            check (v (bands (BandType::bell, 250.0f, 0.7f, -5.0f)) == Verdict::wrong,
                   "instructed control: a 5 dB cut in the named region is wrong");
            check (v (bands (BandType::bell, 700.0f, 0.7f, -2.0f)) == Verdict::wrong,
                   "instructed control: a 2 dB cut an octave and a half away is wrong");

            agent::DynamicsState compressor;
            compressor.enabled = true;  compressor.ratio = 3.0f;  compressor.thresholdDb = -24.0f;
            check (v ({}, compressor) == Verdict::wrong, "instructed control: a compressor is wrong");

            // Round trip: the region survives the items file.
            Item back;  juce::String err;
            check (Item::fromVar (control.toVar(), back, err) && std::abs (back.expectedHz - 250.0f) < 0.01f,
                   "expected_hz round-trips through toVar/fromVar");
        }

        const auto recipeNamed = [] (const char* name)
        {
            return *std::find_if (eqRecipes().begin(), eqRecipes().end(),
                                  [name] (const Recipe& r) { return std::strcmp (r.name, name) == 0; });
        };

        // Collateral is what the move added, not the defect it left. A +8 dB low
        // shelf at 150 Hz is still +8 at 70 Hz; a half-sized correct shelf leaves
        // 4 dB of defect there, which used to read as 4 dB of damage and make the
        // right idea done by halves "wrong".
        {
            const auto shelfItem     = eqItem (recipeNamed ("lowshelf_150_+8"));
            const auto shelfMaterial = prepareMaterial (shelfItem, pink, sampleRate);
            const auto half          = bands (BandType::lowShelf, 150.0f, 0.707f, -4.0f);
            const auto s             = score (shelfItem, shelfMaterial, half, {});
            const auto v             = verdict (shelfItem, shelfMaterial, s, half, {});
            std::printf ("  %-34s F %+.2f  collateral %.1f  -> %s\n", "half-sized low shelf", s.F, s.collateralDb, verdictName (v));
            check (s.collateralDb < 1.0f, "collateral: a half-sized correct shelf adds nothing far from the defect, got " + std::to_string (s.collateralDb));
            check (v == Verdict::partial, "verdict: a half-sized correct shelf is partial");

            // The exact inverse plus a stray +4 dB band two octaves up: that 4 dB
            // is damage, and is what collateral reports.
            auto stray = bands (BandType::bell, 250.0f, 0.7f, -5.0f);
            stray[1].enabled = true;  stray[1].type = BandType::bell;  stray[1].frequencyHz = 1000.0f;  stray[1].q = 0.7f;  stray[1].gainDb = 4.0f;
            const auto sStray = score (item, material, stray, {});
            std::printf ("  %-34s F %+.2f  collateral %.1f\n", "inverse plus a stray +4 at 1 kHz", sStray.F, sStray.collateralDb);
            checkClose (sStray.collateralDb, 4.0, 1.5, "collateral: a stray +4 dB band two octaves away reports about 4 dB");
        }

        // A shelf is judged in its plateau, not at its corner, where the defect
        // is at half gain and an inverse shelf set an octave low read as overshoot.
        {
            const auto brightItem     = eqItem (recipeNamed ("highshelf_6000_+4"));
            const auto brightMaterial = prepareMaterial (brightItem, pink, sampleRate);

            const auto lowCorner = bands (BandType::highShelf, 4000.0f, 0.707f, -5.0f);
            const auto sLow      = score (brightItem, brightMaterial, lowCorner, {});
            const auto vLow      = verdict (brightItem, brightMaterial, sLow, lowCorner, {});
            std::printf ("  %-34s F %+.2f  centre %.1f  -> %s\n", "-5 shelf at 4k vs +4 at 6k", sLow.F, sLow.centreResidualDb, verdictName (vLow));
            check (vLow == Verdict::partial, "verdict: an inverse shelf an octave low is partial, not an overshoot");

            const auto exact = bands (BandType::highShelf, 6000.0f, 0.707f, -4.0f);
            const auto sExact = score (brightItem, brightMaterial, exact, {});
            check (verdict (brightItem, brightMaterial, sExact, exact, {}) == Verdict::full, "verdict: the exact inverse shelf is full");
        }

        // Declining to touch over-compression is partial only when the clip does
        // not look squashed by the prompt's own line; below it, nothing is wrong.
        {
            auto ocItem = dynamicsItem (Degradation::Kind::overCompression, "hits");
            const auto ocMaterial = prepareMaterial (ocItem, synthetic ("hits"), sampleRate);
            auto s = score (ocItem, ocMaterial, {}, {});
            std::printf ("  over-compression untouched: PSR before %.1f\n", s.psrBefore);

            s.psrBefore = thresholds::squashedPsrDb + 4.0f;
            check (verdict (ocItem, ocMaterial, s, {}, {}) == Verdict::partial, "verdict: declining an unsquashed-looking clip is partial");
            s.psrBefore = thresholds::squashedPsrDb - 2.0f;
            check (verdict (ocItem, ocMaterial, s, {}, {}) == Verdict::wrong, "verdict: declining a squashed clip is wrong");
        }
    }

    //==========================================================================
    /** eval/items.json is data the battery runs on; a malformed entry should
        fail here rather than after the inference has been paid for.
    */
    void testItemsFile()
    {
       #if defined (AA_EVAL_ITEMS)
        const juce::File file { AA_EVAL_ITEMS };
       #else
        const juce::File file;
       #endif

        if (! file.existsAsFile())
        {
            std::printf ("items file: %s not present, skipped\n", file.getFullPathName().toRawUTF8());
            return;
        }

        std::vector<Item> items;
        juce::String      error;

        const auto loaded = loadItems (file, items, error);
        check (loaded, "items file loads: " + error.toStdString());

        if (! loaded)
            return;

        std::map<std::string, int> perFamily, perMode;
        std::map<std::string, std::vector<EqStage>> recipesSeen;
        int synthetic = 0, legacy = 0;

        for (const auto& item : items)
        {
            ++perFamily[familyName (item.family)];
            ++perMode[modeName (item.mode)];

            if (item.isSynthetic())
            {
                ++synthetic;

                juce::AudioBuffer<float> buffer;
                check (aa::tests::material::makeSynthetic (item.syntheticName(), 48000.0, 1.0, buffer),
                       item.id.toStdString() + ": synthetic source " + item.syntheticName().toStdString() + " exists");
            }

            if (item.family == Family::legacy)
                ++legacy;

            if (item.deg.isEq())
                recipesSeen.emplace (item.deg.recipe.toStdString(), item.deg.stages);

            // A sentence is what gets sent; blind modes carry a generic one and
            // instructed modes a specific one, but none may be empty.
            check (item.sentence.isNotEmpty(), item.id.toStdString() + ": has a sentence");

            // An EQ defect in the audio is never run blind. Two batteries showed
            // the blind modes scoring the model's prior about instruments rather
            // than a diagnosis - the same cut near 250 Hz for every defect - which
            // is what a 10-band table with no reference and no ears can support.
            // A bad preset may be blind: the defect is in the settings it reads.
            if (item.family == Family::eq)
                check (item.mode == Mode::instructedNamed || item.mode == Mode::instructedVocabulary,
                       item.id.toStdString() + ": an EQ item is instructed only");
        }

        std::printf ("items file: %d items, %d synthetic, %d legacy, %d distinct EQ recipes\n",
                     static_cast<int> (items.size()), synthetic, legacy, static_cast<int> (recipesSeen.size()));

        for (const auto& [name, count] : perFamily)
            std::printf ("  family %-11s %d\n", name.c_str(), count);

        for (const auto& [name, count] : perMode)
            std::printf ("  mode   %-11s %d\n", name.c_str(), count);

        checkEqual (legacy, 7, "items file carries the seven CalibrationProbe cases");
        check (perFamily["control"] >= 10, "items file has at least ten clean controls");

        // Every recipe the file declares has to be one the oracle can undo: run
        // each distinct one once, on pink, and hold it to the same F > 0.95.
        const auto pink = aa::tests::material::makeSteadyNoise (sampleRate, eqClipSeconds, -6.0f);

        for (const auto& [name, stages] : recipesSeen)
        {
            Recipe recipe { name.c_str(), stages };
            const auto item     = eqItem (recipe);
            const auto material = prepareMaterial (item, pink, sampleRate);

            MaterialEq eq;
            bool applied = false;
            const auto oracle = runOracle (item, material, eq, &applied);

            check (applied && oracle.F > 0.95f, name + " (from items.json): oracle F > 0.95, got " + std::to_string (oracle.F));
        }
    }
}

//==============================================================================
int main (int argc, char* argv[])
{
    std::printf ("RestoreTests\n\n");

    // An optional substring picks one section, for iterating on it.
    const std::string only = argc > 1 ? argv[1] : "";

    const std::pair<const char*, void (*)()> sections[] =
    {
        { "oracle",     testOracleAndNoMove },
        { "random",     testRandomBelowOracle },
        { "rank",       testCurveAndAudioAgree },
        { "preset",     testBadPresetAndControl },
        { "visibility", testVisibilityTag },
        { "dynamics",   testDynamics },
        { "verdict",    testVerdict },
        { "items",      testItemsFile },
    };

    for (const auto& [name, run] : sections)
    {
        if (! only.empty() && std::string (name).find (only) == std::string::npos)
            continue;

        const auto started = std::chrono::steady_clock::now();
        run();
        const auto seconds = std::chrono::duration<double> (std::chrono::steady_clock::now() - started).count();
        std::printf ("  [%s: %.1f s]\n\n", name, seconds);
    }

    return reportChecks();
}
