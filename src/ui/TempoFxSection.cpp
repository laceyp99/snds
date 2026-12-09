#include "ui/TempoFxSection.h"

#include "ui/Theme.h"

#include <array>
#include <cmath>

namespace snds
{
namespace
{
int tempoIndex()
{
    return dsp::parameterIndex (dsp::GlobalControl::tempoBpm);
}

juce::String bpmText (double bpm)
{
    return juce::String (bpm, 1).trimCharactersAtEnd ("0").trimCharactersAtEnd (".");
}
} // namespace

namespace
{
constexpr float selectorStart = juce::MathConstants<float>::pi * 4.0f / 3.0f;
constexpr float selectorEnd = juce::MathConstants<float>::pi * 8.0f / 3.0f;
constexpr int labelHeight = 16;
constexpr int tempoWidth = 224;

void styleCaption (juce::Label& label, const juce::String& text)
{
    label.setText (text, juce::dontSendNotification);
    label.setFont (juce::FontOptions (10.5f, juce::Font::bold).withKerningFactor (0.16f));
    label.setJustificationType (juce::Justification::centred);
}
} // namespace

juce::String TempoFxSection::shortDivisionName (int value)
{
    switch (static_cast<dsp::DelayDivision> (value))
    {
        case dsp::DelayDivision::quarter:
            return "1/4";
        case dsp::DelayDivision::eighth:
            return "1/8";
        case dsp::DelayDivision::dottedEighth:
            return "1/8D";
        case dsp::DelayDivision::eighthTriplet:
            return "1/8T";
        case dsp::DelayDivision::sixteenth:
            return "1/16";
    }

    return {};
}

TempoFxSection::TempoFxSection (dsp::ParameterStore& parameterStore)
    : store (parameterStore),
      reverbReturn (parameterStore,
                    dsp::parameterIndex (dsp::GlobalControl::reverbReturn),
                    juce::Slider::RotaryHorizontalVerticalDrag),
      division (parameterStore,
                dsp::parameterIndex (dsp::GlobalControl::delayDivision),
                juce::Slider::RotaryHorizontalVerticalDrag),
      delayFeedback (parameterStore,
                     dsp::parameterIndex (dsp::GlobalControl::delayFeedback),
                     juce::Slider::RotaryHorizontalVerticalDrag),
      delayReturn (parameterStore,
                   dsp::parameterIndex (dsp::GlobalControl::delayReturn),
                   juce::Slider::RotaryHorizontalVerticalDrag)
{
    setName ("Tempo and effects");

    halve.setButtonText (juce::String::fromUTF8 ("\xc3\x97\xc2\xbd"));
    doubleUp.setButtonText (juce::String::fromUTF8 ("\xc3\x97") + "2");

    styleCaption (tempoLabel, "TEMPO");
    styleCaption (reverbLabel, "REVERB RETURN");
    styleCaption (divisionLabel, "DIVISION");
    styleCaption (feedbackLabel, "FEEDBACK");
    styleCaption (delayReturnLabel, "DELAY RETURN");
    tempoNote.setFont (juce::FontOptions (11.5f));
    tempoNote.setJustificationType (juce::Justification::centredTop);
    tempoNote.setMinimumHorizontalScale (1.0f);

    theme::styleKnob (reverbReturn);
    theme::styleKnob (delayFeedback);
    theme::styleKnob (delayReturn);
    theme::styleKnob (division);
    division.setRotaryParameters (selectorStart, selectorEnd, true);
    division.setRange (0.0, 1.0, 1.0 / static_cast<double> (dsp::numDelayDivisions - 1));
    division.setTooltip ("Delay time as a note length at the song's tempo (drag, or use the arrow keys)");

    bpmEntry.setMultiLine (false);
    bpmEntry.setInputRestrictions (7, "0123456789.");
    bpmEntry.setJustification (juce::Justification::centredRight);
    bpmEntry.setFont (juce::Font (juce::FontOptions ("Consolas", 22.0f, juce::Font::plain)));
    bpmEntry.setIndents (4, 4);
    bpmEntry.setColour (juce::TextEditor::backgroundColourId, juce::Colours::transparentBlack);
    bpmEntry.setColour (juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    bpmEntry.setColour (juce::TextEditor::focusedOutlineColourId, theme::lcdText);
    bpmEntry.setColour (juce::TextEditor::textColourId, theme::lcdText);
    bpmEntry.setColour (juce::TextEditor::highlightColourId, theme::lcdText.withAlpha (0.3f));
    bpmEntry.setColour (juce::TextEditor::highlightedTextColourId, theme::lcdText);
    bpmEntry.setColour (juce::CaretComponent::caretColourId, theme::lcdText);
    bpmEntry.setTitle ("Tempo in beats per minute");
    bpmEntry.setTooltip ("Type a tempo from 20 to 400 and press Enter");
    bpmEntry.onReturnKey = [this] { commitTempoText(); };
    bpmEntry.onFocusLost = [this] { commitTempoText(); };
    bpmEntry.onEscapeKey = [this] { showTempo(); };

    halve.setTooltip ("Half time: use half of the current tempo");
    doubleUp.setTooltip ("Double time: use twice the current tempo");
    useDetected.setTooltip ("Go back to the tempo the app detected");
    halve.onClick = [this] { chooseHalfOrDouble (true); };
    doubleUp.onClick = [this] { chooseHalfOrDouble (false); };
    useDetected.onClick = [this]
    {
        if (onTempoCleared)
            onTempoCleared();
    };

    halve.setTitle ("Half time");
    doubleUp.setTitle ("Double time");
    useDetected.setTitle ("Use the detected tempo");
    bpmEntry.setHasFocusOutline (true);

    // Tab order: tempo box, half, double, detected, reverb return, division, delay return, feedback.
    bpmEntry.setExplicitFocusOrder (1);
    halve.setExplicitFocusOrder (2);
    doubleUp.setExplicitFocusOrder (3);
    useDetected.setExplicitFocusOrder (4);
    reverbReturn.setExplicitFocusOrder (5);
    division.setExplicitFocusOrder (6);
    delayReturn.setExplicitFocusOrder (7);
    delayFeedback.setExplicitFocusOrder (8);

    reverbReturn.setTitle ("Reverb return");
    division.setTitle ("Delay division");
    delayFeedback.setTitle ("Delay feedback");
    delayReturn.setTitle ("Delay return");

    for (auto* component : std::initializer_list<juce::Component*> { &tempoLabel,
                                                                     &tempoNote,
                                                                     &reverbLabel,
                                                                     &divisionLabel,
                                                                     &feedbackLabel,
                                                                     &delayReturnLabel,
                                                                     &bpmEntry,
                                                                     &halve,
                                                                     &doubleUp,
                                                                     &useDetected,
                                                                     &reverbReturn,
                                                                     &division,
                                                                     &delayFeedback,
                                                                     &delayReturn })
        addAndMakeVisible (component);

    syncFromStore();
    setTempoInfo ({});
}

juce::String TempoFxSection::describeTempo (const TempoInfo& tempo, double currentBpm)
{
    if (tempo.overridden)
        return "Set by you"
             + (tempo.detected ? " (detected: " + bpmText (*tempo.detected) + ")" : juce::String (" (none detected)"));

    if (tempo.detected)
        return "Detected from the song";

    return "Not detected: using " + bpmText (currentBpm) + " BPM until you set one";
}

void TempoFxSection::setTempoInfo (const TempoInfo& tempo)
{
    info = tempo;
    useDetected.setEnabled (info.overridden);
    showTempo();
    resized();
}

void TempoFxSection::showTempo()
{
    const auto current = static_cast<double> (store.get (tempoIndex()));

    if (! bpmEntry.hasKeyboardFocus (true))
    {
        shownTempoText = bpmText (current);
        bpmEntry.setText (shownTempoText, false);
    }

    tempoNote.setText (describeTempo (info, current), juce::dontSendNotification);
    tempoNote.setColour (juce::Label::textColourId,
                         (! info.overridden && ! info.detected) ? theme::warning : theme::inkMuted);
}

void TempoFxSection::syncFromStore()
{
    reverbReturn.syncFromStore();
    division.syncFromStore();
    delayFeedback.syncFromStore();
    delayReturn.syncFromStore();
    showTempo();
    repaint(); // the division labels
}

void TempoFxSection::commitTempoText()
{
    const auto text = bpmEntry.getText().trim();
    const auto value = text.getDoubleValue();

    if (text.isEmpty()
        || ! (value >= static_cast<double> (dsp::tempoMinBpm) && value <= static_cast<double> (dsp::tempoMaxBpm)))
    {
        tempoNote.setText ("Tempo must be from " + juce::String (static_cast<int> (dsp::tempoMinBpm)) + " to "
                               + juce::String (static_cast<int> (dsp::tempoMaxBpm)) + " BPM.",
                           juce::dontSendNotification);
        tempoNote.setColour (juce::Label::textColourId, theme::warning);
        shownTempoText = bpmText (static_cast<double> (store.get (tempoIndex())));
        bpmEntry.setText (shownTempoText, false);
        return;
    }

    // Return and losing focus both commit. Only text the user changed counts: the box shows the tempo
    // rounded to one decimal, so committing an untouched box would turn 179.84 into a "set by you" 179.8.
    if (text == shownTempoText)
        return;

    if (std::abs (value - static_cast<double> (store.get (tempoIndex()))) < 1.0e-3)
        return; // typed the tempo it already has

    if (onTempoChosen)
        onTempoChosen (value, "numeric");
}

void TempoFxSection::chooseHalfOrDouble (bool half)
{
    const auto current = store.get (tempoIndex());
    const auto next = half ? dsp::halveTempo (current) : dsp::doubleTempo (current);

    if (std::abs (next - current) < 1.0e-3f)
        return; // already at the end of the range

    if (onTempoChosen)
        onTempoChosen (static_cast<double> (next), half ? "half" : "double");
}

void TempoFxSection::paint (juce::Graphics& g)
{
    // The tempo display.
    const auto lcd = lcdArea.toFloat();
    g.setColour (theme::lcd);
    g.fillRoundedRectangle (lcd, 6.0f);
    g.setColour (theme::lcdText.withAlpha (0.7f));
    g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
    g.drawText ("BPM", lcd.withTrimmedRight (10.0f).withTrimmedBottom (9.0f), juce::Justification::bottomRight);

    // The division selector's positions, printed around it.
    const auto layout = getLookAndFeel().getSliderLayout (division);
    const auto geometry = theme::knobGeometry (layout.sliderBounds.toFloat() + division.getPosition().toFloat());
    const auto current = juce::roundToInt (store.get (dsp::parameterIndex (dsp::GlobalControl::delayDivision)));
    const auto alpha = isEnabled() ? 1.0f : 0.45f;

    for (int i = 0; i < dsp::numDelayDivisions; ++i)
    {
        const auto angle =
            selectorStart
            + (selectorEnd - selectorStart) * static_cast<float> (i) / static_cast<float> (dsp::numDelayDivisions - 1);
        const auto at = geometry.centre.getPointOnCircumference (geometry.arcRadius + 13.0f, angle);
        const auto selected = i == current;
        g.setColour ((selected ? theme::ink : theme::inkMuted).withMultipliedAlpha (alpha));
        g.setFont (juce::FontOptions (10.5f, selected ? juce::Font::bold : juce::Font::plain));
        g.drawText (
            shortDivisionName (i), juce::Rectangle<float> (40.0f, 14.0f).withCentre (at), juce::Justification::centred);
    }
}

void TempoFxSection::resized()
{
    auto area = getLocalBounds();
    auto tempo = area.removeFromRight (tempoWidth);
    const auto column = area.getWidth() / 4;

    const std::array<std::pair<ParameterSlider*, juce::Label*>, 4> knobs { { { &reverbReturn, &reverbLabel },
                                                                             { &division, &divisionLabel },
                                                                             { &delayFeedback, &feedbackLabel },
                                                                             { &delayReturn, &delayReturnLabel } } };

    for (const auto& [knob, label] : knobs)
    {
        auto slot = area.removeFromLeft (column);
        label->setBounds (slot.removeFromBottom (labelHeight));
        knob->setBounds (slot);
    }

    tempo.reduce (8, 0);
    tempoLabel.setBounds (tempo.removeFromBottom (labelHeight));
    tempoNote.setBounds (tempo.removeFromBottom (30));
    tempo.removeFromBottom (4);

    auto buttons = tempo.removeFromBottom (28);
    const auto small = 40;
    halve.setBounds (buttons.removeFromLeft (small));
    buttons.removeFromLeft (6);
    doubleUp.setBounds (buttons.removeFromLeft (small));
    buttons.removeFromLeft (6);
    useDetected.setBounds (buttons);

    tempo.removeFromBottom (12);
    lcdArea = tempo.removeFromBottom (44);
    bpmEntry.setBounds (lcdArea.reduced (8, 3).withTrimmedRight (34)); // "BPM" sits in the right of the display
}
} // namespace snds
