#include "ui/StemFxSection.h"

#include "ui/Theme.h"

namespace snds
{
namespace
{
constexpr std::array<dsp::StemControl, 5> controls { dsp::StemControl::pan,
                                                     dsp::StemControl::lowCut,
                                                     dsp::StemControl::highCut,
                                                     dsp::StemControl::reverbSend,
                                                     dsp::StemControl::delaySend };

// The second half of each knob's title ("Bass Pan"), and the caption under it.
constexpr std::array<const char*, 5> names { "Pan", "Low cut", "High cut", "Reverb", "Delay" };
constexpr std::array<const char*, 5> captions { "PAN", "LOW CUT", "HIGH CUT", "REVERB SEND", "DELAY SEND" };

constexpr int headerHeight = 24;
constexpr int labelHeight = 16;
constexpr int tabWidth = 84;
constexpr int maxColumn = 150;

juce::String stemName (dsp::Stem stem)
{
    const auto view = dsp::stemNames[static_cast<size_t> (stem)];
    return juce::String (view.data(), view.size());
}
} // namespace

StemFxSection::StemFxSection (dsp::ParameterStore& parameterStore)
    : store (parameterStore)
{
    setName ("Stem controls");

    for (size_t i = 0; i < tabs.size(); ++i)
    {
        const auto tabStem = static_cast<dsp::Stem> (i);
        auto& tab = tabs[i];
        tab.setButtonText (stemName (tabStem).toUpperCase());
        tab.setTitle ("Show the " + stemName (tabStem).toLowerCase() + " controls");
        tab.setColour (juce::TextButton::buttonOnColourId, theme::ink);
        tab.setColour (juce::TextButton::textColourOnId, theme::plate);
        tab.setExplicitFocusOrder (knobCount + 1 + static_cast<int> (i));
        tab.onClick = [this, tabStem]
        {
            if (onStemChosen)
                onStemChosen (tabStem);
        };
        addAndMakeVisible (tab);
    }

    for (size_t i = 0; i < labels.size(); ++i)
    {
        labels[i].setText (captions[i], juce::dontSendNotification);
        labels[i].setFont (juce::FontOptions (10.5f, juce::Font::bold).withKerningFactor (0.16f));
        labels[i].setJustificationType (juce::Justification::centred);
        addAndMakeVisible (labels[i]);
    }

    showStem (dsp::Stem::drums);
}

void StemFxSection::showStem (dsp::Stem newStem)
{
    stem = newStem;
    const auto name = stemName (stem);

    for (size_t i = 0; i < knobs.size(); ++i)
    {
        // A ParameterSlider is bound to one parameter for life: a new stem gets new knobs.
        knobs[i] = std::make_unique<ParameterSlider> (
            store, dsp::parameterIndex (stem, controls[i]), juce::Slider::RotaryHorizontalVerticalDrag);
        theme::styleKnob (*knobs[i]);
        knobs[i]->setTitle (name + " " + names[i]);
        knobs[i]->setExplicitFocusOrder (1 + static_cast<int> (i));

        if (controls[i] == dsp::StemControl::pan)
            knobs[i]->getProperties().set (theme::bipolarProperty, true);

        addAndMakeVisible (*knobs[i]);
    }

    for (size_t i = 0; i < tabs.size(); ++i)
        tabs[i].setToggleState (static_cast<dsp::Stem> (i) == stem, juce::dontSendNotification);

    resized();
    repaint();
}

void StemFxSection::syncFromStore()
{
    for (auto& k : knobs)
        k->syncFromStore();
}

ParameterSlider& StemFxSection::knob (dsp::StemControl control)
{
    for (size_t i = 0; i < knobs.size(); ++i)
        if (controls[i] == control)
            return *knobs[i];

    jassertfalse;
    return *knobs[0];
}

void StemFxSection::paint (juce::Graphics& g)
{
    auto header = getLocalBounds().removeFromTop (headerHeight);
    header.removeFromLeft (static_cast<int> (tabs.size()) * (tabWidth + 6) + 10);
    g.setColour (theme::inkMuted);
    g.setFont (juce::FontOptions (11.0f).withKerningFactor (0.12f));
    g.drawText ("PAN, CUTS AND SENDS", header, juce::Justification::centredLeft, true);
}

void StemFxSection::resized()
{
    auto area = getLocalBounds();
    auto header = area.removeFromTop (headerHeight);

    for (auto& tab : tabs)
    {
        tab.setBounds (header.removeFromLeft (tabWidth));
        header.removeFromLeft (6);
    }

    area.removeFromTop (8);
    const auto column = juce::jmin (maxColumn, area.getWidth() / knobCount);
    auto row = area.withSizeKeepingCentre (column * knobCount, area.getHeight());

    for (size_t i = 0; i < knobs.size(); ++i)
    {
        auto slot = row.removeFromLeft (column);
        labels[i].setBounds (slot.removeFromBottom (labelHeight));

        if (knobs[i] != nullptr)
            knobs[i]->setBounds (slot);
    }
}
} // namespace snds
