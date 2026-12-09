#include "ui/Theme.h"

#include <cmath>

namespace snds
{
namespace theme
{
KnobGeometry knobGeometry (juce::Rectangle<float> sliderArea)
{
    KnobGeometry geometry;
    geometry.centre = sliderArea.getCentre();
    // At most 28 px (a 56 px knob), so a row of knobs reads as one size and the division selector's
    // labels, printed outside its arc, stay inside the panel.
    geometry.radius =
        juce::jlimit (6.0f, 28.0f, juce::jmin (sliderArea.getWidth(), sliderArea.getHeight()) * 0.5f - 11.0f);
    geometry.arcRadius = geometry.radius + 7.0f;
    return geometry;
}

void styleKnob (juce::Slider& knob)
{
    knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    knob.setRotaryParameters (juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
    knob.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 96, 18);
}

void paintPlate (juce::Graphics& g, juce::Rectangle<float> area, float cornerSize)
{
    if (area.isEmpty())
        return;

    const auto bounds = area.reduced (0.5f);
    g.setColour (plate);
    g.fillRoundedRectangle (bounds, cornerSize);
    g.setColour (plateBorder);
    g.drawRoundedRectangle (bounds, cornerSize, 1.0f);
}
} // namespace theme

namespace
{
juce::Point<float> onCircle (juce::Point<float> centre, float radius, float angle)
{
    return centre.getPointOnCircumference (radius, angle);
}
} // namespace

SndsLookAndFeel::SndsLookAndFeel()
{
    using namespace theme;

    setColourScheme ({ wall, plate, plate, plateBorder, ink, control, juce::Colours::white, accent, ink });

    // Segoe UI is Windows' own interface face: lighter and more even than JUCE's default Verdana,
    // so small capitals and plain values read as one family.
    setDefaultSansSerifTypefaceName ("Segoe UI");

    setColour (juce::ResizableWindow::backgroundColourId, wall);
    setColour (juce::DocumentWindow::backgroundColourId, wall);
    setColour (juce::Label::textColourId, ink);
    setColour (juce::Label::textWhenEditingColourId, ink);
    setColour (juce::Label::outlineWhenEditingColourId, accent);

    setColour (juce::TextButton::buttonColourId, control);
    setColour (juce::TextButton::buttonOnColourId, accent);
    setColour (juce::TextButton::textColourOffId, ink);
    setColour (juce::TextButton::textColourOnId, juce::Colours::white);
    setColour (juce::ComboBox::outlineColourId, controlBorder);
    setColour (juce::ComboBox::backgroundColourId, juce::Colours::white);
    setColour (juce::ComboBox::textColourId, ink);
    setColour (juce::ComboBox::arrowColourId, inkMuted);

    setColour (juce::ToggleButton::textColourId, ink);
    setColour (juce::ToggleButton::tickColourId, accent);
    setColour (juce::ToggleButton::tickDisabledColourId, controlBorder);

    setColour (juce::TextEditor::backgroundColourId, juce::Colours::white);
    setColour (juce::TextEditor::textColourId, ink);
    setColour (juce::TextEditor::outlineColourId, controlBorder);
    setColour (juce::TextEditor::focusedOutlineColourId, accent);
    setColour (juce::TextEditor::highlightColourId, accent.withAlpha (0.25f));
    setColour (juce::CaretComponent::caretColourId, ink);

    setColour (juce::Slider::backgroundColourId, track);
    setColour (juce::Slider::trackColourId, accent);
    setColour (juce::Slider::thumbColourId, ink);
    setColour (juce::Slider::rotarySliderFillColourId, accent);
    setColour (juce::Slider::rotarySliderOutlineColourId, track);
    setColour (juce::Slider::textBoxTextColourId, inkMuted);
    setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour (juce::Slider::textBoxHighlightColourId, accent.withAlpha (0.25f));

    setColour (juce::ListBox::backgroundColourId, juce::Colours::white);
    setColour (juce::ListBox::outlineColourId, plateBorder);
    setColour (juce::ListBox::textColourId, ink);
    setColour (juce::ScrollBar::thumbColourId, controlBorder);

    setColour (juce::PopupMenu::backgroundColourId, plate);
    setColour (juce::PopupMenu::textColourId, ink);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, accent.withAlpha (0.18f));
    setColour (juce::PopupMenu::highlightedTextColourId, ink);
    setColour (juce::AlertWindow::backgroundColourId, plate);
    setColour (juce::AlertWindow::textColourId, ink);
    setColour (juce::AlertWindow::outlineColourId, plateBorder);
    setColour (juce::TooltipWindow::backgroundColourId, ink);
    setColour (juce::TooltipWindow::textColourId, plate);
    setColour (juce::TooltipWindow::outlineColourId, ink);
}

