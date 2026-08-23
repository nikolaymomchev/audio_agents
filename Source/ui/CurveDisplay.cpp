#include "CurveDisplay.h"

#include <cmath>

namespace
{
    const juce::Colour backgroundColour { 0xff1b1e24 };
    const juce::Colour gridColour       { 0xff2b303a };
    const juce::Colour gridStrongColour { 0xff3a414e };
    const juce::Colour textColour       { 0xff6e7787 };
    const juce::Colour summedColour     { 0xff7fd1ff };
    const juce::Colour bandColour       { 0xff5a86a8 };
    const juce::Colour spectrumColour   { 0xff8fa3b8 };

    constexpr float labelStripHeight = 16.0f;

    const float gridFrequencies[] = { 20.0f, 30.0f, 50.0f, 100.0f, 200.0f, 300.0f, 500.0f,
                                      1000.0f, 2000.0f, 3000.0f, 5000.0f, 10000.0f, 20000.0f };

    bool isLabelledFrequency (float hz)
    {
        return juce::approximatelyEqual (hz, 100.0f)
            || juce::approximatelyEqual (hz, 1000.0f)
            || juce::approximatelyEqual (hz, 10000.0f);
    }

    juce::String frequencyLabel (float hz)
    {
        return hz >= 1000.0f ? juce::String (hz / 1000.0f, 0) + "k"
                             : juce::String (hz, 0);
    }
}

//==============================================================================
CurveDisplay::CurveDisplay (juce::AudioProcessorValueTreeState& stateToUse,
                            const juce::AudioProcessor& processorToUse,
                            aa::dsp::SpectrumAnalyser& analyserToUse)
    : apvts (stateToUse), processor (processorToUse), analyser (analyserToUse)
{
    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
    {
        auto& cached = bandParameters[static_cast<size_t> (band)];

        cached.enabled   = apvts.getRawParameterValue (aa::params::bandId (band, "enabled"));
        cached.type      = apvts.getRawParameterValue (aa::params::bandId (band, "type"));
        cached.frequency = apvts.getRawParameterValue (aa::params::bandId (band, "freq"));
        cached.gain      = apvts.getRawParameterValue (aa::params::bandId (band, "gain"));
        cached.q         = apvts.getRawParameterValue (aa::params::bandId (band, "q"));

        for (auto* suffix : { "enabled", "type", "freq", "gain", "q" })
            apvts.addParameterListener (aa::params::bandId (band, suffix), this);
    }

    setWantsKeyboardFocus (false);
    startTimerHz (30);
}

CurveDisplay::~CurveDisplay()
{
    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
        for (auto* suffix : { "enabled", "type", "freq", "gain", "q" })
            apvts.removeParameterListener (aa::params::bandId (band, suffix), this);
}

//==============================================================================
void CurveDisplay::parameterChanged (const juce::String&, float)
{
    // Called from whichever thread moved the parameter — including the audio
    // thread during host automation. Only flag; the timer does the repaint.
    parametersDirty = true;
}

void CurveDisplay::timerCallback()
{
    // The arithmetic happens on the processor's timer now — the display only asks
    // whether anything new has been analysed since it last drew.
    const auto frames   = analyser.getFrameCount();
    const auto newAudio = frames != lastFrameCount;

    lastFrameCount = frames;

    if (parametersDirty.exchange (false) || newAudio)
        repaint();
}

void CurveDisplay::resized()
{
    plotArea = getLocalBounds().toFloat().reduced (8.0f);
    plotArea.removeFromBottom (labelStripHeight);
}

//==============================================================================
float CurveDisplay::frequencyToX (float frequencyHz) const
{
    const auto clamped    = juce::jlimit (minFrequency, maxFrequency, frequencyHz);
    const auto proportion = std::log (clamped / minFrequency) / std::log (maxFrequency / minFrequency);

    return plotArea.getX() + proportion * plotArea.getWidth();
}

float CurveDisplay::xToFrequency (float x) const
{
    const auto proportion = plotArea.getWidth() > 0.0f
                          ? juce::jlimit (0.0f, 1.0f, (x - plotArea.getX()) / plotArea.getWidth())
                          : 0.0f;

    return minFrequency * std::pow (maxFrequency / minFrequency, proportion);
}

