#include "ui/SongPanel.h"

#include "rendering/VisualStatus.h"
#include "ui/Theme.h"

#include <cmath>

namespace snds
{
namespace
{
constexpr int controlsHeight = 40;
constexpr int visualsTickHz = 30;
constexpr float cabinetAspect = 300.0f / 378.0f; // width / height
constexpr int maxCabinetWidth = 380;
constexpr float capShare = 0.34f; // the dust cap's share of the woofer's diameter

const juce::Colour walnutDark (0xff553620);
const juce::Colour walnutLight (0xff7d5434);
const juce::Colour baffleColour (0xff161514);
} // namespace

juce::String formatDuration (double seconds)
{
    const auto total = static_cast<int> (std::round (juce::jmax (0.0, seconds)));
    return juce::String (total / 60) + ":" + juce::String (total % 60).paddedLeft ('0', 2);
}

SongPanel::SongPanel (rendering::RenderOverrides overrides, rendering::VisualHost::RendererFactory factory)
    : visualHost (std::move (overrides), std::move (factory))
{
    locateButton.onClick = [this]
    {
        if (onLocateOriginal)
            onLocateOriginal();
    };
    addChildComponent (locateButton);

    addChildComponent (visualHost); // shown with the first song; started once the panel is on screen

    effectsToggle.setToggleState (visuals.getSettings().effectsEnabled, juce::dontSendNotification);
    effectsToggle.setTitle ("Visual effects");
    effectsToggle.setTooltip ("Turn the artwork effects on or off");
    effectsToggle.onClick = [this] { visuals.setEffectsEnabled (effectsToggle.getToggleState()); };
    addAndMakeVisible (effectsToggle);

    intensityLabel.setText ("INTENSITY", juce::dontSendNotification);
    intensityLabel.setFont (juce::FontOptions (10.5f, juce::Font::bold).withKerningFactor (0.16f));
    intensityLabel.setColour (juce::Label::textColourId, theme::inkMuted);
    intensityLabel.setJustificationType (juce::Justification::centredRight);
    addAndMakeVisible (intensityLabel);

    intensitySlider.setRange (0.0, 100.0, 1.0);
    intensitySlider.setSliderStyle (juce::Slider::LinearHorizontal);
    intensitySlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    intensitySlider.setPopupDisplayEnabled (true, true, nullptr); // the value shows while dragging
    intensitySlider.setTextValueSuffix ("%");
    intensitySlider.setTitle ("Visual intensity");
    intensitySlider.setTooltip ("How strongly the artwork reacts to the music");
    intensitySlider.setValue (static_cast<double> (visuals.getSettings().intensity) * 100.0,
                              juce::dontSendNotification);
    intensitySlider.onValueChange = [this]
    { visuals.setIntensity (static_cast<float> (intensitySlider.getValue() / 100.0)); };
    addAndMakeVisible (intensitySlider);

    fullscreenButton.setTooltip ("Show the visuals on the whole screen (Esc leaves)");
    fullscreenButton.onClick = [this] { enterFullscreen(); };
    fullscreenButton.setEnabled (false);
    addAndMakeVisible (fullscreenButton);

    visualHost.setFallbackListener (
        [this] (const rendering::FallbackEvent& event)
        {
            if (event.cause == rendering::FallbackCause::unavailable || ! onRendererFallback)
                return;

            onRendererFallback ({ rendering::tierName (event.from),
                                  rendering::tierName (event.to),
                                  rendering::causeName (event.cause),
                                  event.detail });
        });

    canStartVisuals = [this] { return isShowing() && getPeer() != nullptr; };
    startTimerHz (visualsTickHz);
}

SongPanel::~SongPanel()
{
    stopTimer();
    exitFullscreen();
}

void SongPanel::setLocateEnabled (bool enabled)
{
    locateButton.setEnabled (enabled);
}

void SongPanel::setOriginalUnavailable (const juce::String& reason)
{
    if (! song)
        return;

    song->originalAvailable = false;
    song->originalNote = reason;
    locateButton.setVisible (true);
    resized();
    repaint();
}

void SongPanel::setSong (const std::optional<OpenSong>& newSong)
{
    song = newSong;
    const auto source = song ? std::optional<ArtworkSource> (*song) : std::nullopt;

    // The open song is set again when its tempo changes or its original is located: same picture.
    if (source != artworkSource || ! song)
    {
        artworkSource = source;
        loadArtwork();
    }

    visuals.reset(); // a new song starts from the plain artwork

    visualHost.setVisible (song.has_value() || visualHost.isStarted());
    fullscreenButton.setEnabled (song.has_value());

    if (! song)
        exitFullscreen();

    locateButton.setVisible (song.has_value() && song->originalMissing());
    resized();
    repaint();
    updateDetail();
}

void SongPanel::updateOriginal (const OpenSong& resolved)
{
    song = resolved;
    locateButton.setVisible (song->originalMissing());
    resized();
    repaint();
}

void SongPanel::setCoveredArea (juce::Rectangle<int> area)
{
    coveredArea = area;

    // At once, not on the next tick: a frame of the GL surface over the panel would show.
    if (fullscreen == nullptr)
        visualHost.setOccluded (! isHostFullyInView() || visualHost.getBounds().intersects (coveredArea));
}

SongPanel::ArtworkSource::ArtworkSource (const OpenSong& openSong)
    : file (openSong.artworkFile()),
      modified (file.getLastModificationTime()),
      size (file.getSize()),
      seed (openSong.song().source.fileName)
{
}

void SongPanel::loadArtwork()
{
    artwork = {};
    artworkLoader.cancel();

    if (song && artworkSource->file.existsAsFile())
    {
        artworkLoader.load ([decode = decodeArtwork, file = artworkSource->file] { return decode (file); },
                            [this] (const juce::Image& image) { showArtwork (image); });

        if (! artworkLoader.isLoading())
            return; // decoded and shown already
    }
    else if (song)
    {
        showArtwork ({});
        return;
    }
    else
    {
        refreshTheme();
    }

    pushArtwork(); // while a picture loads, the colours stay: they change once, together with it
}

void SongPanel::showArtwork (const juce::Image& image)
{
    artwork = image.isValid() ? image : makeFallbackArtwork (artworkSource->seed, artworkSize * 2);
    refreshTheme();
    pushArtwork();
}

void SongPanel::pushArtwork()
{
    rendering::ArtworkInput input;
    input.image = artwork;

    if (song && ! artwork.isValid())
    {
        // Still loading. A plain picture, not none: without one the GPU tier keeps the last song's.
        input.image = juce::Image (juce::Image::RGB, 1, 1, false);
        input.image.setPixelAt (0, 0, theme::coneCentre);
    }

    input.palette = rendering::derivePalette (input.image);
    input.circular = fullscreen == nullptr; // the dust cap; fullscreen shows the whole picture
    input.surround = theme::coneCentre;
    visualHost.setArtwork (input);
}

//==============================================================================
juce::Colour SongPanel::basePanelColour() const
{
    return findColour (juce::ResizableWindow::backgroundColourId).brighter (0.15f);
}

void SongPanel::refreshTheme()
{
    const auto panel = basePanelColour();
    const auto text = findColour (juce::Label::textColourId);
    theme = artwork.isValid() ? rendering::makeThemePalette (artwork, panel, text)
                              : rendering::defaultThemePalette (panel, text);

    if (artwork.isValid() && ! theme.fromArtwork)
        juce::Logger::writeToLog ("visuals: using the default colours because " + theme.reason);

    applyTheme();
}

void SongPanel::applyTheme()
{
    auto style = [this] (juce::Component& c, int id, juce::Colour colour)
    {
        if (theme.fromArtwork)
            c.setColour (id, colour);
        else
            c.removeColour (id); // back to the look and feel's own colour
    };

    style (intensitySlider, juce::Slider::thumbColourId, theme.accent);
    style (intensitySlider, juce::Slider::trackColourId, theme.accent);

    if (fullscreen != nullptr)
        fullscreen->getContent().setTheme (theme);

    repaint();
}

void SongPanel::lookAndFeelChanged()
{
    refreshTheme();
}

bool SongPanel::isHostFullyInView() const
{
    // Walk up the parents, clipping to each (a scrolled-out or half-covered host is not fully in view).
    auto visible = visualHost.getLocalBounds();
    const juce::Component* current = &visualHost;

    while (const auto* parent = current->getParentComponent())
    {
        visible = parent->getLocalArea (current, visible).getIntersection (parent->getLocalBounds());

        if (visible.isEmpty())
            return false;

        current = parent;
    }

    return visible == current->getLocalArea (&visualHost, visualHost.getLocalBounds());
}

void SongPanel::syncVisualControls()
{
    effectsToggle.setToggleState (visuals.getSettings().effectsEnabled, juce::dontSendNotification);
    intensitySlider.setValue (static_cast<double> (visuals.getSettings().intensity) * 100.0,
                              juce::dontSendNotification);
}

void SongPanel::updateDetail()
{
    detailText = rendering::describeVisuals (visualHost.tier(),
                                             visualHost.status(),
                                             visualHost.events(),
                                             visuals.getSettings().staticMode,
                                             visuals.getSettings().effectsEnabled);

    if (fullscreen != nullptr)
        fullscreen->getContent().setStatusText (detailText);

    ticksSinceDetail = 0;
}

void SongPanel::tickVisuals()
{
    if (song && ! visualHost.isStarted() && canStartVisuals && canStartVisuals())
    {
        visualHost.setVisible (true);
        visualHost.start();
        updateDetail();
    }

    if (fullscreen == nullptr)
        visualHost.setOccluded (! isHostFullyInView() || visualHost.getBounds().intersects (coveredArea));

    // What the user has chosen on the transport, and whether music is actually playing.
    const auto view = viewSource ? viewSource() : PlaybackView();
    visuals.setOriginalSelected (view.originalSelected);

    dsp::VisualSnapshot snapshot; // silence: the picture settles when nothing plays
    const auto playing = view.state == PlaybackState::playing && ! view.buffering;

    if (playing && mixService != nullptr)
        if (const auto processor = mixService->processor())
            processor->visuals().read (snapshot);

    // A still picture has nothing to animate: skip the work (the Original, or the static tier).
    if (visualHost.tier() != rendering::RenderTier::staticImage)
        visuals.update (snapshot, clockMs());

    // The cone follows the same eased drums pulse and bass depth as the picture (still when static).
    const auto effects = visualHost.currentEffects();
    const auto target =
        juce::jlimit (0.0f, 1.0f, (effects.scale - 1.0f) / rendering::limits::scale * 0.6f + effects.depth * 0.5f);

    if (std::abs (target - excursion) > 0.003f)
    {
        excursion = target;
        repaint (wooferBounds());
    }

    if (++ticksSinceDetail >= visualsTickHz / 2)
        updateDetail();
}

//==============================================================================
void SongPanel::enterFullscreen()
{
    if (fullscreen != nullptr || ! song)
        return;

    FullscreenActions actions;
    actions.view = [this] { return viewSource ? viewSource() : PlaybackView(); };
    actions.togglePlay = [this]
    {
        if (playback != nullptr)
            playback->togglePlay();
    };
    actions.seekToFraction = [this] (double fraction)
    {
        if (playback != nullptr)
            playback->seekToFraction (fraction);
    };

    auto content = std::make_unique<FullscreenVisualsContent> (
        visualHost, visuals, std::move (actions), song->song().source.fileName);

    // Leaving is deferred: it must not destroy the screen from inside its own key or button handler.
    const auto leave = [safe = juce::Component::SafePointer<SongPanel> (this)]
    {
        juce::MessageManager::callAsync (
            [safe]
            {
                if (safe != nullptr)
                    safe->exitFullscreen();
            });
    };
    content->onExit = leave;
    content->setStatusText (detailText);

    content->setTheme (theme);
    fullscreen = std::make_unique<FullscreenVisualsWindow> (std::move (content), this, useKioskMode);
    fullscreen->onExit = leave;
    pushArtwork(); // the whole picture on the big screen
}

void SongPanel::exitFullscreen()
{
    if (fullscreen == nullptr)
        return;

    fullscreen.reset(); // hands the visuals back (the content releases the host)
    addAndMakeVisible (visualHost);
    pushArtwork(); // back in the dust cap
    resized();
    syncVisualControls(); // the screen has its own controls for the same two settings
    repaint();
}

//==============================================================================
juce::Rectangle<int> SongPanel::wooferBounds() const
{
    return woofer.expanded (2.0f).getSmallestIntegerContainer();
}

void SongPanel::paintSpeaker (juce::Graphics& g)
{
    const auto shell = cabinet.toFloat();
    const auto w = shell.getWidth();

    // One soft contact shadow, and the feet.
    g.setGradientFill (juce::ColourGradient (juce::Colour (0x2a28231a),
                                             shell.getCentreX(),
                                             shell.getBottom() + 4.0f,
                                             juce::Colour (0x0028231a),
                                             shell.getCentreX() + w * 0.6f,
                                             shell.getBottom() + 4.0f,
                                             true));
    g.fillEllipse (
        juce::Rectangle<float> (w * 1.2f, 20.0f).withCentre ({ shell.getCentreX(), shell.getBottom() + 4.0f }));
    g.setColour (juce::Colour (0xff151312));
    g.fillRoundedRectangle (shell.getX() + w * 0.11f, shell.getBottom() - 2.0f, w * 0.15f, 8.0f, 2.0f);
    g.fillRoundedRectangle (shell.getRight() - w * 0.26f, shell.getBottom() - 2.0f, w * 0.15f, 8.0f, 2.0f);

    // The walnut shell with a light grain.
    const auto corner = w * 0.04f;
    juce::ColourGradient wood (
        walnutDark, shell.getX(), 0.0f, walnutDark.brighter (0.05f), shell.getRight(), 0.0f, false);
    wood.addColour (0.45, walnutLight);
    wood.addColour (0.7, walnutLight.darker (0.12f));
    g.setGradientFill (wood);
    g.fillRoundedRectangle (shell, corner);

    {
        const juce::Graphics::ScopedSaveState state (g);
        juce::Path clip;
        clip.addRoundedRectangle (shell, corner);
        g.reduceClipRegion (clip);
        g.setColour (juce::Colours::black.withAlpha (0.07f));

        for (float x = shell.getX() + 3.0f; x < shell.getRight(); x += 7.0f)
            g.drawLine (x, shell.getY(), x + shell.getHeight() * 0.035f, shell.getBottom(), 1.2f);
    }

    // The front baffle, the tweeter and the badge.
    g.setColour (baffleColour);
    g.fillRoundedRectangle (baffle, corner * 0.5f);

    const auto tw = tweeter;
    g.setGradientFill (juce::ColourGradient (
        juce::Colour (0xff2c2c2e), tw.getCentre(), juce::Colour (0xff141414), tw.getTopLeft(), true));
    g.fillEllipse (tw);
    g.setColour (juce::Colour (0xff0d0d0e));
    g.drawEllipse (tw.reduced (tw.getWidth() * 0.18f), 1.5f);
    g.setGradientFill (juce::ColourGradient (juce::Colour (0xff6a6a6d),
                                             tw.getCentre().translated (-tw.getWidth() * 0.06f, -tw.getWidth() * 0.06f),
                                             juce::Colour (0xff222224),
                                             tw.getCentre().translated (tw.getWidth() * 0.15f, tw.getWidth() * 0.15f),
                                             true));
    g.fillEllipse (tw.reduced (tw.getWidth() * 0.34f));

    g.setColour (juce::Colour (0xff6d665c));
    g.setFont (juce::FontOptions (juce::jmax (8.0f, w * 0.03f), juce::Font::bold).withKerningFactor (0.3f));
    g.drawText ("SNDS",
                juce::Rectangle<float> (baffle.getRight() - w * 0.24f, tw.getCentreY() - 8.0f, w * 0.2f, 16.0f),
                juce::Justification::centredRight);

    // The woofer: basket, rubber surround, then the cone, pushed out by the music.
    const auto centre = woofer.getCentre();
    const auto r = woofer.getWidth() * 0.5f;
    juce::ColourGradient basket (
        juce::Colour (0xff2b2c2f), centre.x, centre.y, juce::Colour (0xff111111), centre.x + r, centre.y, true);
    basket.addColour (0.72, juce::Colour (0xff1c1d20));
    basket.addColour (0.95, juce::Colour (0xff2e2f33));
    g.setGradientFill (basket);
    g.fillEllipse (woofer);

    for (const auto angle : { 0.25f, 0.75f, 1.25f, 1.75f })
    {
        const auto bolt = centre.getPointOnCircumference (r * 0.93f, angle * juce::MathConstants<float>::pi);
        g.setColour (juce::Colour (0xff4a4b50));
        g.fillEllipse (juce::Rectangle<float> (r * 0.07f, r * 0.07f).withCentre (bolt));
    }

    const auto surround = woofer.reduced (r * 0.14f);
    juce::ColourGradient rubber (juce::Colour (0xff0d0d0e),
                                 centre.x,
                                 centre.y,
                                 juce::Colour (0xff1a1a1c),
                                 centre.x + surround.getWidth() * 0.5f,
                                 centre.y,
                                 true);
    rubber.addColour (0.8, juce::Colour (0xff2f3034));
    rubber.addColour (0.88, juce::Colour (0xff3d3e43));
    g.setGradientFill (rubber);
    g.fillEllipse (surround);

    const auto coneRadius = r * 0.66f * (1.0f + 0.035f * excursion);
    const auto capRadius = cap.getWidth() * 0.5f;
    juce::ColourGradient cone (
        theme::coneCentre, centre.x, centre.y, juce::Colour (0xff27282b), centre.x + coneRadius, centre.y, true);
    cone.addColour (juce::jlimit (0.0, 0.95, static_cast<double> (capRadius * 1.25f / coneRadius)), theme::coneCentre);
    g.setGradientFill (cone);
    g.fillEllipse (juce::Rectangle<float> (coneRadius * 2.0f, coneRadius * 2.0f).withCentre (centre));

    g.setColour (juce::Colours::white.withAlpha (0.025f + 0.02f * excursion));

    for (auto ring = capRadius * 1.5f; ring < coneRadius - 3.0f; ring += 6.0f)
        g.drawEllipse (juce::Rectangle<float> (ring * 2.0f, ring * 2.0f).withCentre (centre), 1.0f);

    if (! song) // nothing in the dust cap yet
    {
        g.setColour (juce::Colour (0xff1e1e21));
        g.fillEllipse (cap);
    }
}

void SongPanel::paint (juce::Graphics& g)
{
    if (! cabinet.isEmpty())
        paintSpeaker (g);

    // Only when it needs action: the original is unavailable (Locate Original sits beside this).
    if (! warningArea.isEmpty() && song && song->originalMissing())
    {
        g.setColour (theme::warning);
        g.setFont (juce::FontOptions (12.0f));
        g.drawText ("Original unavailable. " + song->originalNote,
                    warningArea.withTrimmedRight (10),
                    juce::Justification::centredRight,
                    true);
    }
}

void SongPanel::resized()
{
    auto area = getLocalBounds();

    // Only when the original is unavailable: why, with Locate Original beside it, under the controls.
    const bool locating = song.has_value() && song->originalMissing();
    warningArea = {};

    if (locating)
    {
        auto row = area.removeFromBottom (28).withSizeKeepingCentre (juce::jmin (area.getWidth(), 620), 28);
        locateButton.setBounds (row.removeFromRight (170).withSizeKeepingCentre (170, 26));
        warningArea = row;
        area.removeFromBottom (8);
    }

    // One quiet row: the VISUALS key, intensity, and a fullscreen icon.
    auto controls = area.removeFromBottom (controlsHeight)
                        .withSizeKeepingCentre (juce::jmin (area.getWidth(), 420), controlsHeight);
    effectsToggle.setBounds (controls.removeFromLeft (118).withSizeKeepingCentre (118, 36));
    controls.removeFromLeft (14);
    fullscreenButton.setBounds (controls.removeFromRight (34).withSizeKeepingCentre (34, 34));
    controls.removeFromRight (14);
    intensityLabel.setVisible (controls.getWidth() >= 200); // narrow: the slider keeps the room (its tooltip names it)

    if (intensityLabel.isVisible())
        intensityLabel.setBounds (controls.removeFromLeft (80));

    intensitySlider.setBounds (controls.withSizeKeepingCentre (controls.getWidth(), 24));
    area.removeFromBottom (22); // floor between the feet and the controls

    // The cabinet: as large as fits, keeping its shape, standing on the bottom of the area.
    auto height = static_cast<float> (area.getHeight());
    auto width = height * cabinetAspect;

    if (width > static_cast<float> (juce::jmin (area.getWidth(), maxCabinetWidth)))
    {
        width = static_cast<float> (juce::jmin (area.getWidth(), maxCabinetWidth));
        height = width / cabinetAspect;
    }

    cabinet = juce::Rectangle<float> (width, height)
                  .withCentre ({ static_cast<float> (area.getCentreX()), 0.0f })
                  .withBottomY (static_cast<float> (area.getBottom()))
                  .getSmallestIntegerContainer();

    const auto shell = cabinet.toFloat();
    baffle = shell.reduced (shell.getWidth() * 0.047f);
    const auto wooferSize = baffle.getWidth() * 0.92f;
    woofer =
        juce::Rectangle<float> (wooferSize, wooferSize)
            .withCentre ({ baffle.getCentreX(), baffle.getBottom() - baffle.getWidth() * 0.04f - wooferSize * 0.5f });
    const auto tweeterSize = shell.getWidth() * 0.17f;
    tweeter = juce::Rectangle<float> (tweeterSize, tweeterSize)
                  .withCentre ({ baffle.getCentreX(), baffle.getY() + (woofer.getY() - baffle.getY()) * 0.5f });

    const auto capSize = std::floor (wooferSize * capShare * 0.5f) * 2.0f;
    cap = juce::Rectangle<float> (capSize, capSize).withCentre (woofer.getCentre());

    if (fullscreen == nullptr)
        visualHost.setBounds (cap.getSmallestIntegerContainer());
}
} // namespace snds
