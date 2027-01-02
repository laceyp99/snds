#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "app/ErrorReport.h"
#include "app/MixService.h"
#include "app/PlaybackController.h"
#include "app/SongSession.h"
#include "model/Artwork.h"
#include "rendering/ArtworkPalette.h"
#include "rendering/VisualController.h"
#include "rendering/VisualHost.h"
#include "ui/ArtworkLoader.h"
#include "ui/FullscreenVisuals.h"
#include "ui/Keys.h"

#include <functional>
#include <optional>

namespace snds
{
/** The player: a speaker cabinet standing in the room, with the open song's reactive artwork as the
    woofer's dust cap. The cone moves with the same drums and bass effects that drive the artwork.
    Under the speaker: one row of visual controls (the VISUALS key for effects on/off, intensity, and
    fullscreen), and, only when the original is unavailable, why, with Locate Original. The song's
    details and the renderer's detail line live in the song card (SongCard), not on the panel.

    The artwork is a rendering::VisualHost driven by a VisualController, framed as a circle. Each tick
    (30 Hz) the panel takes the newest analysis from the current MixProcessor (through the MixService)
    while the song plays, and a silent one otherwise, so the picture settles when the music stops.
    Selecting the Original makes it static. The host is started once the panel is on screen (the GPU
    tier needs a visible window). Intensity and effects on/off are session settings, not mix state:
    nothing here is persisted and the mix reset does not touch them.

    The song's picture is decoded in the background (ArtworkLoader). An ordinary cover still appears with
    its song; while a large one loads, the cap is plain (never the previous song's picture) and the colours stay.

    Fullscreen moves the same host into a FullscreenVisualsWindow (square framing) and back.
*/
class SongPanel final : public juce::Component, private juce::Timer
{
public:
    /** The overrides and factory exist for tests (forced failures, fake renderers). */
    explicit SongPanel (rendering::RenderOverrides overrides = rendering::RenderOverrides::fromEnvironment(),
                        rendering::VisualHost::RendererFactory factory = {});
    ~SongPanel() override;

    /** Shows the song, or the empty state for nullopt. */
    void setSong (const std::optional<OpenSong>& song);

    /** The open song's original turned out to be available or missing: shows or hides Locate Original. */
    void updateOriginal (const OpenSong& resolved);

    /** Called when the user asks to locate the original (the button is shown only when it is missing). */
    std::function<void()> onLocateOriginal;

    /** The player to read (Stem Mix or Original, playing or not) and to drive from fullscreen; may be null. */
    void setController (PlaybackController* newController)
    {
        playback = newController;
        viewSource = newController != nullptr
                       ? std::function<PlaybackView()> ([newController] { return newController->view(); })
                       : std::function<PlaybackView()>();
    }

    /** Where the visuals learn whether music plays and whether the Original is selected. Set by
        setController; tests replace it. */
    std::function<PlaybackView()> viewSource;

    /** Called (message thread) when the renderer steps down a tier, with the reason as plain strings, so
        the app can show the shared notice and log it. Skipped tiers that simply do not exist are not reported. */
    std::function<void (const RendererFallbackInfo&)> onRendererFallback;

    /** Where the visuals read the analysis from (the newest processor); null means silence. */
    void setMixService (MixService* mix) noexcept { mixService = mix; }

    rendering::VisualHost& getVisualHost() noexcept { return visualHost; }
    rendering::VisualController& getVisualController() noexcept { return visuals; }

    /** Locating needs the session to be idle. */
    void setLocateEnabled (bool enabled);
    void setOriginalUnavailable (const juce::String& reason);

    //==========================================================================
    // Visuals.

    /** Whether the host may start now. By default: the panel is showing in a window. Tests replace it. */
    std::function<bool()> canStartVisuals;

    /** The clock the easing uses (milliseconds). Real time by default; tests drive it. */
    std::function<double()> clockMs = [] { return juce::Time::getMillisecondCounterHiRes(); };

    /** Whether the fullscreen window uses the system's kiosk mode (covers the display). Tests turn it
        off to get an ordinary window. */
    bool useKioskMode = true;

