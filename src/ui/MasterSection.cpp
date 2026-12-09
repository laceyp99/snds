#include "ui/MasterSection.h"

#include "ui/Theme.h"

namespace snds
{
namespace
{
constexpr int labelHeight = 16;
constexpr int meterWidth = 6;
} // namespace

MasterSection::MasterSection (dsp::ParameterStore& parameterStore)
    : gain (parameterStore,
            dsp::parameterIndex (dsp::GlobalControl::masterGain),
            juce::Slider::RotaryHorizontalVerticalDrag)
{
    setName ("Master");
    title.setText ("MASTER", juce::dontSendNotification);
    title.setFont (juce::FontOptions (10.5f, juce::Font::bold).withKerningFactor (0.16f));
    title.setJustificationType (juce::Justification::centred);
    addAndMakeVisible (title);

    theme::styleKnob (gain);

    gain.setTitle ("Master gain");
    addAndMakeVisible (gain);
    addAndMakeVisible (meterBar);
}

juce::String MasterSection::limiterText (const dsp::MeterSnapshot& snapshot)
{
    return snapshot.limiterActive() ? "Limiter -" + juce::String (snapshot.limiterReductionDb, 1) + " dB"
                                    : juce::String ("Limiter idle");
}

void MasterSection::update (const dsp::MeterSnapshot& snapshot, double nowMs)
{
    meterBar.setLevels (snapshot.masterPeak, snapshot.masterRms);

    const bool active = snapshot.limiterActive();

    if (active && ! lit)
        litSince = nowMs;

    if (! active)
        litSince = -1.0;

    const bool advise = active && litSince >= 0.0 && nowMs - litSince >= adviceAfterMs;
    const auto text = limiterText (snapshot);

    if (active != lit || advise != adviceShown || text != lampText)
    {
        const auto adviceChanged = advise != adviceShown;
        lit = active;
        adviceShown = advise;
        lampText = text;

        if (adviceChanged)
            resized(); // the advice takes room from the knob only while it shows

        repaint();
    }
}

void MasterSection::clearLevels()
{
    meterBar.clear();

    if (lit || adviceShown)
    {
        lit = false;
        adviceShown = false;
        litSince = -1.0;
        lampText = "Limiter idle";
        resized();
        repaint();
    }
}

void MasterSection::paint (juce::Graphics& g)
{
    const auto lamp = lampArea.toFloat();
    g.setColour (lit ? theme::mute : theme::control);
    g.fillRoundedRectangle (lamp, 5.0f);

    if (! lit)
    {
        g.setColour (theme::controlBorder);
        g.drawRoundedRectangle (lamp.reduced (0.5f), 5.0f, 1.0f);
    }

    g.setColour (lit ? juce::Colours::white : theme::inkMuted);
    g.setFont (juce::FontOptions (11.5f, lit ? juce::Font::bold : juce::Font::plain));
    g.drawText (lampText, lampArea, juce::Justification::centred);

    if (adviceShown)
    {
        g.setColour (theme::error);
        g.setFont (juce::FontOptions (11.0f));
        g.drawFittedText ("Too hot. Lower the master gain, stem gains or effect sends.",
                          adviceArea,
                          juce::Justification::centredTop,
                          3);
    }
}

void MasterSection::resized()
{
    auto area = getLocalBounds();
    lampArea = area.removeFromTop (24).reduced (4, 0);
    area.removeFromTop (8);
    adviceArea = adviceShown ? area.removeFromTop (30) : juce::Rectangle<int>();
    title.setBounds (area.removeFromBottom (labelHeight));

    auto knob = area;
    meterBar.setBounds (
        knob.removeFromRight (meterWidth + 8).withTrimmedRight (8).withTrimmedTop (10).withTrimmedBottom (28));
    gain.setBounds (knob);
}
} // namespace snds
