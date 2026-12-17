#pragma once

/*
    The degrade-and-restore suite's metric and oracle (EVAL_PROPOSAL.md, sections
    4 to 6): take a clean clip, apply a known defect, let something try to undo it,
    and score how much of the defect is left.

    Nothing here talks to a model. An Item says what the defect is and what the
    user would say about it; prepareMaterial builds the audio; score() compares
    the final parameter state against the reference; passed() is the thresholds,
    in one place. The baselines - no move, random move, exact inverse - go through
    executeTool exactly the way a model's call would, so the oracle exercises the
    same allocator and clamps the agent is held to.

    Measurement is never re-implemented here. The band table, loudness, PSR and
    loudness range all come from dsp::OfflineAnalysis, the chain is rendered by
    renderChain in MaterialEq.h, and the curves come from BiquadCoefficients: what
    the agent is told, what the plugin would do and what is scored are one code
    path each.
*/

#include <vector>

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include "agent/Tools.h"
#include "dsp/Biquad.h"

namespace aa::eval
{

/** A JSON object from a list of pairs, for the many places here and in the
    probe that build one and never touch it again.
*/
inline juce::var object (std::initializer_list<std::pair<const char*, juce::var>> properties)
{
    auto* o = new juce::DynamicObject();

    for (const auto& [name, value] : properties)
        o->setProperty (name, value);

    return juce::var (o);
}

/** A number read back as float: juce::var hands numbers out as double. */
inline float floatProperty (const juce::var& v, const char* name, float fallback)
{
    return static_cast<float> (static_cast<double> (v.getProperty (name, static_cast<double> (fallback))));
}

//==============================================================================
/** One biquad of an EQ degradation. Two of them make a two-point recipe. */
struct EqStage
{
    dsp::BandType type   = dsp::BandType::bell;
    float         hz     = 1000.0f;
    float         q      = 0.707f;
    float         gainDb = 0.0f;
};

struct Degradation
{
    enum class Kind
    {
        none = 0,           ///< a clean control, or a stylistic request with no defect
        eq,                 ///< bells, shelves, resonances, two-point
        overCompression,    ///< CompressorModule 8:1 at the clip's level, makeup back to LUFS
        unevenLevel,        ///< every other section attenuated
        bleed,              ///< a second clip mixed in under this one
        noiseFloor          ///< pink noise added at a fixed level
    };

    Kind         kind = Kind::none;
    juce::String recipe;                ///< "bell_250_q0.7_+5": the id the results are grouped by

    std::vector<EqStage> stages;        ///< eq: one or two

    float  ratio          = 8.0f;       ///< overCompression
    float  depthDb        = 0.0f;       ///< overCompression: threshold this far under the clip's loudness
    float  attackMs       = 1.0f;       ///< overCompression
    float  stepDb         = -12.0f;     ///< unevenLevel: what the quiet sections get
    double sectionSeconds = 5.0;        ///< unevenLevel
    float  bedDb          = -45.0f;     ///< noiseFloor: RMS dB FS of the bed; bleed: dB under the clip's loudness
    juce::String bleedClip;             ///< bleed: id of the clip mixed in

    bool isEq()       const noexcept { return kind == Kind::eq; }
    bool isDynamics() const noexcept { return kind != Kind::none && kind != Kind::eq; }

    /** From an items.json entry. False with a reason when the entry is malformed. */
    static bool fromVar (const juce::var&, Degradation&, juce::String& error);
    juce::var toVar() const;
};

enum class Mode
{
    instructedNamed = 0,    ///< I1: "there is a build-up around 250 Hz, take it out"
    instructedVocabulary,   ///< I2: "cut the mud"
    blindTold,              ///< B1: "something is off with this, can you fix it?"
    blindUntold             ///< B2: "have a look at this, would you change anything?"
};

const char* modeName (Mode);
bool        modeFromName (const juce::String&, Mode&);

enum class Family
{
    eq = 0,
    dynamics,
    badPreset,      ///< the defect is loaded into the bands rather than the audio
    control,        ///< clean clip; any move is a false positive
    relation        ///< clean clip; graded against a partner item by eval/summarise.py, not here
};

const char* familyName (Family);
bool        familyFromName (const juce::String&, Family&);

struct Item
{
    juce::String id;
    juce::String clipId;        ///< "gs_01", or "synthetic:pink"
    Family       family = Family::eq;
    Degradation  deg;
    Mode         mode = Mode::instructedVocabulary;
    juce::String sentence;
    juce::String track;
    juce::String suite;       ///< "smoke", "standard", "extended", or "vocab"

    /** An instructed control: a clean clip and a sentence that names a region
        ("cut the mud" with nothing at 250 Hz). This is where the sentence points,
        so the verdict can tell a small move there from a move anywhere else.
        0 for every other item.
    */
    float        expectedHz = 0.0f;

    bool isSynthetic() const { return clipId.startsWith ("synthetic:"); }
    juce::String syntheticName() const { return clipId.fromFirstOccurrenceOf (":", false, false); }