    /** Reads a picture file, on a background thread. Tests replace it. */
    std::function<juce::Image (const juce::File&)> decodeArtwork = loadArtworkForDisplay;

    /** True while the open song's picture is still being decoded. */
    bool isArtworkLoading() const noexcept { return artworkLoader.isLoading(); }

    /** One visuals tick (the timer calls it): starts the host when allowed, follows the Original/Stem
        Mix choice, feeds the controller, and refreshes the detail line. Public for tests. */
    void tickVisuals();

    /** The renderer detail line shown under the artwork. */
    const juce::String& getVisualsDetail() const noexcept { return detailText; }

    void enterFullscreen();
    void exitFullscreen();
    ToggleKey& effectsControl() noexcept { return effectsToggle; }
    juce::Slider& intensityControl() noexcept { return intensitySlider; }
    juce::Button& fullscreenControl() noexcept { return fullscreenButton; }
    bool isFullscreen() const noexcept { return fullscreen != nullptr; }
    FullscreenVisualsWindow* getFullscreenWindow() noexcept { return fullscreen.get(); }

    /** The accent palette taken from the artwork of the open song (or the default styling when there
        is no usable artwork). The player's accents and the fullscreen bars follow it. */
    const rendering::ThemePalette& getTheme() const noexcept { return theme; }

    /** Part of this panel that something lies over (a floating mix panel), in this panel's
        coordinates; empty when nothing does. A GL surface cannot be drawn over, so while this covers
        the dust cap the surface moves aside and the plain artwork shows (as when scrolled out of view). */
    void setCoveredArea (juce::Rectangle<int> area);

    /** The cabinet, in this panel's coordinates (the window draws the floor line from it). */
    juce::Rectangle<int> getCabinetBounds() const noexcept { return cabinet; }

    /** How far the cone is pushed out now, 0..1 (from the drums pulse and the bass depth). */
    float getConeExcursion() const noexcept { return excursion; }

    void paint (juce::Graphics&) override;
    void resized() override;
    void lookAndFeelChanged() override;

    /** The size of the generated cover used when a song has no artwork (rendered at twice this). */
    static constexpr int artworkSize = 160;

private:
    void timerCallback() override { tickVisuals(); }
    /** What the shown picture was made from: a changed file is another picture. */
    struct ArtworkSource
    {
        explicit ArtworkSource (const OpenSong& song);
        bool operator== (const ArtworkSource&) const = default;

        juce::File file;
        juce::Time modified;
        juce::int64 size = 0;
        juce::String seed; // of the generated cover, for a song without a usable picture
    };

    void loadArtwork();
    void showArtwork (const juce::Image& image);
    void refreshTheme();
    void applyTheme();
    juce::Colour basePanelColour() const;
    void syncVisualControls();
    void updateDetail();
    bool isHostFullyInView() const;
    void pushArtwork();
    void paintSpeaker (juce::Graphics& g);
    juce::Rectangle<int> wooferBounds() const;

    std::optional<OpenSong> song;
    juce::Image artwork; // invalid while it loads
    std::optional<ArtworkSource> artworkSource;
    PlaybackController* playback = nullptr;
    MixService* mixService = nullptr;

    juce::TextButton locateButton { "Locate Original..." };

    juce::Rectangle<int> cabinet, warningArea, coveredArea;
    juce::Rectangle<float> baffle, woofer, tweeter, cap;
    float excursion = 0.0f;

    rendering::VisualHost visualHost;
    rendering::VisualController visuals { visualHost };
    ToggleKey effectsToggle { "VISUALS", ToggleKey::Icon::eye, ToggleKey::Look::mark };
    juce::Slider intensitySlider;
    juce::Label intensityLabel;
    GlyphButton fullscreenButton { "Fullscreen", GlyphButton::Glyph::fullscreen, false };
    juce::String detailText;
    int ticksSinceDetail = 1000;
    std::unique_ptr<FullscreenVisualsWindow> fullscreen;
    rendering::ThemePalette theme;
    ArtworkLoader artworkLoader; // last: destroyed first, so nothing is delivered to a dying panel

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SongPanel)
};

/** "3:07" for a duration in seconds. */
juce::String formatDuration (double seconds);
} // namespace snds
