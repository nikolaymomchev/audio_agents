#include "CompressorDisplay.h"

namespace
{
    const juce::Colour backgroundColour { 0xff1b1e24 };
    const juce::Colour gridColour       { 0xff2b303a };
    const juce::Colour gridStrongColour { 0xff3a414e };
    const juce::Colour textColour       { 0xff6e7787 };
    const juce::Colour curveColour      { 0xff7fd1ff };
    const juce::Colour unityColour      { 0xff4a5364 };
    const juce::Colour kneeColour       { 0xff5a86a8 };
    const juce::Colour meterColour      { 0xffe08a5a };

    constexpr float meterFloorDb = -24.0f;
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
                            aa::params::compMakeupId })
        apvts.addParameterListener (id, this);

    startTimerHz (30);
}

CompressorDisplay::~CompressorDisplay()
{
    for (const auto* id : { aa::params::compEnabledId, aa::params::compThresholdId,
                            aa::params::compRatioId, aa::params::compKneeId,
                            aa::params::compMakeupId })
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

    const auto reduction = compressor.getGainReductionDb();

    const auto previous = displayedReductionDb;
    displayedReductionDb += (reduction - displayedReductionDb) * meterSmoothing;

    if (displayedReductionDb <= heldReductionDb)
    {
        heldReductionDb = displayedReductionDb;
        holdCountdown   = holdTicks;
    }
    else if (holdCountdown > 0)
    {
        --holdCountdown;
    }
    else
    {
        heldReductionDb = juce::jmin (0.0f, heldReductionDb + holdFallDb);
    }

    if (parametersDirty.exchange (false)
        || std::abs (displayedReductionDb - previous) > 0.01f
        || holdCountdown > 0)
        repaint();
}

//==============================================================================
aa::dsp::CompressorSettings CompressorDisplay::readSettings() const
{
    const auto read = [this] (const char* id)
    {
        if (auto* value = apvts.getRawParameterValue (id))
            return value->load();

        jassertfalse;   // a parameter id that does not exist is a programming error
        return 0.0f;
    };

    aa::dsp::CompressorSettings settings;
    settings.enabled     = read (aa::params::compEnabledId) > 0.5f;
    settings.thresholdDb = read (aa::params::compThresholdId);
    settings.ratio       = read (aa::params::compRatioId);
    settings.kneeDb      = read (aa::params::compKneeId);
    settings.makeupDb    = read (aa::params::compMakeupId);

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
    g.fillAll (backgroundColour);

    const auto settings = readSettings();

    drawGrid (g);
    drawCurve (g, settings);
    drawKneePoint (g, settings);
    drawMeter (g);

    if (! settings.enabled)
    {
        g.setColour (textColour);
        g.setFont (12.0f);
        g.drawText ("Compressor off - drag the curve or ask for it",
                    plotArea.withHeight (18.0f).translated (0.0f, plotArea.getHeight() * 0.5f),
                    juce::Justification::centred);
    }
}

void CompressorDisplay::drawGrid (juce::Graphics& g) const
{
    g.setColour (gridStrongColour);
    g.drawRect (plotArea, 1.0f);

    for (float decibels = lowestDb; decibels <= 0.0f; decibels += 12.0f)
    {
        const auto x = dbToX (decibels);
        const auto y = dbToY (decibels);

        const auto strong = juce::approximatelyEqual (decibels, 0.0f);

        g.setColour (strong ? gridStrongColour : gridColour);
        g.drawVerticalLine   (juce::roundToInt (x), plotArea.getY(), plotArea.getBottom());
        g.drawHorizontalLine (juce::roundToInt (y), plotArea.getX(), plotArea.getRight());

        if (decibels > lowestDb && ! strong)
        {
            g.setColour (textColour);
            g.setFont (9.5f);
            g.drawText (juce::String (juce::roundToInt (decibels)),
                        juce::Rectangle<float> (x + 3.0f, plotArea.getBottom() - 13.0f, 26.0f, 12.0f),
                        juce::Justification::centredLeft);
        }
    }

    // Unity: what the level would be with no compressor at all. Everything the
    // module does is the gap between this line and the curve.
    g.setColour (unityColour);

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

        g.setColour (kneeColour.withAlpha (0.12f));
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
                                ? inputDb + aa::dsp::CompressorModule::computeReductionDb (inputDb, settings)
                                      + settings.makeupDb
                                : inputDb;

        const auto y = dbToY (juce::jlimit (lowestDb, 6.0f, outputDb));

        if (pixel == 0)
            path.startNewSubPath (x, y);
        else
            path.lineTo (x, y);
    }

    g.setColour (settings.enabled ? curveColour : curveColour.withAlpha (0.25f));
    g.strokePath (path, juce::PathStrokeType (1.8f));
}

