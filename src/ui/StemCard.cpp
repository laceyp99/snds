#include "ui/StemCard.h"

#include "ui/Theme.h"

namespace snds
{
StemCard::StemCard (dsp::ParameterStore& parameterStore, dsp::Stem whichStem)
    : store (parameterStore),
      stem (whichStem),
      gain (parameterStore, dsp::parameterIndex (whichStem, dsp::StemControl::gain)),
      mute (parameterStore, dsp::parameterIndex (whichStem, dsp::StemControl::mute), "M"),
      solo (parameterStore, dsp::parameterIndex (whichStem, dsp::StemControl::solo), "S")
{
    const auto name = juce::String (dsp::stemNames[static_cast<size_t> (stem)].data(),
                                    dsp::stemNames[static_cast<size_t> (stem)].size());
    setName (name);
    title.setText (name.toUpperCase(), juce::dontSendNotification);
    title.setFont (juce::FontOptions (11.5f, juce::Font::bold).withKerningFactor (0.16f));
    title.setJustificationType (juce::Justification::centred);
    title.setColour (juce::Label::textColourId, theme::ink);
    addAndMakeVisible (title);

    gain.setTitle (name + " gain");
    addAndMakeVisible (gain);

    mute.setColour (juce::TextButton::buttonOnColourId, theme::mute);
    mute.setColour (juce::TextButton::textColourOnId, juce::Colours::white);
    solo.setColour (juce::TextButton::buttonOnColourId, theme::level);
    solo.setColour (juce::TextButton::textColourOnId, theme::ink);
    mute.setTitle (name + " mute");
    solo.setTitle (name + " solo");
    mute.setTooltip ("Mute " + name);
    solo.setTooltip ("Solo " + name + " (additive: soloing several plays them together)");
    addAndMakeVisible (mute);
    addAndMakeVisible (solo);

    moreToggle.setTooltip ("Pan, low cut, high cut, reverb send and delay send for " + name);
    moreToggle.onClick = [this]
    {
        if (onMore)
            onMore();
    };
    moreToggle.setColour (juce::TextButton::buttonOnColourId, theme::gainSegment);
    moreToggle.setColour (juce::TextButton::textColourOnId, theme::ink);
    addAndMakeVisible (moreToggle);
    moreToggle.setTitle (name + " more controls");

    // Tab order inside the card: gain, mute, solo, More.
    gain.setExplicitFocusOrder (1);
    mute.setExplicitFocusOrder (2);
    solo.setExplicitFocusOrder (3);
    moreToggle.setExplicitFocusOrder (4);

    setWantsKeyboardFocus (false);
}

void StemCard::syncFromStore()
{
    gain.syncFromStore();
    mute.syncFromStore();
    solo.syncFromStore();
}

void StemCard::setMoreShown (bool shown)
{
    moreToggle.setToggleState (shown, juce::dontSendNotification);
}

void StemCard::resized()
{
    auto column = getLocalBounds();

    title.setBounds (column.removeFromTop (20));
    column.removeFromTop (6);

    moreToggle.setBounds (column.removeFromBottom (22).withSizeKeepingCentre (width - 6, 22));
    column.removeFromBottom (6);

    auto buttons = column.removeFromBottom (22).withSizeKeepingCentre (2 * 27 + 4, 22);
    mute.setBounds (buttons.removeFromLeft (27));
    buttons.removeFromLeft (4);
    solo.setBounds (buttons);
    column.removeFromBottom (6);

    gain.setBounds (column);
}
} // namespace snds
