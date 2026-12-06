#pragma once

#include "ui/MixControls.h"

namespace snds
{
/** A key that is on or off, with an icon before its name on one line (no second line of state text).
    Two looks:
      - Fill (FX): white with a hairline when off, filled with ink when on, the same as the selected
        stem tab and the play button.
      - Mark (VISUALS): always white; on draws the icon and name in bold ink, off greys them and
        strikes the icon through (an eye with a line across it).
    An optional red dot flags an alert (the limiter on FX). */
class ToggleKey final : public KeyButton
{
public:
    enum class Icon
    {
        none,
        sliders,
        eye
    };

    enum class Look
    {
        fill,
        mark
    };

    ToggleKey (const juce::String& label, Icon icon, Look look = Look::fill);

    void setAlert (bool shouldShow);
    bool hasAlert() const noexcept { return alert; }

    void paintButton (juce::Graphics&, bool highlighted, bool down) override;

private:
    const Icon icon;
    const Look look;
    bool alert = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ToggleKey)
};

/** Stem Mix (A) or the Original (B), as one switch with two halves; the side that plays is filled
    with ink. Each half is its own button, so either can be focused and pressed. */
class ABSwitch final : public juce::Component
{
public:
    ABSwitch();

    /** A half was pressed: true for the Original (B). */
    std::function<void (bool original)> onChoose;

    void setOriginal (bool original);
    bool isOriginal() const noexcept { return bHalf.getToggleState(); }

    juce::Button& stemMixHalf() noexcept { return aHalf; }
    juce::Button& originalHalf() noexcept { return bHalf; }

    void paint (juce::Graphics&) override;
    void resized() override;
    void enablementChanged() override;

private:
    struct Half final : public KeyButton
    {
        using KeyButton::KeyButton;
        void paintButton (juce::Graphics&, bool highlighted, bool down) override;
    };

    Half aHalf { "A" }, bHalf { "B" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ABSwitch)
};

/** A text action that reads as a link: accent text, underlined while the mouse is over it, no box.
    For small actions beside information ("Show in folder"). */
class LinkButton final : public KeyButton
{
public:
    explicit LinkButton (const juce::String& text);
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;

    /** The width the text needs, with a little room either side (the text starts that far in). */
    int getIdealWidth() const;

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LinkButton)
};

/** A round button that draws a glyph instead of its text. The text stays the button's name (for
    screen readers and tests): "Play", "Pause", "Stop", "Menu", "Loop". A light button that toggles
    (Loop) fills with ink while it is on. */
class GlyphButton final : public KeyButton
{
public:
    enum class Glyph
    {
        play,
        pause,
        stop,
        menu,
        close,
        fullscreen,
        info,
        loop
    };

    /** `dark` draws ink with a light glyph (the main action); otherwise a light button. */
    GlyphButton (const juce::String& name, Glyph glyph, bool dark);

    void setGlyph (Glyph newGlyph);
    Glyph getGlyph() const noexcept { return glyph; }

    void paintButton (juce::Graphics&, bool highlighted, bool down) override;

private:
    Glyph glyph;
    const bool dark;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GlyphButton)
};
} // namespace snds
