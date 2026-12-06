#include "ui/MixPanel.h"

#include "ui/Theme.h"

namespace snds
{
MixDrawer::MixDrawer (const juce::String& headingText, const juce::String& closeTitle)
    : heading (headingText)
{
    close.setTitle (closeTitle);
    close.setTooltip ("Close (Esc)");
    close.onClick = [this]
    {
        if (onClose)
            onClose();
    };
    addAndMakeVisible (close);
}

juce::Rectangle<int> MixDrawer::getContentArea() const noexcept
{
    return getPlateArea().reduced (20, 12).withTrimmedRight (30); // the corner keeps Close
}

void MixDrawer::paint (juce::Graphics& g)
{
    const auto plate = getPlateArea();
    juce::DropShadow (juce::Colour (0x3028231a), shadow, { 0, 4 }).drawForRectangle (g, plate);
    theme::paintPlate (g, plate.toFloat());

    if (heading.isNotEmpty())
    {
        g.setColour (theme::ink);
        g.setFont (juce::FontOptions (11.0f, juce::Font::bold).withKerningFactor (0.2f));
        g.drawText (heading, getContentArea().removeFromTop (24), juce::Justification::centredLeft);
    }
}

void MixDrawer::resized()
{
    const auto plate = getPlateArea();
    close.setBounds (plate.getRight() - 36, plate.getY() + 8, 28, 28);
}

//==============================================================================
MixPanel::MixPanel (MixService& mix)
    : mixService (mix),
      masterSection (mix.parameters()),
      tempoSection (mix.parameters()),
      stemSection (mix.parameters())
{
    setName ("Mix");
    setInterceptsMouseClicks (false, true); // the speaker sits behind the free middle

    for (size_t i = 0; i < cards.size(); ++i)
    {
        const auto stem = static_cast<dsp::Stem> (i);
        cards[i] = std::make_unique<StemCard> (mix.parameters(), stem);
        cards[i]->onMore = [this, stem]
        { showStemControls (shownStem == stem ? std::nullopt : std::optional<dsp::Stem> (stem)); };
        addAndMakeVisible (*cards[i]);
    }

    noteLabel.setFont (juce::FontOptions (12.0f));
    noteLabel.setJustificationType (juce::Justification::centredRight);
    noteLabel.setMinimumHorizontalScale (0.8f);

    resetMixButton.setTitle ("Reset mix");
    resetMixButton.setTooltip ("Put every stem, effect and master control back to its default");
    resetMixButton.onClick = [this] { requestResetMix(); };

    for (auto* component :
         std::initializer_list<juce::Component*> { &masterSection, &tempoSection, &noteLabel, &resetMixButton })
        fxDrawer.addAndMakeVisible (component);

    stemDrawer.addAndMakeVisible (stemSection);
    stemSection.onStemChosen = [this] (dsp::Stem stem) { showStemControls (stem); };

    fxDrawer.onClose = [this] { setFxOpen (false); };
    stemDrawer.onClose = [this] { showStemControls (std::nullopt); };

    // Over the cards: the panels lie on top of the plates.
    addChildComponent (fxDrawer);
    addChildComponent (stemDrawer);

    // Tab order: the four cards, then the open panel: the master, tempo and effects, Reset mix and
    // Close; or the stem's knobs, the stem tabs and Close.
    for (size_t i = 0; i < cards.size(); ++i)
        cards[i]->setExplicitFocusOrder (static_cast<int> (i) + 1);

    fxDrawer.setExplicitFocusOrder (5);
    stemDrawer.setExplicitFocusOrder (6);
    masterSection.setExplicitFocusOrder (1);
    tempoSection.setExplicitFocusOrder (2);
    resetMixButton.setExplicitFocusOrder (3);
    fxDrawer.closeButton().setExplicitFocusOrder (4);
    stemSection.setExplicitFocusOrder (1);
    stemDrawer.closeButton().setExplicitFocusOrder (2);

    tempoSection.onTempoChosen = [this] (double bpm, const juce::String& mode) { applyTempo (bpm, mode); };
    tempoSection.onTempoCleared = [this]
    {
        if (onTempoCleared)
            onTempoCleared();
    };

    refresh();
    startTimerHz (30);
}

MixPanel::~MixPanel()
{
    stopTimer();
}

int MixPanel::getPreferredHeight() const noexcept
{
    return StemCard::minimumHeight + 2 * platePad;
}

void MixPanel::setFxOpen (bool shouldBeOpen)
{
    if (fxOpen == shouldBeOpen)
        return;

    fxOpen = shouldBeOpen;

    if (fxOpen)
        shownStem.reset();

    panelsChanged();
}

void MixPanel::showStemControls (std::optional<dsp::Stem> stem)
{
    if (shownStem == stem)
        return;

    shownStem = stem;

    if (shownStem)
    {
        fxOpen = false;
        stemSection.showStem (*shownStem);
    }

    panelsChanged();
}

bool MixPanel::closePanels()
{
    if (! fxOpen && ! shownStem)
        return false;

    fxOpen = false;
    shownStem.reset();
    panelsChanged();
    return true;
}

void MixPanel::panelsChanged()
{
    fxDrawer.setVisible (fxOpen);
    stemDrawer.setVisible (shownStem.has_value());

    for (auto& card : cards)
        card->setMoreShown (shownStem == card->getStem());

    resized();

    if (onLayoutChanged)
        onLayoutChanged();
}

juce::Rectangle<int> MixPanel::getOverlayBounds() const
{
    if (fxDrawer.isVisible())
        return fxDrawer.getPlateArea() + fxDrawer.getPosition();

    if (stemDrawer.isVisible())
        return stemDrawer.getPlateArea() + stemDrawer.getPosition();

    return {};
}

juce::String MixPanel::describeNote (const PlaybackView& view)
{
    if (view.hasSong() && ! view.deviceUsable())
        return "No audio output. Mix changes apply when the device is back.";

    if (view.hasSong() && view.originalSelected)
        return "Original is playing and bypasses mix controls. Output protection remains active.";

    return "These controls shape Stem Mix. Original bypasses them; both modes use output protection.";
}

void MixPanel::setSong (const std::optional<OpenSong>& newSong)
{
    song = newSong;
    haveSong = song.has_value();

    TempoFxSection::TempoInfo info;

    if (song)
    {
        info.detected = song->song().bpm.value;
        info.overridden = song->song().bpm.userOverride.has_value();
    }

    tempoSection.setTempoInfo (info);
    refresh();
}

double MixPanel::getResetTempo() const
{
    return song ? song->song().effectiveBpm() : static_cast<double> (dsp::tempoDefaultBpm);
}

juce::String MixPanel::describeReset (double bpm, const TempoFxSection::TempoInfo& info)
{
    const auto source = info.overridden ? juce::String ("the tempo you set")
                      : info.detected   ? juce::String ("the detected tempo")
                                        : juce::String ("the default tempo");
    auto bpmText = juce::String (bpm, 1).trimCharactersAtEnd ("0").trimCharactersAtEnd (".");
    return "Every stem, effect and master control goes back to its default, and the tempo goes back to " + bpmText
         + " BPM (" + source + "). This cannot be undone.";
}

void MixPanel::resetMix()
{
    mixService.resetMix (getResetTempo());
    refresh(); // the store changed: bring every control back from it
}

void MixPanel::requestResetMix()
{
    TempoFxSection::TempoInfo info;

    if (song)
    {
        info.detected = song->song().bpm.value;
        info.overridden = song->song().bpm.userOverride.has_value();
    }

    const auto question = describeReset (getResetTempo(), info);
    auto proceed = [safe = juce::Component::SafePointer<MixPanel> (this)]
    {
        if (safe != nullptr)
            safe->resetMix();
    };

    if (confirmReset)
    {
        confirmReset (question, std::move (proceed));
        return;
    }

    juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon,
                                        "Reset the mix?",
                                        question,
                                        "Reset",
                                        "Cancel",
                                        this,
                                        juce::ModalCallbackFunction::create (
                                            [proceed] (int result)
                                            {
                                                if (result == 1)
                                                    proceed();
                                            }));
}

