#include "ui/Keys.h"

#include "ui/Theme.h"

#include <array>
#include <cmath>

namespace snds
{
namespace
{
// The key icons, drawn in a square `box`, as strokes.
void drawKeyIcon (juce::Graphics& g, ToggleKey::Icon icon, juce::Rectangle<float> box, float weight = 1.6f)
{
    const auto w = box.getWidth();
    const juce::PathStrokeType stroke (weight, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
    juce::Path path;

    switch (icon)
    {
        case ToggleKey::Icon::sliders:
        {
            // Three faders with their caps at different heights.
            const std::array<float, 3> caps { 0.62f, 0.3f, 0.7f };

            for (size_t i = 0; i < caps.size(); ++i)
            {
                const auto x = box.getX() + w * (0.17f + 0.33f * static_cast<float> (i));
                const auto y = box.getY() + w * caps[i];
                path.startNewSubPath (x, box.getY() + w * 0.05f);
                path.lineTo (x, box.getBottom() - w * 0.05f);
                path.startNewSubPath (x - w * 0.13f, y);
                path.lineTo (x + w * 0.13f, y);
            }

            break;
        }
        case ToggleKey::Icon::eye:
        {
            const auto c = box.getCentre();
            path.startNewSubPath (box.getX(), c.y);
            path.quadraticTo (c.x, c.y - w * 0.62f, box.getRight(), c.y);
            path.quadraticTo (c.x, c.y + w * 0.62f, box.getX(), c.y);
            path.closeSubPath();
            path.addEllipse (juce::Rectangle<float> (w * 0.32f, w * 0.32f).withCentre (c));
            break;
        }
        case ToggleKey::Icon::none:
            return;
    }

    g.strokePath (path, stroke);
}

juce::Font keyFont()
{
    return juce::Font (juce::FontOptions (12.0f, juce::Font::bold).withKerningFactor (0.14f));
}

// The shared look of an on/off surface: white with a hairline, or ink.
void paintKeyFace (juce::Graphics& g, juce::Rectangle<float> area, bool on, bool highlighted, float alpha, float corner)
{
    auto fill = on ? theme::ink : juce::Colours::white;

    if (highlighted)
        fill = on ? fill.brighter (0.2f) : juce::Colour (0xfff6f4ef);

    g.setColour (fill.withMultipliedAlpha (alpha));
    g.fillRoundedRectangle (area, corner);
    g.setColour ((on ? theme::ink : theme::controlBorder).withMultipliedAlpha (alpha));
    g.drawRoundedRectangle (area, corner, 1.0f);
}
} // namespace

ToggleKey::ToggleKey (const juce::String& label, Icon keyIcon, Look keyLook)
    : KeyButton (label),
      icon (keyIcon),
      look (keyLook)
{
    setClickingTogglesState (true);
}

void ToggleKey::setAlert (bool shouldShow)
{
    if (alert == shouldShow)
        return;

    alert = shouldShow;
    repaint();
}

void ToggleKey::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    const auto alpha = isEnabled() ? 1.0f : 0.45f;
    const auto on = getToggleState();
    auto area = getLocalBounds().toFloat().reduced (0.5f);

    if (down)
        area.translate (0.0f, 1.0f);

    const auto filled = look == Look::fill && on;
    paintKeyFace (g, area, filled, highlighted, alpha, 9.0f);

    const auto font = keyFont();
    const auto labelWidth = juce::GlyphArrangement::getStringWidth (font, getButtonText());
    const auto iconSize = icon == Icon::none ? 0.0f : 15.0f;
    const auto gap = icon == Icon::none ? 0.0f : 7.0f;
    auto row = area.withSizeKeepingCentre (iconSize + gap + labelWidth, area.getHeight());

    // Fill: plate on ink, or ink on white. Mark: bold ink when on, grey when off.
    const auto dimmed = look == Look::mark && ! on;
    const auto content = filled ? theme::plate : dimmed ? theme::controlBorder.darker (0.25f) : theme::ink;
    const auto weight = look == Look::mark ? (on ? 2.2f : 1.4f) : 1.6f;
    g.setColour (content.withMultipliedAlpha (alpha));

    if (icon != Icon::none)
    {
        const auto box = row.removeFromLeft (iconSize).withSizeKeepingCentre (iconSize, iconSize);
        drawKeyIcon (g, icon, box, weight);

        if (dimmed) // struck through, with a white gap so the line reads over the icon
        {
            const juce::Line<float> slash (box.getTopLeft().translated (0.5f, 0.5f),
                                           box.getBottomRight().translated (-0.5f, -0.5f));
            g.setColour (juce::Colours::white.withMultipliedAlpha (alpha));
            g.drawLine (slash, 3.6f); // a halo, so the eye's lines break where the slash crosses them
            g.setColour (content.withMultipliedAlpha (alpha));
            g.drawLine (slash, 1.5f);
        }
    }

