#pragma once

#include "app/MixService.h"
#include "app/PlaybackController.h"
#include "app/SongSession.h"
#include "ui/Keys.h"
#include "ui/MasterSection.h"
#include "ui/StemCard.h"
#include "ui/StemFxSection.h"
#include "ui/TempoFxSection.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>

namespace snds
{
/** A plate that floats over the bottom of the mix, just above the bottom bar: the shared effects,
    or one stem's controls. It lies over the stem plates and the speaker (nothing moves when it
    opens), with a soft shadow and a Close button in its corner. The owner lays the content out
    inside getContentArea(). */
class MixDrawer final : public juce::Component
{
public:
    /** `heading` is painted at the top left of the content (empty: none). */
    MixDrawer (const juce::String& heading, const juce::String& closeTitle);

    std::function<void()> onClose;
    juce::Button& closeButton() noexcept { return close; }

    /** The plate, without the shadow around it. */
    juce::Rectangle<int> getPlateArea() const noexcept { return getLocalBounds().reduced (shadow); }
    juce::Rectangle<int> getContentArea() const noexcept;

    void paint (juce::Graphics&) override;
    void resized() override;

    static constexpr int shadow = 14;

private:
    const juce::String heading;
    GlyphButton close { "Close", GlyphButton::Glyph::close, false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MixDrawer)
};

/** The interactive mix, laid out around the player's speaker: Drums and Bass on a plate at the
    left, Other and Vocals on a plate at the right. The middle is left free for the speaker;
    getCentreArea() says where it is, and clicks there pass through to whatever is behind.

    Two floating panels (MixDrawer) open over the bottom of it, one at a time: the shared effects
    (reverb, delay, tempo, master and Reset mix, opened by the FX key) and a stem's own controls
    (pan, cuts and sends, opened by that stem's More). They lie over the plates instead of pushing
    them, so the faders never shrink. getOverlayBounds() says what is covered.

    It reads and writes the app's ParameterStore, polls the meters at 30 Hz (keeping the last values
    when a read collides with a write), and pulls its controls back from the store whenever the store
    changes (a reset). Mix state is never saved.

    The controls are for Stem Mix. While Original plays, or there is no working audio output, the stem
    plates and the controls in the floating panels fade (they still work), and the effects panel's
    note says why.
*/
class MixPanel final : public juce::Component, private juce::Timer
{
public:
    explicit MixPanel (MixService& mix);
    ~MixPanel() override;

    /** The player, for "is a song loaded" and "is Original playing". */
    void setController (PlaybackController* controller) { playback = controller; }

    /** The open song (its tempo information), or nullopt. */
    void setSong (const std::optional<OpenSong>& song);

    /** Called after the user's tempo choice was applied to the mix: store it for the song. */
    std::function<void (double bpm, const juce::String& mode)> onTempoChosen;

    /** The user asked to go back to the detected tempo. */
    std::function<void()> onTempoCleared;

    /** Fires when a floating panel opens or closes: the owner learns what is covered now. */
    std::function<void()> onLayoutChanged;

    /** The shared-effects panel. Closed by default; opening it closes the stem panel. */
    void setFxOpen (bool shouldBeOpen);
    bool isFxOpen() const noexcept { return fxOpen; }

    /** One stem's panel (pan, cuts, sends), or nullopt to close it. Opening it closes the effects panel. */
    void showStemControls (std::optional<dsp::Stem> stem);
    std::optional<dsp::Stem> getShownStem() const noexcept { return shownStem; }

    /** Closes whichever panel is open (Escape). Returns whether one was. */
    bool closePanels();

    /** The plate of the open floating panel, in this component's coordinates; empty when none is open. */
    juce::Rectangle<int> getOverlayBounds() const;

    /** Fires when the master limiter lights up or goes idle (the FX key shows it). */
    std::function<void()> onLimiterChanged;

    /** Where the speaker goes, in this component's coordinates. */
    juce::Rectangle<int> getCentreArea() const noexcept { return centreArea; }

    /** Asks the user to confirm, then resets the whole mix (see resetMix). */
    void requestResetMix();

    /** Every control to its default and the tempo to the open song's effective tempo (the
        user's setting, else the detected one, else 120 BPM). The song's stored tempo setting is
        kept. No confirmation: that is requestResetMix. */
    void resetMix();

    /** For tests and other front ends: replaces the confirmation dialog. It receives the question
        and runs `proceed` if the user agrees. */
    std::function<void (const juce::String& question, std::function<void()> proceed)> confirmReset;

    /** The tempo a reset goes back to for the open song. */
    double getResetTempo() const;

    /** The confirmation question for a reset to `bpm` (also used by tests). */
    static juce::String describeReset (double bpm, const TempoFxSection::TempoInfo& info);

    juce::Button& resetButton() noexcept { return resetMixButton; }

    /** A height that fits the plates (the floating panels fit inside it). */
    int getPreferredHeight() const noexcept;

    /** Reads meters and store once, as the timer does (tests call it directly). */
    void refresh();

    std::array<std::unique_ptr<StemCard>, 4>& stemCards() noexcept { return cards; }
    MasterSection& master() noexcept { return masterSection; }
    TempoFxSection& tempoFx() noexcept { return tempoSection; }
    StemFxSection& stemControls() noexcept { return stemSection; }
    MixDrawer& fxPanel() noexcept { return fxDrawer; }
    MixDrawer& stemPanel() noexcept { return stemDrawer; }

    /** The note under the panel title for a player view (also used by tests). */
    static juce::String describeNote (const PlaybackView& view);

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override { refresh(); }
    void applyTempo (double bpm, const juce::String& mode);

    MixService& mixService;
    PlaybackController* playback = nullptr;

    std::array<std::unique_ptr<StemCard>, 4> cards;
    MasterSection masterSection;
    TempoFxSection tempoSection;
    juce::Label noteLabel;
    KeyButton resetMixButton { "Reset mix" };
    StemFxSection stemSection;
    MixDrawer fxDrawer { "SHARED EFFECTS", "Close shared effects" };
    MixDrawer stemDrawer { {}, "Close stem controls" };

    std::uint32_t lastVersion = 0;
    bool haveSong = false;
    std::optional<OpenSong> song;

    void panelsChanged();

    bool fxOpen = false;
    std::optional<dsp::Stem> shownStem;
    bool limiterWasLit = false;
    juce::Rectangle<int> leftPlate, rightPlate, centreArea;

    static constexpr int platePad = 14;
    static constexpr int cardGap = 12;
    static constexpr int gap = 16;
    static constexpr int drawerHeight = 208;
    static constexpr int masterWidth = 132;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MixPanel)
};
} // namespace snds
