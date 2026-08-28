#include "CompressorDisplay.h"

using namespace aa::ui;

namespace
{
    constexpr float meterFloorDb = -24.0f;   // the bar reads magnitude against this
    constexpr int   meterWidth   = 30;

    /** How long the meter holds a peak before it starts falling, in timer ticks. */
    constexpr int holdTicks = 18;

    /** dB the held peak falls per tick once the hold expires. At 30 Hz this is
        about 12 dB a second: slow enough to read, fast enough to be about now.
    */
    constexpr float holdFallDb = 0.4f;

    /** How fast the bar itself follows the reduction. The reduction is already
        an envelope; this only keeps the bar from flickering between blocks.
    */
    constexpr float meterSmoothing = 0.35f;
}

//==============================================================================
CompressorDisplay::CompressorDisplay (juce::AudioProcessorValueTreeState& stateToUse,
                                      const aa::dsp::CompressorModule& compressorToUse)
    : apvts (stateToUse),
      compressor (compressorToUse)
{
    for (const auto* id : { aa::params::compEnabledId, aa::params::compThresholdId,
                            aa::params::compRatioId, aa::params::compKneeId,
                            aa::params::compMakeupId, aa::params::compActsOnId,
                            aa::params::compRangeId })
        apvts.addParameterListener (id, this);

    startTimerHz (30);
}

CompressorDisplay::~CompressorDisplay()
{
    for (const auto* id : { aa::params::compEnabledId, aa::params::compThresholdId,
                            aa::params::compRatioId, aa::params::compKneeId,
                            aa::params::compMakeupId, aa::params::compActsOnId,
                            aa::params::compRangeId })
        apvts.removeParameterListener (id, this);
}

//==============================================================================
void CompressorDisplay::parameterChanged (const juce::String&, float)
{
    // Called from whichever thread moved the parameter, the audio thread
    // included. Only flag; the timer does the repaint.
    parametersDirty = true;
}

void CompressorDisplay::timerCallback()
{
    // Hidden behind the other tab: the meter has nobody to show and the curve
    // cannot have changed on screen. Keep the flag for when it comes back.
    if (! isShowing())
        return;

    const auto change = compressor.getGainChangeDb();

    const auto previous     = displayedGainDb;
    const auto previousHeld = heldGainDb;
    displayedGainDb += (change - displayedGainDb) * meterSmoothing;

    // Held by magnitude, not by sign: the processor can be pushing the gain up
    // as well as pulling it down, and the peak worth holding is the biggest move
    // in whichever direction it went.
    if (std::abs (displayedGainDb) >= std::abs (heldGainDb))
    {
        heldGainDb    = displayedGainDb;
        holdCountdown = holdTicks;
    }
    else if (holdCountdown > 0)
    {
        --holdCountdown;
    }
    else
    {
        heldGainDb = heldGainDb > 0.0f ? juce::jmax (0.0f, heldGainDb - holdFallDb)
                                       : juce::jmin (0.0f, heldGainDb + holdFallDb);
    }

    // Repaint on what actually moved, not on the countdown. Testing holdCountdown
    // instead misses both ends: it goes false on the very tick the held line
    // starts falling, so a peak left the screen claiming a reduction that had
    // stopped, and it is re-armed on every tick of a steady reduction, so a
    // motionless meter repainted at 30 Hz forever.
    if (parametersDirty.exchange (false)
        || std::abs (displayedGainDb - previous) > 0.01f
        || std::abs (heldGainDb - previousHeld) > 0.001f)
        repaint();
}

