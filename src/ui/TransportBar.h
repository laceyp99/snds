#pragma once

#include "app/ErrorReport.h"
#include "app/PlaybackController.h"
#include "ui/Keys.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace snds
{
/** Play/pause, stop, loop (round icons), the time, the seek slider, and the A | B switch (Stem Mix
    or Original), all on one centre line. Controls that cannot act (no song, no device) are greyed out. A short line
    under the slider appears only when something needs attention: a problem (with its fix), a
    fallback output device, dropouts, buffering, or why the Original is unavailable. It displays
   PlaybackController::view() (polled at 20 Hz, because the position moves continuously) and forwards user actions; it
   holds no playback logic.
*/
class TransportBar final : public juce::Component, private juce::Timer
{
public:
    TransportBar();
    ~TransportBar() override;

    /** The controller to show and drive; null shows an idle, disabled bar. */
    void setController (PlaybackController* controller);

    /** A recovery action of the current problem (device lost, song cannot be played) was pressed. */
    std::function<void (RecoveryKind)> onRecovery;

    /** The problem being shown, if any (also used by tests). */
    const std::optional<ErrorReport>& getReport() const noexcept { return report; }
    juce::Button& fixButton() noexcept { return fix; }

    /** Re-reads the controller now (it is also polled). */
    void refresh();

    void resized() override;

    static constexpr int preferredHeight = 68;

    /** The one-line state text for a view, also used by tests. */
    static juce::String describeState (const PlaybackView& view);

    /** Why Original/Stem Mix is unavailable, or that the stems sound in place of a chosen original that is
        still loading. Otherwise empty. */
    static juce::String describeOriginal (const OriginalAvailability& availability, bool stemsStandIn = false);

private:
    void timerCallback() override;
    void commitSeek();

    PlaybackController* controller = nullptr;
    GlyphButton playButton { "Play", GlyphButton::Glyph::play, true };
    GlyphButton stopButton { "Stop", GlyphButton::Glyph::stop, false };
    GlyphButton loopButton { "Loop", GlyphButton::Glyph::loop, false };
    ABSwitch abSwitch;
    juce::Slider position;
    juce::Label timeLabel, originalNote, stateLabel;
    bool updatingFromView = false;
    bool dragging = false;
    std::optional<ErrorReport> report;
    KeyButton fix, moreInfo { "Details..." };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TransportBar)
};
} // namespace snds
