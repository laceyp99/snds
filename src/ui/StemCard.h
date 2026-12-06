#pragma once

#include "ui/MixControls.h"

#include <functional>

namespace snds
{
/** One stem's strip: its name, the gain fader (a light column that also shows the stem's level),
    mute and solo, and More. More opens the stem's other controls (pan, cuts, sends) in the floating
    panel above the bottom bar; the panel belongs to the MixPanel, and the card only reports the
    click and shows whether its stem is the one open.

    The card only reads and writes the ParameterStore; levels arrive from the panel's timer.
*/
class StemCard final : public juce::Component
{
public:
    StemCard (dsp::ParameterStore& store, dsp::Stem stem);

    dsp::Stem getStem() const noexcept { return stem; }

    void setLevels (const dsp::StemMeter& meter) { gain.setLevel (meter.peak); }
    void clearLevels() { gain.setLevel (0.0f); }
    float meterPeak() const noexcept { return gain.getPeak(); }

    /** Pulls every control back from the store (after a reset or a change from elsewhere). */
    void syncFromStore();

    /** More was pressed. */
    std::function<void()> onMore;

    /** Lights More while this stem's controls are open in the panel. */
    void setMoreShown (bool shown);
    bool isMoreShown() const noexcept { return moreToggle.getToggleState(); }

    static constexpr int width = 66;
    static constexpr int minimumHeight = 250;

    // Direct access for tests and the keyboard layer.
    LightColumnSlider& gainSlider() noexcept { return gain; }
    ParameterToggle& muteButton() noexcept { return mute; }
    ParameterToggle& soloButton() noexcept { return solo; }
    juce::Button& moreButton() noexcept { return moreToggle; }

    void resized() override;

private:
    dsp::ParameterStore& store;
    const dsp::Stem stem;

    juce::Label title;
    LightColumnSlider gain;
    ParameterToggle mute, solo;
    KeyButton moreToggle { "More" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StemCard)
};
} // namespace snds