//==============================================================================
aa::dsp::CompressorSettings CompressorDisplay::readSettings() const
{
    const auto read = [this] (const char* id) { return theme::readParameter (apvts, id); };

    aa::dsp::CompressorSettings settings;
    settings.enabled     = read (aa::params::compEnabledId) > 0.5f;
    settings.thresholdDb = read (aa::params::compThresholdId);
    settings.ratio       = read (aa::params::compRatioId);
    settings.kneeDb      = read (aa::params::compKneeId);
    settings.makeupDb    = read (aa::params::compMakeupId);
    settings.rangeDb     = read (aa::params::compRangeId);
    settings.actsOn      = read (aa::params::compActsOnId) > 0.5f ? aa::dsp::DynamicsTarget::quiet
                                                                  : aa::dsp::DynamicsTarget::loud;

    // Attack, release and the sidechain shape what the detector sees over time.
    // A transfer curve is a statement about steady levels, so they have nothing
    // to say here and are deliberately not read.
    return settings;
}

//==============================================================================
float CompressorDisplay::dbToX (float decibels) const
{
    const auto proportion = (decibels - lowestDb) / -lowestDb;
    return plotArea.getX() + proportion * plotArea.getWidth();
}

float CompressorDisplay::xToDb (float x) const
{
    const auto proportion = (x - plotArea.getX()) / juce::jmax (1.0f, plotArea.getWidth());
    return lowestDb + proportion * -lowestDb;
}

float CompressorDisplay::dbToY (float decibels) const
{
    const auto proportion = (decibels - lowestDb) / -lowestDb;
    return plotArea.getBottom() - proportion * plotArea.getHeight();
}

//==============================================================================
void CompressorDisplay::resized()
{
    auto area = getLocalBounds().toFloat().reduced (8.0f);

    meterArea = area.removeFromRight (static_cast<float> (meterWidth));
    area.removeFromRight (10.0f);

    /*
        The plot is square. Both axes are the same quantity on the same scale, so
        anything else would tilt the 1:1 line and make a 2:1 ratio look like
        something else entirely depending on how the window was dragged.
    */
    const auto side = juce::jmin (area.getWidth(), area.getHeight());

    plotArea = area.withSizeKeepingCentre (side, side);
}

//==============================================================================
void CompressorDisplay::paint (juce::Graphics& g)
{
    g.fillAll (theme::panel);

    const auto settings = readSettings();

    drawGrid (g);
    drawCurve (g, settings);
    drawKneePoint (g, settings);
    drawMeter (g);

    if (! settings.enabled)
    {
        g.setColour (theme::label);
        g.setFont (12.0f);
        g.drawText ("Dynamics off - drag the curve or ask for it",
                    plotArea.withHeight (18.0f).translated (0.0f, plotArea.getHeight() * 0.5f),
                    juce::Justification::centred);
    }
}

void CompressorDisplay::drawGrid (juce::Graphics& g) const
{
    g.setColour (theme::gridStrong);
    g.drawRect (plotArea, 1.0f);

    for (float decibels = lowestDb; decibels <= 0.0f; decibels += 12.0f)
    {
        const auto x = dbToX (decibels);
        const auto y = dbToY (decibels);

        const auto strong = juce::approximatelyEqual (decibels, 0.0f);

        g.setColour (strong ? theme::gridStrong : theme::grid);
        g.drawVerticalLine   (juce::roundToInt (x), plotArea.getY(), plotArea.getBottom());
        g.drawHorizontalLine (juce::roundToInt (y), plotArea.getX(), plotArea.getRight());

        if (decibels > lowestDb && ! strong)
        {
            g.setColour (theme::label);
            g.setFont (9.5f);
            g.drawText (juce::String (juce::roundToInt (decibels)),
                        juce::Rectangle<float> (x + 3.0f, plotArea.getBottom() - 13.0f, 26.0f, 12.0f),
                        juce::Justification::centredLeft);
        }
    }

    // Unity: what the level would be with no compressor at all. Everything the
    // module does is the gap between this line and the curve.
    g.setColour (theme::unity);

    const juce::Line<float> unity { plotArea.getX(), plotArea.getBottom(),
                                    plotArea.getRight(), plotArea.getY() };

    const float dashes[] { 3.0f, 3.0f };
    g.drawDashedLine (unity, dashes, 2, 1.0f);
}