void SndsLookAndFeel::drawButtonBackground (
    juce::Graphics& g, juce::Button& button, const juce::Colour& backgroundColour, bool highlighted, bool down)
{
    const auto bounds = button.getLocalBounds().toFloat().reduced (0.5f);
    const auto radius = juce::jmin (7.0f, bounds.getHeight() * 0.5f);
    auto base = backgroundColour;

    if (down)
        base = base.darker (0.08f);
    else if (highlighted)
        base = base.darker (0.04f);

    if (! button.isEnabled())
        base = base.withMultipliedAlpha (0.5f);

    g.setColour (base);
    g.fillRoundedRectangle (bounds, radius);

    const auto on = button.getToggleState() && button.isColourSpecified (juce::TextButton::buttonOnColourId);
    g.setColour (on ? base.darker (0.15f)
                    : theme::controlBorder.withMultipliedAlpha (button.isEnabled() ? 1.0f : 0.6f));
    g.drawRoundedRectangle (bounds, radius, 1.0f);
}

void SndsLookAndFeel::drawLinearSlider (juce::Graphics& g,
                                        int x,
                                        int y,
                                        int width,
                                        int height,
                                        float sliderPos,
                                        float minSliderPos,
                                        float maxSliderPos,
                                        juce::Slider::SliderStyle style,
                                        juce::Slider& slider)
{
    if (slider.isBar() || slider.isTwoValue() || slider.isThreeValue())
    {
        LookAndFeel_V4::drawLinearSlider (g, x, y, width, height, sliderPos, minSliderPos, maxSliderPos, style, slider);
        return;
    }

    const auto alpha = slider.isEnabled() ? 1.0f : 0.4f;
    const auto area = juce::Rectangle<float> (
        static_cast<float> (x), static_cast<float> (y), static_cast<float> (width), static_cast<float> (height));
    constexpr float thickness = 4.0f;

    if (slider.isHorizontal())
    {
        const auto trackArea =
            juce::Rectangle<float> (area.getX(), area.getCentreY() - thickness * 0.5f, area.getWidth(), thickness);
        g.setColour (slider.findColour (juce::Slider::backgroundColourId).withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (trackArea, thickness * 0.5f);
        g.setColour (slider.findColour (juce::Slider::trackColourId).withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (trackArea.withRight (sliderPos), thickness * 0.5f);

        const auto thumb = juce::Rectangle<float> (10.0f, juce::jmin (18.0f, area.getHeight()))
                               .withCentre ({ sliderPos, area.getCentreY() });
        g.setColour (slider.findColour (juce::Slider::thumbColourId).withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (thumb, 3.0f);
    }
    else
    {
        const auto trackArea =
            juce::Rectangle<float> (area.getCentreX() - thickness * 0.5f, area.getY(), thickness, area.getHeight());
        g.setColour (slider.findColour (juce::Slider::backgroundColourId).withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (trackArea, thickness * 0.5f);
        g.setColour (slider.findColour (juce::Slider::trackColourId).withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (trackArea.withTop (sliderPos), thickness * 0.5f);

        const auto thumb = juce::Rectangle<float> (juce::jmin (26.0f, area.getWidth()), 8.0f)
                               .withCentre ({ area.getCentreX(), sliderPos });
        g.setColour (slider.findColour (juce::Slider::thumbColourId).withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (thumb, 4.0f);
    }
}

void SndsLookAndFeel::drawRotarySlider (juce::Graphics& g,
                                        int x,
                                        int y,
                                        int width,
                                        int height,
                                        float proportion,
                                        float startAngle,
                                        float endAngle,
                                        juce::Slider& slider)
{
    const auto area = juce::Rectangle<float> (
        static_cast<float> (x), static_cast<float> (y), static_cast<float> (width), static_cast<float> (height));
    const auto geometry = theme::knobGeometry (area);
    const auto centre = geometry.centre;
    const auto radius = geometry.radius;
    const auto alpha = slider.isEnabled() ? 1.0f : 0.45f;
    const auto angle = startAngle + proportion * (endAngle - startAngle);

    const auto range = slider.getMaximum() - slider.getMinimum();
    const auto stepped = slider.getInterval() > 0.0 && range / slider.getInterval() <= 12.0;

    if (stepped)
    {
        // A selector: one tick per position, no arc.
        const auto steps = juce::roundToInt (range / slider.getInterval());
        g.setColour (juce::Colour (0xffbdb8ae).withMultipliedAlpha (alpha));

        for (int i = 0; i <= steps; ++i)
        {
            const auto a = startAngle + (endAngle - startAngle) * static_cast<float> (i) / static_cast<float> (steps);
            g.drawLine (
                { onCircle (centre, geometry.arcRadius - 2.0f, a), onCircle (centre, geometry.arcRadius + 3.0f, a) },
                1.5f);
        }
    }
    else
    {
        g.setColour (theme::controlBorder.withMultipliedAlpha (alpha));

        for (int i = 0; i <= 10; ++i)
        {
            const auto a = startAngle + (endAngle - startAngle) * static_cast<float> (i) / 10.0f;
            g.drawLine (
                { onCircle (centre, geometry.arcRadius + 3.5f, a), onCircle (centre, geometry.arcRadius + 6.0f, a) },
                1.0f);
        }

        juce::Path background;
        background.addCentredArc (
            centre.x, centre.y, geometry.arcRadius, geometry.arcRadius, 0.0f, startAngle, endAngle, true);
        g.setColour (slider.findColour (juce::Slider::rotarySliderOutlineColourId).withMultipliedAlpha (alpha));
        g.strokePath (background,
                      juce::PathStrokeType (3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        // A bipolar knob (pan) fills from the middle; the others from the start.
        const auto bipolar = static_cast<bool> (slider.getProperties()[theme::bipolarProperty]);
        const auto from = bipolar ? (startAngle + endAngle) * 0.5f : startAngle;

        if (std::abs (angle - from) > 0.01f)
        {
            juce::Path value;
            value.addCentredArc (centre.x,
                                 centre.y,
                                 geometry.arcRadius,
                                 geometry.arcRadius,
                                 0.0f,
                                 juce::jmin (from, angle),
                                 juce::jmax (from, angle),
                                 true);
            g.setColour (slider.findColour (juce::Slider::rotarySliderFillColourId).withMultipliedAlpha (alpha));
            g.strokePath (value,
                          juce::PathStrokeType (3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
    }

    // The knurled rim, then the body with a soft highlight, then the pointer.
    const auto rim = radius + 3.0f;
    g.setColour (juce::Colour (0xff1d1c1a).withMultipliedAlpha (alpha));
    g.fillEllipse (juce::Rectangle<float> (rim * 2.0f, rim * 2.0f).withCentre (centre));
    g.setColour (juce::Colour (0xff3a3935).withMultipliedAlpha (alpha));

    for (int i = 0; i < 36; ++i)
    {
        const auto a = juce::MathConstants<float>::twoPi * static_cast<float> (i) / 36.0f;
        g.drawLine ({ onCircle (centre, radius, a), onCircle (centre, rim, a) }, 1.6f);
    }

    const auto body = juce::Rectangle<float> (radius * 2.0f, radius * 2.0f).withCentre (centre);
    g.setGradientFill (juce::ColourGradient (juce::Colour (0xff3d3c39).withMultipliedAlpha (alpha),
                                             centre.translated (-radius * 0.25f, -radius * 0.4f),
                                             juce::Colour (0xff1b1a18).withMultipliedAlpha (alpha),
                                             centre.translated (radius * 0.4f, radius * 0.6f),
                                             true));
    g.fillEllipse (body);

    juce::Path pointer;
    pointer.addRoundedRectangle (-1.5f, -radius * 0.88f, 3.0f, radius * 0.5f, 1.5f);
    g.setColour (theme::plate.withMultipliedAlpha (alpha));
    g.fillPath (pointer, juce::AffineTransform::rotation (angle).translated (centre.x, centre.y));
}

std::unique_ptr<juce::FocusOutline> SndsLookAndFeel::createFocusOutlineForComponent (juce::Component&)
{
    // The ring is drawn just inside the control's own bounds. JUCE puts it in a child of the
    // control's parent, so a ring outside the bounds would be clipped wherever the control touches
    // its parent's edge (the knobs, the keys at the end of the bottom bar).
    struct Ring final : public juce::FocusOutline::OutlineWindowProperties
    {
        juce::Rectangle<int> getOutlineBounds (juce::Component& c) override { return c.getScreenBounds(); }

        void drawOutline (juce::Graphics& g, int width, int height) override
        {
            const auto area =
                juce::Rectangle<float> (static_cast<float> (width), static_cast<float> (height)).reduced (1.0f);
            const auto shortSide = juce::jmin (area.getWidth(), area.getHeight());
            // Round controls (play, stop, menu, Close) get a circle; everything else rounded corners.
            const auto round = std::abs (area.getWidth() - area.getHeight()) < 2.0f && shortSide <= 48.0f;
            g.setColour (theme::accent);
            g.drawRoundedRectangle (area, round ? shortSide * 0.5f : 9.0f, 2.0f);
        }
    };

    return std::make_unique<juce::FocusOutline> (std::make_unique<Ring>());
}

void SndsLookAndFeel::drawCallOutBoxBackground (juce::CallOutBox& box,
                                                juce::Graphics& g,
                                                const juce::Path& path,
                                                juce::Image& cachedShadow)
{
    if (cachedShadow.isNull())
    {
        cachedShadow = juce::Image (juce::Image::ARGB, box.getWidth(), box.getHeight(), true);
        juce::Graphics shadowGraphics (cachedShadow);
        juce::DropShadow (juce::Colour (0x3028231a), 10, { 0, 3 }).drawForPath (shadowGraphics, path);
    }

    g.drawImageAt (cachedShadow, 0, 0);
    g.setColour (theme::plate);
    g.fillPath (path);
    g.setColour (theme::plateBorder);
    g.strokePath (path, juce::PathStrokeType (1.0f));
}

juce::Label* SndsLookAndFeel::createSliderTextBox (juce::Slider& slider)
{
    auto* label = LookAndFeel_V4::createSliderTextBox (slider);
    label->setFont (juce::FontOptions (12.0f));
    return label;
}

void SndsLookAndFeel::drawTickBox (juce::Graphics& g,
                                   juce::Component& component,
                                   float x,
                                   float y,
                                   float w,
                                   float h,
                                   bool ticked,
                                   bool isEnabled,
                                   bool,
                                   bool)
{
    const auto box = juce::Rectangle<float> (x, y, w, h).reduced (1.0f);
    const auto alpha = isEnabled ? 1.0f : 0.45f;
    const auto tick = component.findColour (juce::ToggleButton::tickColourId).withMultipliedAlpha (alpha);

    g.setColour ((ticked ? tick : juce::Colours::white).withMultipliedAlpha (alpha));
    g.fillRoundedRectangle (box, 4.0f);
    g.setColour (ticked ? tick.darker (0.15f) : theme::controlBorder.withMultipliedAlpha (alpha));
    g.drawRoundedRectangle (box, 4.0f, 1.0f);

    if (ticked)
    {
        juce::Path mark;
        mark.startNewSubPath (box.getX() + box.getWidth() * 0.25f, box.getCentreY());
        mark.lineTo (box.getX() + box.getWidth() * 0.43f, box.getBottom() - box.getHeight() * 0.28f);
        mark.lineTo (box.getRight() - box.getWidth() * 0.22f, box.getY() + box.getHeight() * 0.28f);
        g.setColour (juce::Colours::white.withMultipliedAlpha (alpha));
        g.strokePath (mark, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
}
} // namespace snds