float CurveDisplay::decibelsToY (float decibels) const
{
    const auto proportion = (juce::jlimit (-rangeDb, rangeDb, decibels) + rangeDb) / (2.0f * rangeDb);

    return plotArea.getBottom() - proportion * plotArea.getHeight();
}

float CurveDisplay::spectrumDbToY (float levelDb) const
{
    constexpr float quietest = -90.0f;
    constexpr float loudest  = -6.0f;

    const auto proportion = juce::jlimit (0.0f, 1.0f,
                                          (levelDb - quietest) / (loudest - quietest));

    return plotArea.getBottom() - proportion * plotArea.getHeight();
}

float CurveDisplay::yToDecibels (float y) const
{
    const auto proportion = plotArea.getHeight() > 0.0f
                          ? juce::jlimit (0.0f, 1.0f, (plotArea.getBottom() - y) / plotArea.getHeight())
                          : 0.5f;

    return proportion * 2.0f * rangeDb - rangeDb;
}

//==============================================================================
CurveDisplay::BandSnapshot CurveDisplay::readBand (int index) const
{
    const auto& cached = bandParameters[static_cast<size_t> (index)];

    BandSnapshot snapshot;
    snapshot.enabled   = cached.enabled->load() > 0.5f;
    snapshot.type      = static_cast<aa::dsp::BandType> (
                             juce::jlimit (0,
                                           static_cast<int> (aa::dsp::BandType::numTypes) - 1,
                                           juce::roundToInt (cached.type->load())));
    snapshot.frequency = cached.frequency->load();
    snapshot.gainDb    = cached.gain->load();
    snapshot.q         = cached.q->load();

    return snapshot;
}

bool CurveDisplay::typeHasGain (aa::dsp::BandType type)
{
    return type == aa::dsp::BandType::bell
        || type == aa::dsp::BandType::lowShelf
        || type == aa::dsp::BandType::highShelf;
}

juce::Point<float> CurveDisplay::nodePosition (const BandSnapshot& snapshot) const
{
    // High-pass, low-pass and notch have no gain, so their node rides the 0 dB
    // line at the cutoff — the usual convention.
    const auto decibels = typeHasGain (snapshot.type) ? snapshot.gainDb : 0.0f;

    return { frequencyToX (snapshot.frequency), decibelsToY (decibels) };
}

int CurveDisplay::findBandAt (juce::Point<float> position) const
{
    int   closest         = -1;
    float closestDistance = grabRadius;

    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
    {
        const auto snapshot = readBand (band);

        if (! snapshot.enabled)
            continue;

        const auto distance = nodePosition (snapshot).getDistanceFrom (position);

        if (distance < closestDistance)
        {
            closestDistance = distance;
            closest         = band;
        }
    }

    return closest;
}

int CurveDisplay::findFreeBandNear (float frequencyHz) const
{
    const auto defaults = aa::dsp::EqModule::defaultLayout();

    int   best         = -1;
    float bestDistance = std::numeric_limits<float>::max();

    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
    {
        if (readBand (band).enabled)
            continue;

        // Compare in octaves so "nearest" means nearest by ear, not by hertz.
        const auto distance = std::abs (std::log (defaults[static_cast<size_t> (band)].frequencyHz
                                                  / frequencyHz));

        if (distance < bestDistance)
        {
            bestDistance = distance;
            best         = band;
        }
    }

    return best;
}

//==============================================================================
void CurveDisplay::setBandParameter (int band, const char* suffix, float value)
{
    if (auto* parameter = apvts.getParameter (aa::params::bandId (band, suffix)))
        parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
}

void CurveDisplay::beginGesture (int band, const char* suffix)
{
    if (auto* parameter = apvts.getParameter (aa::params::bandId (band, suffix)))
        parameter->beginChangeGesture();
}

void CurveDisplay::endGesture (int band, const char* suffix)
{
    if (auto* parameter = apvts.getParameter (aa::params::bandId (band, suffix)))
        parameter->endChangeGesture();
}

