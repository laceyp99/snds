#pragma once

#include "ui/MixControls.h"

#include <array>
#include <functional>
#include <memory>

namespace snds
{
/** One stem's other controls as a row of knobs, the same as the shared effects: pan (filling from
    the middle), low cut (off at the left end), high cut (off at the right end), reverb send and
    delay send. It shows one stem at a time; the tabs along the top switch stems, so every stem is
    reachable while the panel covers the More buttons. */
class StemFxSection final : public juce::Component
{
public:
    explicit StemFxSection (dsp::ParameterStore& store);

    /** Binds the knobs to `stem`'s parameters. */
    void showStem (dsp::Stem stem);
    dsp::Stem getStem() const noexcept { return stem; }

    /** A tab was pressed: the owner shows that stem (through showStem). */
    std::function<void (dsp::Stem)> onStemChosen;

    /** Pulls the knobs back from the store (after a reset). */
    void syncFromStore();

    // Direct access for tests.
    ParameterSlider& knob (dsp::StemControl control);
    juce::Button& stemTab (dsp::Stem tabStem) noexcept { return tabs[static_cast<size_t> (tabStem)]; }

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    static constexpr int knobCount = 5;

    dsp::ParameterStore& store;
    dsp::Stem stem = dsp::Stem::drums;

    std::array<KeyButton, 4> tabs;
    std::array<std::unique_ptr<ParameterSlider>, knobCount> knobs;
    std::array<juce::Label, knobCount> labels;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StemFxSection)
};
} // namespace snds