void CompressorDisplay::drawCurve (juce::Graphics& g, const aa::dsp::CompressorSettings& settings) const
{
    // The knee, shaded, so its width is something you can see rather than a
    // number in a box.
    if (settings.enabled && settings.kneeDb > 0.0f)
    {
        const auto left  = dbToX (settings.thresholdDb - settings.kneeDb * 0.5f);
        const auto right = dbToX (settings.thresholdDb + settings.kneeDb * 0.5f);

        g.setColour (theme::band.withAlpha (0.12f));
        g.fillRect (juce::Rectangle<float> (left, plotArea.getY(),
                                            right - left, plotArea.getHeight()));
    }

    juce::Path path;

    for (int pixel = 0; pixel <= juce::roundToInt (plotArea.getWidth()); ++pixel)
    {
        const auto x       = plotArea.getX() + static_cast<float> (pixel);
        const auto inputDb = xToDb (x);

        /*
            Makeup gain is part of the curve, because it is part of what leaves
            the plugin. A transfer curve that showed only the reduction would sit
            below unity while the audio was in fact louder, which is precisely the
            confusion makeup gain causes in the first place.
        */
        const auto outputDb = settings.enabled
                                ? inputDb + aa::dsp::CompressorModule::computeGainDb (inputDb, settings)
                                      + settings.makeupDb
                                : inputDb;

        // Clamped to the plot rather than to a little above it: upward processing
        // can push the curve a long way past 0 dB and it would draw over the grid.
        const auto y = dbToY (juce::jlimit (lowestDb, 0.0f, outputDb));

        if (pixel == 0)
            path.startNewSubPath (x, y);
        else
            path.lineTo (x, y);
    }

    g.setColour (settings.enabled ? theme::curve : theme::curve.withAlpha (0.25f));
    g.strokePath (path, juce::PathStrokeType (1.8f));
}

juce::Point<float> CompressorDisplay::kneePointPosition (const aa::dsp::CompressorSettings& settings) const
{
    // Where the node is drawn is also where it can be grabbed, so the two read
    // the same line rather than agreeing by inspection.
    return { dbToX (settings.thresholdDb),
             dbToY (juce::jlimit (lowestDb, 0.0f,
                                  settings.thresholdDb
                                      + aa::dsp::CompressorModule::computeGainDb (settings.thresholdDb, settings)
                                      + settings.makeupDb)) };
}

void CompressorDisplay::drawKneePoint (juce::Graphics& g, const aa::dsp::CompressorSettings& settings) const
{
    if (! settings.enabled)
        return;

    const auto centre = kneePointPosition (settings);

    const juce::Rectangle<float> node { centre.x - 5.0f, centre.y - 5.0f, 10.0f, 10.0f };

    g.setColour (theme::panel);
    g.fillEllipse (node);

    g.setColour (theme::curve);
    g.drawEllipse (node, 1.6f);

    // Below 1:1 the processor works upward, and the ratio is written the other
    // way round - the same wording the parameter and the agent use.
    const auto ratioText = settings.ratio < 1.0f
                             ? "1:" + juce::String (1.0f / settings.ratio, 1)
                             : juce::String (settings.ratio, 1) + ":1";

    const auto sideText = settings.actsOn == aa::dsp::DynamicsTarget::quiet ? " dB down, "
                                                                            : " dB up, ";

    g.setColour (theme::label);
    g.setFont (10.0f);
    g.drawText (juce::String (settings.thresholdDb, 1) + sideText + ratioText,
                juce::Rectangle<float> (plotArea.getX() + 6.0f, plotArea.getY() + 4.0f, 160.0f, 13.0f),
                juce::Justification::centredLeft);
}