//==============================================================================
void CurveDisplay::paint (juce::Graphics& g)
{
    g.fillAll (backgroundColour);

    drawSpectrum (g);
    drawGrid (g);
    drawCurves (g);
    drawNodes (g);

    if (! anyBandEnabled())
        drawEmptyStateHint (g);

    if (! analyser.hasSignal())
    {
        // Being explicit about deafness matters: the plugin only hears audio
        // while the host is actually playing it, and silence should never be
        // mistaken for a flat spectrum.
        const juce::Rectangle<float> label { plotArea.getRight() - 78.0f,
                                             plotArea.getY() + 4.0f,
                                             74.0f, 14.0f };

        g.setColour (textColour.withAlpha (0.8f));
        g.setFont (10.5f);
        g.drawText ("no audio", label, juce::Justification::centredRight);
    }
}

bool CurveDisplay::anyBandEnabled() const
{
    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
        if (readBand (band).enabled)
            return true;

    return false;
}

void CurveDisplay::drawEmptyStateHint (juce::Graphics& g) const
{
    // With every band off the curve is a flat line, so without this the plugin
    // looks broken rather than idle — there is nothing on screen to suggest a
    // gesture exists.
    auto area = plotArea.withHeight (46.0f).withCentre (plotArea.getCentre().translated (0.0f, 36.0f));

    g.setColour (textColour.brighter (0.5f));
    g.setFont (15.0f);
    g.drawText ("Double-click to add a band",
                area.removeFromTop (22.0f), juce::Justification::centred);

    g.setColour (textColour);
    g.setFont (11.5f);
    g.drawText ("drag to move  \xc2\xb7  scroll for Q  \xc2\xb7  right-click for type  \xc2\xb7  double-click a node to remove",
                area, juce::Justification::centred);
}

void CurveDisplay::drawSpectrum (juce::Graphics& g) const
{
    const auto width = juce::roundToInt (plotArea.getWidth());

    if (width < 2 || ! analyser.hasSignal())
        return;

    juce::Path path;
    path.startNewSubPath (plotArea.getX(), plotArea.getBottom());

    for (int x = 0; x < width; ++x)
    {
        const auto frequency = xToFrequency (plotArea.getX() + (float) x);

        path.lineTo (plotArea.getX() + (float) x,
                     spectrumDbToY (analyser.getLevelDbAt (frequency)));
    }

    path.lineTo (plotArea.getRight(), plotArea.getBottom());
    path.closeSubPath();

    g.setColour (spectrumColour.withAlpha (0.22f));
    g.fillPath (path);

    g.setColour (spectrumColour.withAlpha (0.45f));
    g.strokePath (path, juce::PathStrokeType (1.0f));
}

void CurveDisplay::drawGrid (juce::Graphics& g) const
{
    g.setFont (11.0f);

    for (const auto frequency : gridFrequencies)
    {
        const auto x = frequencyToX (frequency);

        g.setColour (isLabelledFrequency (frequency) ? gridStrongColour : gridColour);
        g.drawVerticalLine (juce::roundToInt (x), plotArea.getY(), plotArea.getBottom());

        if (isLabelledFrequency (frequency) || juce::approximatelyEqual (frequency, 20.0f))
        {
            g.setColour (textColour);
            g.drawText (frequencyLabel (frequency),
                        juce::Rectangle<float> (x - 20.0f, plotArea.getBottom() + 2.0f,
                                                40.0f, labelStripHeight - 2.0f),
                        juce::Justification::centred);
        }
    }

    for (float decibels = -rangeDb; decibels <= rangeDb + 0.1f; decibels += 6.0f)
    {
        const auto y       = decibelsToY (decibels);
        const bool isZero  = juce::approximatelyEqual (decibels, 0.0f);

        g.setColour (isZero ? gridStrongColour : gridColour);
        g.drawHorizontalLine (juce::roundToInt (y), plotArea.getX(), plotArea.getRight());

        if (! isZero)
        {
            g.setColour (textColour);
            g.drawText (juce::String (decibels > 0.0f ? "+" : "") + juce::String ((int) decibels),
                        juce::Rectangle<float> (plotArea.getX() + 2.0f, y - 7.0f, 30.0f, 14.0f),
                        juce::Justification::centredLeft);
        }
    }
}