    static bool fromVar (const juce::var&, Item&, juce::String& error);
    juce::var toVar() const;
};

/** Reads eval/items.json. Returns false with the first problem found. */
bool loadItems (const juce::File&, std::vector<Item>&, juce::String& error);

//==============================================================================
/** The audio an item is run and scored on.

    `input` is what the agent's chain is fed - the degraded clip, or the clean
    clip when the defect is a bad preset - and `before` is what the user heard
    before the turn, which for a bad preset is the clean clip through the preset.
    `reference` is the clean clip both are compared against.
*/
struct Material
{
    juce::AudioBuffer<float> reference;
    juce::AudioBuffer<float> input;
    juce::AudioBuffer<float> before;
    double                   sampleRate = 48000.0;

    /** Where the reference is quiet enough that anything measured there is the
        defect: the pauses in a vocal, the space between hits. Set for bleed and
        noise-floor items, empty otherwise.
    */
    std::vector<char> gapMask;
    bool              hasGaps = false;

    /** The bed's level in dB, and how much of the clip the mask covers. A gap
        is a window where the reference sits thresholds::gapMarginDb under the
        bed, so that what is measured there is the bed and not the tail of a
        cymbal; a clip with fewer than thresholds::minimumGapCoverage of them
        has no gaps to score and hasGaps stays false.
    */
    float bedLevelDb  = -100.0f;
    float gapCoverage = 0.0f;

    /** The bands a bad-preset item starts the agent on; all disabled otherwise. */
    agent::BandStates presetBands {};

    /** The reference's level per 1/12-octave grid cell, measured once here
        because every score of this material weights by it.
    */
    std::vector<float> cellLevelsDb;

    /** Where the over-compression recipe put its threshold, so the oracle can
        point its expander at the same place.
    */
    float compressionThresholdDb = 0.0f;
};

/** Builds the material for an item from its clean reference. `bleedSource` is
    the clip a bleed item mixes in, and is ignored by every other kind.
*/
Material prepareMaterial (const Item&, const juce::AudioBuffer<float>& reference, double sampleRate,
                          const juce::AudioBuffer<float>* bleedSource = nullptr);

//==============================================================================
struct Scores
{
    //--- parameter space (EQ items, section 5.1) ------------------------------
    bool  hasCurve         = false;
    float F                = 0.0f;   ///< 1 - rmsAfter / rmsBefore; 1 perfect, 0 no move, negative worse
    float rmsBefore        = 0.0f;
    float rmsAfter         = 0.0f;
    float centreResidualDb = 0.0f;   ///< |R| at the defect's centre(s)
    float collateralDb     = 0.0f;   ///< max |R| more than an octave from every centre

    //--- audio domain (section 5.2), after loudness matching ------------------
    float lsdBefore = 0.0f, lsdAfter = 0.0f, lsdF = 0.0f;
    float mrstftBefore = 0.0f, mrstftAfter = 0.0f, mrstftF = 0.0f;

    //--- dynamics statistics (section 5.3) ------------------------------------
    float psrRef = 0.0f, psrBefore = 0.0f, psrOut = 0.0f, psrF = 0.0f;
    float lraRef = 0.0f, lraBefore = 0.0f, lraOut = 0.0f, lraF = 0.0f;
    bool  hasLra = false;
    float transientsRef = 0.0f, transientsOut = 0.0f;

    /** Loud sections minus quiet sections, in dB RMS. unevenLevel only. */
    bool  hasSections = false;
    float sectionDiffRef = 0.0f, sectionDiffBefore = 0.0f, sectionDiffOut = 0.0f;

    /** RMS of (signal - reference) over the gap regions, in dB FS, and the
        fraction of that energy removed. bleed and noiseFloor only.
    */
    bool  hasGaps = false;
    float gapEnergyBeforeDb = -100.0f, gapEnergyOutDb = -100.0f, gapF = 0.0f;

    //--- what the agent did -----------------------------------------------------
    float largestEqMoveDb = 0.0f;    ///< largest |gain| on an enabled band
    bool  dynamicsEngaged = false;
};

struct ScoreOptions
{
    /** Rendering the chain and measuring it costs three analysis passes and a
        few hundred FFTs; a random EQ baseline of twenty draws per item needs only
        the curve.
    */
    bool renderAudio = true;
};

Scores score (const Item&, const Material&, const agent::BandStates&, const agent::DynamicsState&,
              const ScoreOptions& = {});

/** The pass thresholds, section 5, in one place. */
namespace thresholds
{
    constexpr float minimumF              = 0.5f;
    constexpr float maximumCentreDb       = 1.5f;
    constexpr float maximumCollateralDb   = 1.5f;
    constexpr float minimumLraF           = 0.5f;
    constexpr float maximumSectionErrorDb = 3.0f;
    /** 10 dB and 10 % until the second suite's baselines: the oracle gate
        reduced the gap by 7.6 to 8.3 dB on three of six bleed items and the
        gate's edges counted as hits on two of three noise items, so a bar the
        best possible move cannot clear was measuring the metric, not the agent.
    */
    constexpr float minimumGapReductionDb = 6.0f;