    row.removeFromLeft (gap);
    g.setFont (font);
    g.drawText (getButtonText(), row, juce::Justification::centredLeft, false);

    if (alert)
    {
        const auto dot =
            juce::Rectangle<float> (9.0f, 9.0f).withCentre ({ area.getRight() - 7.0f, area.getY() + 7.0f });
        g.setColour (theme::plate);
        g.fillEllipse (dot.expanded (1.5f));
        g.setColour (theme::mute);
        g.fillEllipse (dot);
    }
}

//==============================================================================
ABSwitch::ABSwitch()
{
    aHalf.setTitle ("A: Stem Mix");
    bHalf.setTitle ("B: Original");
    aHalf.setTooltip ("A: your Stem Mix");
    bHalf.setTooltip ("B: the Original, at the same position");
    aHalf.onClick = [this]
    {
        if (onChoose)
            onChoose (false);
    };
    bHalf.onClick = [this]
    {
        if (onChoose)
            onChoose (true);
    };
    addAndMakeVisible (aHalf);
    addAndMakeVisible (bHalf);
    setOriginal (false);
}

void ABSwitch::setOriginal (bool original)
{
    aHalf.setToggleState (! original, juce::dontSendNotification);
    bHalf.setToggleState (original, juce::dontSendNotification);
}

void ABSwitch::paint (juce::Graphics& g)
{
    const auto alpha = isEnabled() ? 1.0f : 0.45f;
    const auto area = getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (juce::Colours::white.withMultipliedAlpha (alpha));
    g.fillRoundedRectangle (area, 9.0f);
    g.setColour (theme::controlBorder.withMultipliedAlpha (alpha));
    g.drawRoundedRectangle (area, 9.0f, 1.0f);
}

void ABSwitch::resized()
{
    auto inner = getLocalBounds().reduced (3);
    aHalf.setBounds (inner.removeFromLeft (inner.getWidth() / 2).withTrimmedRight (1));
    bHalf.setBounds (inner.withTrimmedLeft (1));
}

void ABSwitch::enablementChanged()
{
    repaint();
}

void ABSwitch::Half::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    const auto alpha = isEnabled() ? 1.0f : 0.45f;
    const auto on = getToggleState();
    auto area = getLocalBounds().toFloat();

    if (down)
        area.translate (0.0f, 1.0f);

    if (on || highlighted)
    {
        g.setColour ((on ? (highlighted ? theme::ink.brighter (0.2f) : theme::ink) : juce::Colour (0xfff6f4ef))
                         .withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (area, 6.0f);
    }

    g.setColour ((on ? theme::plate : theme::ink).withMultipliedAlpha (alpha));
    g.setFont (keyFont());
    g.drawText (getButtonText(), area, juce::Justification::centred, false);
}

//==============================================================================
namespace
{
// Room either side of the text, so the keyboard focus ring does not touch it.
constexpr int linkPad = 5;

juce::Font linkFont()
{
    return juce::Font (juce::FontOptions (12.0f));
}
} // namespace

LinkButton::LinkButton (const juce::String& text)
    : KeyButton (text)
{
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

int LinkButton::getIdealWidth() const
{
    // Rounded up with a pixel to spare: drawn text can come out a little wider than measured.
    return static_cast<int> (std::ceil (juce::GlyphArrangement::getStringWidth (linkFont(), getButtonText()))) + 2
         + 2 * linkPad;
}

void LinkButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    const auto colour =
        (down ? theme::accent.darker (0.2f) : theme::accent).withMultipliedAlpha (isEnabled() ? 1.0f : 0.45f);
    const auto font = linkFont();
    g.setColour (colour);
    g.setFont (font);
    const auto area = getLocalBounds().toFloat().reduced (static_cast<float> (linkPad), 0.0f);
    g.drawText (getButtonText(), area, juce::Justification::centredLeft, false);

    if (highlighted && isEnabled())
    {
        const auto baseline = area.getCentreY() + (font.getAscent() - font.getDescent()) * 0.5f + 1.5f;
        g.fillRect (area.getX(), baseline, juce::GlyphArrangement::getStringWidth (font, getButtonText()), 1.0f);
    }
}

//==============================================================================
GlyphButton::GlyphButton (const juce::String& name, Glyph initialGlyph, bool isDark)
    : KeyButton (name),
      glyph (initialGlyph),
      dark (isDark)
{
    setTitle (name);
}

void GlyphButton::setGlyph (Glyph newGlyph)
{
    if (newGlyph == glyph)
        return;

    glyph = newGlyph;
    repaint();
}

void GlyphButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    const auto alpha = isEnabled() ? 1.0f : 0.4f;
    const auto size = static_cast<float> (juce::jmin (getWidth(), getHeight())) - 2.0f;
    auto circle = juce::Rectangle<float> (size, size).withCentre (getLocalBounds().toFloat().getCentre());