void CompressorDisplay::drawMeter (juce::Graphics& g) const
{
    auto bar = meterArea.reduced (0.0f, 2.0f);
    bar.removeFromBottom (16.0f);

    // The caption gets a strip of its own rather than sitting over the bar: any
    // gain change at all used to paint the fill straight through the letters.
    const auto captionArea = bar.removeFromTop (12.0f);

    g.setColour (theme::grid);
    g.fillRect (bar);

    /*
        The bar reads magnitude and grows downwards from the top whichever way the
        gain went; the colour is what says which way. Two bars growing from a
        centre line would halve the resolution of the reading that matters most -
        a compressor working - to make room for one that is rarer.
    */
    const auto changeToY = [&bar] (float decibels)
    {
        const auto proportion = juce::jlimit (0.0f, 1.0f, std::abs (decibels) / -meterFloorDb);
        return bar.getY() + proportion * bar.getHeight();
    };

    const auto colourFor = [] (float decibels)
    {
        return decibels < 0.0f ? theme::meter : theme::boost;
    };

    if (std::abs (displayedGainDb) > 0.0f)
    {
        g.setColour (colourFor (displayedGainDb).withAlpha (0.8f));
        g.fillRect (bar.withBottom (changeToY (displayedGainDb)));
    }

    if (std::abs (heldGainDb) > 0.05f)
    {
        g.setColour (colourFor (heldGainDb));
        g.drawHorizontalLine (juce::roundToInt (changeToY (heldGainDb)),
                              bar.getX(), bar.getRight());
    }

    g.setColour (theme::label);
    g.setFont (9.5f);

    // Signed, so a boost cannot be misread as a reduction of the same size.
    g.drawText ((displayedGainDb > 0.0f ? "+" : "") + juce::String (displayedGainDb, 1),
                meterArea.withTop (bar.getBottom()),
                juce::Justification::centredTop);

    g.drawText ("GAIN", captionArea, juce::Justification::centredTop);
}

//==============================================================================
void CompressorDisplay::mouseDown (const juce::MouseEvent& event)
{
    if (! plotArea.contains (event.position))
        return;

    const auto settings = readSettings();

    /*
        The drag has to start on the node, the way it does on the EQ curve. Taking
        any point in the square meant a single click anywhere in a 450 px plot -
        to focus the window, to dismiss a menu - threw the threshold to wherever
        the pointer happened to be and switched the compressor on to do it. The
        radius is the EQ's, so the two tabs answer to the same gesture.
    */
    constexpr float grabRadius = 12.0f;

    const auto node = kneePointPosition (settings);

    if (settings.enabled && node.getDistanceFrom (event.position) > grabRadius)
        return;

    /*
        Dragging the curve of a switched-off compressor switches it on. It is the
        same rule adjust_dynamics follows, and for the same reason: nobody drags
        a control they mean to have no effect, and the alternative is a gesture
        that silently does nothing.
    */
    if (! settings.enabled)
        setParameter (aa::params::compEnabledId, 1.0f);

    dragging       = true;
    dragStartRatio = settings.ratio;

    beginGesture (aa::params::compThresholdId);
    beginGesture (aa::params::compRatioId);

    mouseDrag (event);
}

void CompressorDisplay::mouseDrag (const juce::MouseEvent& event)
{
    if (! dragging)
        return;

    // Sideways is the threshold, which is where compression starts. Downwards is
    // the ratio, which is how hard it holds - so pulling the knee down bends the
    // curve down, which is what it looks like it should do.
    setParameter (aa::params::compThresholdId,
                  juce::jlimit (-60.0f, 0.0f, xToDb (event.position.x)));

    const auto travel = static_cast<float> (event.getDistanceFromDragStartY())
                            / juce::jmax (1.0f, plotArea.getHeight());

    setParameter (aa::params::compRatioId,
                  juce::jlimit (0.1f, 20.0f, dragStartRatio * std::pow (8.0f, travel)));
}

void CompressorDisplay::mouseUp (const juce::MouseEvent&)
{
    if (! dragging)
        return;

    dragging = false;

    endGesture (aa::params::compThresholdId);
    endGesture (aa::params::compRatioId);
}

//==============================================================================
void CompressorDisplay::setParameter (const char* id, float value)
{
    theme::setParameter (apvts, id, value);
}

void CompressorDisplay::beginGesture (const char* id)
{
    theme::beginGesture (apvts, id);
}

void CompressorDisplay::endGesture (const char* id)
{
    theme::endGesture (apvts, id);
}