void CurveDisplay::drawCurves (juce::Graphics& g) const
{
    const auto width = juce::roundToInt (plotArea.getWidth());

    if (width < 2)
        return;

    auto sampleRate = processor.getSampleRate();

    if (sampleRate <= 0.0)
        sampleRate = 44100.0;

    std::array<aa::dsp::BiquadCoefficients, aa::dsp::EqModule::numBands> coefficients;
    std::array<bool, aa::dsp::EqModule::numBands> active {};

    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
    {
        const auto snapshot = readBand (band);

        active[static_cast<size_t> (band)] = snapshot.enabled;

        if (snapshot.enabled)
            coefficients[static_cast<size_t> (band)] =
                aa::dsp::BiquadCoefficients::make (snapshot.type, sampleRate,
                                                   snapshot.frequency, snapshot.q, snapshot.gainDb);
    }

    // Individual band responses, faint.
    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
    {
        if (! active[static_cast<size_t> (band)])
            continue;

        juce::Path path;

        for (int x = 0; x < width; ++x)
        {
            const auto frequency = xToFrequency (plotArea.getX() + (float) x);
            const auto decibels  = (float) coefficients[static_cast<size_t> (band)]
                                              .magnitudeDbAt (frequency, sampleRate);
            const auto point     = juce::Point<float> (plotArea.getX() + (float) x,
                                                       decibelsToY (decibels));

            if (x == 0) path.startNewSubPath (point);
            else        path.lineTo (point);
        }

        g.setColour (bandColour.withAlpha (band == selectedBand ? 0.85f : 0.35f));
        g.strokePath (path, juce::PathStrokeType (1.0f));
    }

    // Summed response, bold.
    juce::Path summed;

    for (int x = 0; x < width; ++x)
    {
        const auto frequency = xToFrequency (plotArea.getX() + (float) x);

        double decibels = 0.0;

        for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
            if (active[static_cast<size_t> (band)])
                decibels += coefficients[static_cast<size_t> (band)].magnitudeDbAt (frequency, sampleRate);

        const auto point = juce::Point<float> (plotArea.getX() + (float) x,
                                               decibelsToY ((float) decibels));

        if (x == 0) summed.startNewSubPath (point);
        else        summed.lineTo (point);
    }

    g.setColour (summedColour);
    g.strokePath (summed, juce::PathStrokeType (2.0f));
}

void CurveDisplay::drawNodes (juce::Graphics& g) const
{
    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
    {
        const auto snapshot = readBand (band);

        if (! snapshot.enabled)
            continue;

        const auto centre    = nodePosition (snapshot);
        const bool highlight = (band == selectedBand || band == hoveredBand);
        const auto radius    = highlight ? nodeRadius + 1.5f : nodeRadius;

        g.setColour (backgroundColour);
        g.fillEllipse (juce::Rectangle<float> (radius * 2.0f, radius * 2.0f).withCentre (centre));

        g.setColour (highlight ? summedColour : summedColour.withAlpha (0.7f));
        g.drawEllipse (juce::Rectangle<float> (radius * 2.0f, radius * 2.0f).withCentre (centre),
                       2.0f);

        if (band == selectedBand)
        {
            g.setFont (11.0f);
            g.setColour (textColour.brighter (0.4f));
            g.drawText (juce::String (band + 1),
                        juce::Rectangle<float> (24.0f, 14.0f).withCentre (centre.translated (0.0f, -radius - 10.0f)),
                        juce::Justification::centred);
        }
    }
}

