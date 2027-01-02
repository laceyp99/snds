#include "ui/TransportBar.h"

#include "ui/ErrorBanner.h"
#include "ui/SongPanel.h"
#include "ui/Theme.h"

namespace snds
{
namespace
{
constexpr int abWidth = 92;
} // namespace

TransportBar::TransportBar()
{
    loopButton.setClickingTogglesState (true);
    loopButton.setTooltip ("Loop: repeat the song");
    abSwitch.setTitle ("A/B: Stem Mix or Original");

    position.setSliderStyle (juce::Slider::LinearHorizontal);
    position.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
    position.setRange (0.0, 1.0, 0.0);
    position.setColour (juce::Slider::trackColourId, theme::ink);
    position.setTitle ("Position");

    timeLabel.setJustificationType (juce::Justification::centredLeft);
    timeLabel.setFont (juce::FontOptions ("Consolas", 13.0f, juce::Font::plain));
    timeLabel.setColour (juce::Label::textColourId, theme::inkMuted);
    originalNote.setJustificationType (juce::Justification::centredRight);
    originalNote.setFont (juce::FontOptions (12.0f));
    stateLabel.setJustificationType (juce::Justification::centredLeft);
    stateLabel.setFont (juce::FontOptions (12.0f));

    for (auto* component : std::initializer_list<juce::Component*> { &playButton,
                                                                     &stopButton,
                                                                     &position,
                                                                     &timeLabel,
                                                                     &loopButton,
                                                                     &abSwitch,
                                                                     &originalNote,
                                                                     &stateLabel,
                                                                     &fix,
                                                                     &moreInfo })
        addAndMakeVisible (component);

    fix.setVisible (false);
    moreInfo.setVisible (false);
    moreInfo.setTitle ("Problem details");
    fix.onClick = [this]
    {
        if (report && onRecovery && ! report->actions.empty())
            onRecovery (report->actions.front().kind);
    };
    moreInfo.onClick = [this]
    {
        if (report)
            showErrorDetails (*report, this);
    };

    playButton.onClick = [this]
    {
        if (controller != nullptr)
            controller->togglePlay();
    };
    stopButton.onClick = [this]
    {
        if (controller != nullptr)
            controller->stop();
    };
    loopButton.onClick = [this]
    {
        if (controller != nullptr && ! updatingFromView)
            controller->setLooping (loopButton.getToggleState());
    };
    abSwitch.onChoose = [this] (bool original)
    {
        if (controller != nullptr && ! updatingFromView)
            controller->setOriginalSelected (original);

        refresh(); // the switch shows what the player chose, not just what was pressed
    };

    position.onDragStart = [this] { dragging = true; };
    position.onDragEnd = [this]
    {
        dragging = false;
        commitSeek();
    };
    position.onValueChange = [this]
    {
        if (updatingFromView)
            return;

        // A drag only previews the time; a click or key press seeks at once.
        if (! dragging)
            commitSeek();
        else
            refresh();
    };

    refresh();
    startTimerHz (20);
}

TransportBar::~TransportBar()
{
    stopTimer();
}

void TransportBar::setController (PlaybackController* newController)
{
    controller = newController;
    refresh();
}

void TransportBar::commitSeek()
{
    if (controller != nullptr)
        controller->seekToFraction (position.getValue());
}

void TransportBar::timerCallback()
{
    refresh();
}

juce::String TransportBar::describeOriginal (const OriginalAvailability& availability, bool stemsStandIn)
{
    switch (availability.kind)
    {
        case OriginalAvailability::Kind::none:
            return {};
        case OriginalAvailability::Kind::available:
            return stemsStandIn ? "Original still loading. Playing the stems." : "";
        case OriginalAvailability::Kind::checking:
            return "Checking the original...";
        case OriginalAvailability::Kind::missing:
            return "Original unavailable. Locate it to compare.";
        case OriginalAvailability::Kind::unusable:
            return "Original off: " + availability.reason;
        case OriginalAvailability::Kind::misaligned:
            return "Original off: the stems may be damaged. Verify them in Song cache."; // the reason is logged
    }

    return {};
}

juce::String TransportBar::describeState (const PlaybackView& view)
{
    switch (view.state)
    {
        case PlaybackState::unloaded:
            return "No song loaded.";
        case PlaybackState::preparing:
            return view.message.isNotEmpty() ? view.message : juce::String ("Preparing audio...");
        case PlaybackState::failed:
            return "Cannot play: " + view.message;
        default:
            break;
    }

    if (! view.deviceUsable())
        return "Audio device unavailable: "
             + (view.device.message.isNotEmpty() ? view.device.message : juce::String ("no output device is running."))
             + " Your position is kept.";

    const auto onFallback =
        view.device.state == audio::DeviceStatus::State::fallback
            ? " on " + view.device.deviceName + " (" + view.device.preferredDeviceName + " is not available)"
            : juce::String();

    if (view.state == PlaybackState::playing)
    {
        auto text = view.buffering ? juce::String ("Buffering...") : "Playing" + onFallback;

        if (view.underruns > 0)
            text << " - " << view.underruns << (view.underruns == 1 ? " dropout" : " dropouts");

        return text;
    }

    return (view.state == PlaybackState::paused ? juce::String ("Paused") : juce::String ("Ready")) + onFallback;
}

void TransportBar::refresh()
{
    PlaybackView view;

    if (controller != nullptr)
        view = controller->view();

    const juce::ScopedValueSetter<bool> guard (updatingFromView, true);

    const auto playing = view.state == PlaybackState::playing;
    playButton.setButtonText (playing ? "Pause" : "Play");
    playButton.setGlyph (playing ? GlyphButton::Glyph::pause : GlyphButton::Glyph::play);
    playButton.setEnabled (view.canPlay());
    stopButton.setEnabled (view.canSeek());
    position.setEnabled (view.canSeek());
    loopButton.setEnabled (view.canSeek());
    loopButton.setToggleState (view.looping, juce::dontSendNotification);

    if (! dragging)
        position.setValue (view.fraction, juce::dontSendNotification);

    const auto shownSeconds = dragging ? position.getValue() * view.durationSeconds : view.positionSeconds;
    timeLabel.setText (view.hasSong() ? formatDuration (shownSeconds) + " / " + formatDuration (view.durationSeconds)
                                      : juce::String ("0:00 / 0:00"),
                       juce::dontSendNotification);

    const bool abEnabled = view.original.isAvailable() && view.canSeek();
    abSwitch.setEnabled (abEnabled);
    abSwitch.setOriginal (view.originalSelected);

    const auto note = describeOriginal (view.original, view.stemsStandIn);

    if (originalNote.getText() != note)
        originalNote.setText (note, juce::dontSendNotification);

    originalNote.setColour (juce::Label::textColourId, theme::warning);

    // A problem (song cannot be played, device lost) is shown from the shared report, with its first
    // action as a button and the rest behind Details; otherwise the plain state.
    report = reportFromPlayback (view);
    const bool problem = report.has_value() && report->severity != Severity::info;
    const auto text = report
                        ? (report->guidance.isNotEmpty() ? report->message + " " + report->guidance : report->message)
                        : describeState (view);
    fix.setVisible (report.has_value() && ! report->actions.empty());
    moreInfo.setVisible (report.has_value() && report->hasDetails());

    // The plain states (Ready, Playing, Paused) need no words: the play button and the greyed-out
    // controls say it. The line under the slider shows only what needs attention: a problem, a
    // fallback output device, dropouts, buffering.
    const bool playingNote = view.state == PlaybackState::playing && (view.buffering || view.underruns > 0);
    stateLabel.setVisible (report.has_value() || playingNote
                           || view.device.state == audio::DeviceStatus::State::fallback);
    timeLabel.setAlpha (view.hasSong() ? 1.0f : 0.45f);

    if (report && ! report->actions.empty() && fix.getButtonText() != report->actions.front().label)
        fix.setButtonText (report->actions.front().label);

    resized();

    if (text != stateLabel.getText())
        stateLabel.setText (text, juce::dontSendNotification);

    stateLabel.setColour (juce::Label::textColourId, problem ? theme::warning : theme::inkMuted);
}

void TransportBar::resized()
{
    auto area = getLocalBounds();

    abSwitch.setBounds (area.removeFromRight (abWidth).withSizeKeepingCentre (abWidth, 36));
    area.removeFromRight (16);

    playButton.setBounds (area.removeFromLeft (44).withSizeKeepingCentre (44, 44));
    area.removeFromLeft (8);
    stopButton.setBounds (area.removeFromLeft (34).withSizeKeepingCentre (34, 34));
    area.removeFromLeft (6);
    loopButton.setBounds (area.removeFromLeft (34).withSizeKeepingCentre (34, 34));
    area.removeFromLeft (14);

    // The time and the slider sit on the buttons' centre line; any status goes just below them.
    const auto centreY = area.getCentreY();
    auto row = area.withHeight (24).withCentre ({ area.getCentreX(), centreY });
    timeLabel.setBounds (row.removeFromLeft (100));
    position.setBounds (row);

    // Under the time and the slider; the buttons are only as wide as their words, so the message keeps the room.
    auto stateRow = area.withTop (centreY + 12).withHeight (20);
    const auto fitted = [] (juce::TextButton& button)
    { return juce::jlimit (60, 170, button.getBestWidthForHeight (20)); };

    if (moreInfo.isVisible())
        moreInfo.setBounds (stateRow.removeFromRight (fitted (moreInfo)).reduced (0, 1));

    if (fix.isVisible())
    {
        stateRow.removeFromRight (6);
        fix.setBounds (stateRow.removeFromRight (fitted (fix)).reduced (0, 1));
    }

    stateRow.removeFromRight (8);

    const auto noteWidth = originalNote.getText().isEmpty() ? 0 : stateRow.getWidth() / 2;
    originalNote.setBounds (stateRow.removeFromRight (noteWidth));
    stateLabel.setBounds (stateRow);
}
} // namespace snds