void MixPanel::applyTempo (double bpm, const juce::String& mode)
{
    mixService.parameters().set (dsp::GlobalControl::tempoBpm, static_cast<float> (bpm));
    tempoSection.syncFromStore();

    if (onTempoChosen)
        onTempoChosen (bpm, mode);
}

void MixPanel::refresh()
{
    PlaybackView view;

    if (playback != nullptr)
        view = playback->view();

    // Without a player to ask, a loaded song is one that has a processor.
    const bool songLoaded = playback != nullptr ? view.hasSong() : mixService.processor() != nullptr;

    if (songLoaded != isEnabled())
        setEnabled (songLoaded);

    // Controls follow the store (a reset, a new song), not the other way round.
    const auto version = mixService.parameters().version();

    if (version != lastVersion)
    {
        lastVersion = version;

        for (auto& card : cards)
            card->syncFromStore();

        masterSection.syncFromStore();
        tempoSection.syncFromStore();
        stemSection.syncFromStore();
    }

    dsp::MeterSnapshot snapshot;

    if (songLoaded && mixService.processor() != nullptr)
    {
        if (mixService.readMeters (snapshot))
        {
            for (size_t i = 0; i < cards.size(); ++i)
                cards[i]->setLevels (snapshot.stems[i]);

            masterSection.update (snapshot, juce::Time::getMillisecondCounterHiRes());
        } // a collided read keeps the last values
    }
    else
    {
        for (auto& card : cards)
            card->clearLevels();

        masterSection.clearLevels();
    }

    if (masterSection.isLimiterLit() != limiterWasLit)
    {
        limiterWasLit = masterSection.isLimiterLit();

        if (onLimiterChanged)
            onLimiterChanged();
    }

    // While the Original plays, or nothing can be heard, the mix is not what you hear: the stem plates
    // and the controls in the floating panels fade. They stay usable, for when the mix is heard again.
    const auto dimmed = view.hasSong() && (view.originalSelected || ! view.deviceUsable());

    for (auto* component : std::initializer_list<juce::Component*> { cards[0].get(),
                                                                     cards[1].get(),
                                                                     cards[2].get(),
                                                                     cards[3].get(),
                                                                     &masterSection,
                                                                     &tempoSection,
                                                                     &stemSection })
        component->setAlpha (dimmed ? 0.5f : 1.0f);

    const auto note = describeNote (view);

    if (noteLabel.getText() != note)
        noteLabel.setText (note, juce::dontSendNotification);

    noteLabel.setColour (juce::Label::textColourId, dimmed ? theme::warning : theme::inkMuted);
}