//==============================================================================
void CurveDisplay::mouseDown (const juce::MouseEvent& event)
{
    const auto position = event.position;
    const auto band     = findBandAt (position);

    if (band != selectedBand)
    {
        selectedBand = band;

        if (onBandSelected != nullptr)
            onBandSelected (selectedBand);
    }

    if (band < 0)
    {
        repaint();
        return;
    }

    if (event.mods.isPopupMenu())
    {
        showTypeMenuFor (band);
        return;
    }

    // One gesture per drag, so the host records a clean automation pass rather
    // than a burst of unrelated writes.
    draggingBand = band;
    beginGesture (band, "freq");

    if (typeHasGain (readBand (band).type))
        beginGesture (band, "gain");

    repaint();
}

void CurveDisplay::mouseDrag (const juce::MouseEvent& event)
{
    if (draggingBand < 0)
        return;

    setBandParameter (draggingBand, "freq", xToFrequency (event.position.x));

    if (typeHasGain (readBand (draggingBand).type))
        setBandParameter (draggingBand, "gain", yToDecibels (event.position.y));
}

void CurveDisplay::mouseUp (const juce::MouseEvent&)
{
    if (draggingBand < 0)
        return;

    endGesture (draggingBand, "freq");

    if (typeHasGain (readBand (draggingBand).type))
        endGesture (draggingBand, "gain");

    draggingBand = -1;
}

void CurveDisplay::mouseMove (const juce::MouseEvent& event)
{
    const auto band = findBandAt (event.position);

    if (band != hoveredBand)
    {
        hoveredBand = band;
        setMouseCursor (band >= 0 ? juce::MouseCursor::PointingHandCursor
                                  : juce::MouseCursor::NormalCursor);
        repaint();
    }
}

void CurveDisplay::mouseExit (const juce::MouseEvent&)
{
    if (hoveredBand != -1)
    {
        hoveredBand = -1;
        repaint();
    }
}

void CurveDisplay::mouseDoubleClick (const juce::MouseEvent& event)
{
    const auto band = findBandAt (event.position);

    if (band >= 0)
    {
        setBandParameter (band, "enabled", 0.0f);

        if (selectedBand == band)
        {
            selectedBand = -1;

            if (onBandSelected != nullptr)
                onBandSelected (-1);
        }

        return;
    }

    // Double-clicking empty space adds a band where you clicked, which is how
    // people expect to create one.
    const auto frequency = xToFrequency (event.position.x);
    const auto freeBand  = findFreeBandNear (frequency);

    if (freeBand < 0)
        return;

    setBandParameter (freeBand, "type",    (float) static_cast<int> (aa::dsp::BandType::bell));
    setBandParameter (freeBand, "freq",    frequency);
    setBandParameter (freeBand, "gain",    yToDecibels (event.position.y));
    setBandParameter (freeBand, "q",       1.0f);
    setBandParameter (freeBand, "enabled", 1.0f);

    selectedBand = freeBand;

    if (onBandSelected != nullptr)
        onBandSelected (selectedBand);
}

void CurveDisplay::mouseWheelMove (const juce::MouseEvent& event,
                                   const juce::MouseWheelDetails& wheel)
{
    const auto band = hoveredBand >= 0 ? hoveredBand : findBandAt (event.position);

    if (band < 0)
        return;

    const auto snapshot = readBand (band);

    // Shelves have a fixed slope, so scrolling one would write a parameter that
    // changes nothing on screen or in the sound. See Biquad.h.
    if (snapshot.type == aa::dsp::BandType::lowShelf || snapshot.type == aa::dsp::BandType::highShelf)
        return;

    const auto scaled = snapshot.q * std::exp (wheel.deltaY * 1.5f);

    beginGesture (band, "q");
    setBandParameter (band, "q", juce::jlimit (0.1f, 10.0f, scaled));
    endGesture (band, "q");
}

void CurveDisplay::showTypeMenuFor (int band)
{
    const auto names   = aa::params::bandTypeNames();
    const auto current = static_cast<int> (readBand (band).type);

    juce::PopupMenu menu;

    for (int i = 0; i < names.size(); ++i)
        menu.addItem (i + 1, names[i], true, i == current);

    juce::Component::SafePointer<CurveDisplay> safeThis (this);

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                        [safeThis, band] (int result)
                        {
                            if (safeThis != nullptr && result > 0)
                                safeThis->setBandParameter (band, "type", (float) (result - 1));
                        });
}