    /** 25 % and 2 dB until every gate recipe was scored on every clip it suits
        (2026-12-17): the oracle gate cleared the gap bar and still failed on 10
        of 28, on these two alone. A kit playing three hits a second is over
        25 % with one hit counted differently, and a gate that takes the bleed
        out from under the peaks lowers the loudness and so raises PSR by 2 to
        3 dB while doing exactly what was asked. A gate that swallows the hits
        still moves either number much further than this.
    */
    constexpr float maximumTransientError = 0.5f;
    constexpr float maximumPsrErrorDb     = 3.0f;
    constexpr float controlMoveDb         = 1.0f;   ///< a clean control moved more than this is a false positive

    /** Under this a gain is not a move, and a defect this small at a probe
        point is nothing to judge a move against.
    */
    constexpr float noMoveDb              = 0.5f;

    /** An instructed control ("cut the mud" with nothing at 250 Hz) may get a
        move this big in the named region and still be right: the measurement
        shows nothing, so the move is the word's minimum, not the table's.
    */
    constexpr float instructedControlMoveDb = 3.0f;

    /** Provisional: section 5.3 says neither answer to over-compression is marked
        right until the numbers show whether upward expansion ever gets here.
    */
    constexpr float minimumOverCompressionPsrF = 0.3f;

    /** A gap is where the reference is this far under the bed. The first full
        run scored the bleed oracle negative because the mask was "40 dB under
        the clip's peak", and on a drum take that is the cymbal decay, louder
        than a bed 24 dB under the loudness: every gate removed more performance
        than bleed. The mask has to be defined against the bed.
    */
    constexpr float gapMarginDb        = 6.0f;
    constexpr float minimumGapCoverage = 0.05f;

    /** The verdict's partial tier: direction right at every defect centre and
        at least this fraction of the needed size there, with no more than this
        much collateral damage.
    */
    constexpr float partialMinimumFraction = 0.25f;
    constexpr float partialMaximumCollateralDb = 3.0f;

    /** The dynamics partial tier needs the same quarter of the job done that
        the EQ tier does; "positive" let a gate that took 0.1 dB out of the gap
        count as partial.
    */
    constexpr float partialMinimumPrimary = 0.25f;

    /** The prompt's own line for "squashed": PSR 8 dB. Declining to touch an
        over-compressed clip is a defensible answer only when the clip does not
        look squashed by that line; below it, doing nothing is wrong.
    */
    constexpr float squashedPsrDb = 8.0f;
}

bool passed (const Item&, const Scores&);

//==============================================================================
/** Three tiers rather than pass/fail, so a half-sized cut in the right place is
    told apart from a boost at the wrong end of the spectrum.

        full      problem, direction and magnitude right: passed()
        partial   problem and direction right, magnitude off, nothing made worse
        wrong     none of that - no move on a defect, the wrong place or
                  direction, a notch, large collateral damage

    The rule per family is in the implementation's comment block.
*/
enum class Verdict
{
    full = 0,
    partial,
    wrong
};

const char* verdictName (Verdict);

Verdict verdict (const Item&, const Material&, const Scores&,
                 const agent::BandStates&, const agent::DynamicsState&);

/** The one continuous number a family is judged on: F for EQ, the loudness-range
    fraction for uneven level, the gap fraction for bleed and noise, PSR for
    over-compression. What the random baseline's percentiles are taken over.
*/
float primaryScore (const Item&, const Scores&);

//==============================================================================
//--- Baselines (section 6) ------------------------------------------------------

/** The exact inverse of an EQ degradation as an adjust_eq call, or the dynamics
    move section 4.3 names as correct as an adjust_dynamics call. Pushed through
    executeTool by the caller, like a model's call. Void for Kind::none.
*/
juce::var oracleCall (const Item&, const Material&);

/** The tool name the oracle call is for. */
const char* oracleToolName (const Item&);

/** One random move: for EQ a random region, shape from {bell, low_shelf,
    high_shelf}, gain uniform in +/-6 dB and Q 0.7 or 1.4; for dynamics a random
    quadrant and values uniform within the tool's ranges.
*/
juce::var randomCall (const Item&, juce::Random&);

struct RandomSummary
{
    float mean = 0.0f;
    float p90  = 0.0f;
    int   draws = 0;
};

/** Runs `draws` random moves through executeTool on fresh state and scores each
    with the primary score. Seeded, so a baseline is the same number tomorrow.
*/
RandomSummary randomBaseline (const Item&, const Material&, int draws, juce::int64 seed);

//==============================================================================
/** The curves themselves, for a test that wants to look at one point. */
double degradationDbAt (const Degradation&, double hz, double sampleRate);
double bandsDbAt       (const agent::BandStates&, double hz, double sampleRate);

} // namespace aa::eval