void CompressorDisplay::drawKneePoint (juce::Graphics& g, const aa::dsp::CompressorSettings& settings) const
{
    if (! settings.enabled)
        return;

    const auto x = dbToX (settings.thresholdDb);
    const auto y = dbToY (juce::jlimit (lowestDb, 6.0f,
                                        settings.thresholdDb
                                            + aa::dsp::CompressorModule::computeReductionDb (settings.thresholdDb, settings)
                                            + settings.makeupDb));

    const juce::Rectangle<float> node { x - 5.0f, y - 5.0f, 10.0f, 10.0f };

    g.setColour (backgroundColour);
    g.fillEllipse (node);

    g.setColour (curveColour);
    g.drawEllipse (node, 1.6f);

    g.setColour (textColour);
    g.setFont (10.0f);
    g.drawText (juce::String (settings.thresholdDb, 1) + " dB, "
                    + juce::String (settings.ratio, 1) + ":1",
                juce::Rectangle<float> (plotArea.getX() + 6.0f, plotArea.getY() + 4.0f, 140.0f, 13.0f),
                juce::Justification::centredLeft);
}

void CompressorDisplay::drawMeter (juce::Graphics& g) const
{
    auto bar = meterArea.reduced (0.0f, 2.0f);
    bar.removeFromBottom (16.0f);

    g.setColour (gridColour);
    g.fillRect (bar);

    const auto reductionToY = [&bar] (float decibels)
    {
        const auto proportion = juce::jlimit (0.0f, 1.0f, decibels / meterFloorDb);
        return bar.getY() + proportion * bar.getHeight();
    };

    // Downwards from the top, because that is the direction the gain is going.
    if (displayedReductionDb < 0.0f)
    {
        g.setColour (meterColour.withAlpha (0.8f));
        g.fillRect (bar.withBottom (reductionToY (displayedReductionDb)));
    }

    if (heldReductionDb < -0.05f)
    {
        g.setColour (meterColour);
        g.drawHorizontalLine (juce::roundToInt (reductionToY (heldReductionDb)),
                              bar.getX(), bar.getRight());
    }

    g.setColour (textColour);
    g.setFont (9.5f);
    g.drawText (juce::String (-displayedReductionDb, 1),
                meterArea.withTop (bar.getBottom()),
                juce::Justification::centredTop);

    g.drawText ("GR", meterArea.withHeight (0.0f).translated (0.0f, -2.0f).withHeight (12.0f),
                juce::Justification::centredTop);
}

//==============================================================================
void CompressorDisplay::mouseDown (const juce::MouseEvent& event)
{
    if (! plotArea.contains (event.position))
        return;

    const auto settings = readSettings();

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
                  juce::jlimit (1.0f, 20.0f, dragStartRatio * std::pow (8.0f, travel)));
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
    if (auto* parameter = apvts.getParameter (id))
        parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
}

void CompressorDisplay::beginGesture (const char* id)
{
    if (auto* parameter = apvts.getParameter (id))
        parameter->beginChangeGesture();
}

void CompressorDisplay::endGesture (const char* id)
{
    if (auto* parameter = apvts.getParameter (id))
        parameter->endChangeGesture();
}