void MixPanel::paint (juce::Graphics& g)
{
    theme::paintPlate (g, leftPlate.toFloat());
    theme::paintPlate (g, rightPlate.toFloat());
}

void MixPanel::resized()
{
    auto area = getLocalBounds();

    const auto plateWidth = 2 * platePad + 2 * StemCard::width + cardGap;
    leftPlate = area.removeFromLeft (plateWidth);
    rightPlate = area.removeFromRight (plateWidth);
    centreArea = area.reduced (gap, 0);

    const auto placePair = [this] (juce::Rectangle<int> plate, size_t first, size_t second)
    {
        auto inner = plate.reduced (platePad);
        cards[first]->setBounds (inner.removeFromLeft (StemCard::width));
        inner.removeFromLeft (cardGap);
        cards[second]->setBounds (inner.removeFromLeft (StemCard::width));
    };

    placePair (leftPlate, 0, 1);
    placePair (rightPlate, 2, 3);

    // The floating panels: across the bottom, over the plates, with room for their shadow.
    const auto panelHeight = juce::jmin (drawerHeight, getHeight() - 2 * MixDrawer::shadow);
    const auto panel =
        getLocalBounds().removeFromBottom (panelHeight + MixDrawer::shadow * 2).translated (0, MixDrawer::shadow - 2);
    fxDrawer.setBounds (panel);
    stemDrawer.setBounds (panel);

    // The effects: the master column runs the full height (its limiter lamp sits level with the
    // header), so its knob comes out the same size as the effect knobs.
    auto inner = fxDrawer.getContentArea();
    masterSection.setBounds (inner.removeFromRight (masterWidth));
    inner.removeFromRight (12);

    auto header = inner.removeFromTop (24);
    resetMixButton.setBounds (header.removeFromRight (100));
    header.removeFromRight (12);
    noteLabel.setBounds (header.withTrimmedLeft (140));
    inner.removeFromTop (8);
    tempoSection.setBounds (inner);

    stemSection.setBounds (stemDrawer.getContentArea());
}
} // namespace snds
