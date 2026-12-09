#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace snds
{
/** The app's colours, in one place. The look is a light "white room": a pale wall and floor, white
    plates that hold the controls, dark ink for text, and one amber accent for levels and active
    states. Every colour used for text on a plate meets WCAG AA (4.5:1) against it. */
namespace theme
{
// The room and the plates.
inline const juce::Colour wall { 0xffefeeeb };
inline const juce::Colour floor { 0xffe7e5e1 };
inline const juce::Colour plate { 0xfffcfbf9 };
inline const juce::Colour plateBorder { 0xffe0ddd6 };

// Text.
inline const juce::Colour ink { 0xff22211f };
inline const juce::Colour inkMuted { 0xff6f6a61 };

// Controls.
inline const juce::Colour control { 0xfff3f1ec };
inline const juce::Colour controlBorder { 0xffd9d5cc };
inline const juce::Colour track { 0xffe6e3dd };

// Levels and accents.
inline const juce::Colour gainSegment { 0xffecdcc0 }; // a light-column segment below the fader cap
inline const juce::Colour level { 0xffe39a3b };       // a segment lit by what is playing
inline const juce::Colour levelHot { 0xffd9533f };    // above 0 dBFS; the red zone of the stem meters

// The stem meters' zones, bottom to top: green, then yellow from -12 dBFS, then red from -6 dBFS.
inline const juce::Colour meterGreen { 0xff4caf5a };
inline const juce::Colour meterYellow { 0xffe6b422 };
inline constexpr float meterYellowFromDb = -12.0f;
inline constexpr float meterRedFromDb = -6.0f;
inline const juce::Colour accent { 0xffc98635 }; // knob arcs, solo, focus
inline const juce::Colour ledAmber { 0xfff0b45a };
inline const juce::Colour ledBlue { 0xff5a9be8 };
inline const juce::Colour lcd { 0xff22211f };
inline const juce::Colour lcdText { 0xfff0b45a };

// States (readable on a plate).
inline const juce::Colour mute { 0xffc9473a };
inline const juce::Colour error { 0xffcf222e };
inline const juce::Colour warning { 0xff9a6700 };
inline const juce::Colour info { 0xff0969da };

// The speaker.
inline const juce::Colour coneCentre { 0xff0e0e10 }; // also what the dust-cap artwork shows outside its circle

/** Geometry shared by the knob drawing and anything printed around a knob (the division labels). */
struct KnobGeometry
{
    juce::Point<float> centre;
    float radius = 0.0f; // the knob body
    float arcRadius = 0.0f;
};
KnobGeometry knobGeometry (juce::Rectangle<float> sliderArea);

/** Set (true) on a knob whose arc grows from the middle in both directions (pan). */
inline constexpr const char* bipolarProperty = "snds.bipolar";

/** The one knob style: a 270-degree turn with the value under it. */
void styleKnob (juce::Slider& knob);

/** A white plate with a hairline border: the surface every group of controls sits on. */
void paintPlate (juce::Graphics& g, juce::Rectangle<float> area, float cornerSize = 14.0f);
} // namespace theme

/** The look of every stock control: flat light buttons, thin tracks with a dark thumb, and dark
    knurled knobs with an amber arc. Installed as the default look and feel by the application. */
class SndsLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    SndsLookAndFeel();

    void drawButtonBackground (
        juce::Graphics&, juce::Button&, const juce::Colour& backgroundColour, bool highlighted, bool down) override;

    void drawLinearSlider (juce::Graphics&,
                           int x,
                           int y,
                           int width,
                           int height,
                           float sliderPos,
                           float minSliderPos,
                           float maxSliderPos,
                           juce::Slider::SliderStyle,
                           juce::Slider&) override;

    void drawRotarySlider (juce::Graphics&,
                           int x,
                           int y,
                           int width,
                           int height,
                           float sliderPosProportional,
                           float rotaryStartAngle,
                           float rotaryEndAngle,
                           juce::Slider&) override;

    juce::Label* createSliderTextBox (juce::Slider&) override;

    /** Pop-up cards (the song details): a white plate with a hairline border and a soft shadow. */
    void drawCallOutBoxBackground (juce::CallOutBox&, juce::Graphics&, const juce::Path&, juce::Image&) override;
    int getCallOutBoxBorderSize (const juce::CallOutBox&) override { return 22; }
    float getCallOutBoxCornerSize (const juce::CallOutBox&) override { return 12.0f; }

    /** Keyboard focus: an amber ring that follows the control's corners (the stock outline is yellow). */
    std::unique_ptr<juce::FocusOutline> createFocusOutlineForComponent (juce::Component&) override;

    void drawTickBox (juce::Graphics&,
                      juce::Component&,
                      float x,
                      float y,
                      float w,
                      float h,
                      bool ticked,
                      bool isEnabled,
                      bool highlighted,
                      bool down) override;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SndsLookAndFeel)
};
} // namespace snds