    if (down)
        circle.translate (0.0f, 1.0f);

    const auto filled = dark || getToggleState(); // a light toggle (Loop) fills with ink while on
    auto fill = filled ? theme::ink : juce::Colours::white;

    if (highlighted)
        fill = filled ? fill.brighter (0.25f) : juce::Colour (0xfff2f0eb);

    g.setColour (fill.withMultipliedAlpha (alpha));
    g.fillEllipse (circle);

    if (! filled)
    {
        g.setColour (theme::controlBorder.withMultipliedAlpha (alpha));
        g.drawEllipse (circle, 1.0f);
    }

    g.setColour ((filled ? theme::plate : theme::ink).withMultipliedAlpha (alpha));
    const auto c = circle.getCentre();
    const auto s = size * 0.32f; // glyph half-size

    switch (glyph)
    {
        case Glyph::play:
        {
            juce::Path triangle;
            triangle.addTriangle (
                c.x - s * 0.62f, c.y - s * 0.8f, c.x - s * 0.62f, c.y + s * 0.8f, c.x + s * 0.85f, c.y);
            g.fillPath (triangle);
            break;
        }
        case Glyph::pause:
            g.fillRoundedRectangle (c.x - s * 0.7f, c.y - s * 0.75f, s * 0.48f, s * 1.5f, 1.0f);
            g.fillRoundedRectangle (c.x + s * 0.22f, c.y - s * 0.75f, s * 0.48f, s * 1.5f, 1.0f);
            break;
        case Glyph::stop:
            g.fillRoundedRectangle (c.x - s * 0.6f, c.y - s * 0.6f, s * 1.2f, s * 1.2f, 1.5f);
            break;
        case Glyph::close:
        {
            const auto d = s * 0.6f;
            g.drawLine (c.x - d, c.y - d, c.x + d, c.y + d, 1.8f);
            g.drawLine (c.x - d, c.y + d, c.x + d, c.y - d, 1.8f);
            break;
        }
        case Glyph::fullscreen:
        {
            // Four corner brackets.
            const auto d = s * 0.75f, l = s * 0.42f;
            juce::Path corners;

            for (const auto [x, y] : { std::pair { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } })
            {
                corners.startNewSubPath (c.x + x * d, c.y + y * (d - l));
                corners.lineTo (c.x + x * d, c.y + y * d);
                corners.lineTo (c.x + x * (d - l), c.y + y * d);
            }

            g.strokePath (corners,
                          juce::PathStrokeType (1.6f, juce::PathStrokeType::mitered, juce::PathStrokeType::square));
            break;
        }
        case Glyph::info:
            g.fillEllipse (juce::Rectangle<float> (s * 0.3f, s * 0.3f).withCentre ({ c.x, c.y - s * 0.55f }));
            g.fillRoundedRectangle (c.x - s * 0.13f, c.y - s * 0.22f, s * 0.26f, s * 0.92f, s * 0.1f);
            break;
        case Glyph::loop:
        {
            // Two arrows chasing each other round a rounded rectangle (repeat).
            const auto x = s * 0.95f, y = s * 0.55f, r = s * 0.35f, head = s * 0.32f;
            juce::Path arrows;
            arrows.startNewSubPath (c.x - x, c.y + y * 0.15f);
            arrows.lineTo (c.x - x, c.y - y + r);
            arrows.quadraticTo (c.x - x, c.y - y, c.x - x + r, c.y - y);
            arrows.lineTo (c.x + x, c.y - y);
            arrows.startNewSubPath (c.x + x - head, c.y - y - head);
            arrows.lineTo (c.x + x, c.y - y);
            arrows.lineTo (c.x + x - head, c.y - y + head);
            arrows.startNewSubPath (c.x + x, c.y - y * 0.15f);
            arrows.lineTo (c.x + x, c.y + y - r);
            arrows.quadraticTo (c.x + x, c.y + y, c.x + x - r, c.y + y);
            arrows.lineTo (c.x - x, c.y + y);
            arrows.startNewSubPath (c.x - x + head, c.y + y - head);
            arrows.lineTo (c.x - x, c.y + y);
            arrows.lineTo (c.x - x + head, c.y + y + head);
            g.strokePath (arrows,
                          juce::PathStrokeType (1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            break;
        }
        case Glyph::menu:
            for (int i = -1; i <= 1; ++i)
                g.fillRoundedRectangle (
                    c.x - s * 0.75f, c.y + static_cast<float> (i) * s * 0.55f - 0.8f, s * 1.5f, 1.6f, 0.8f);
            break;
    }
}
} // namespace snds
