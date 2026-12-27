#pragma once

#include "app/AsyncTask.h"
#include "app/SongSession.h"
#include "ui/Keys.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <vector>

namespace snds
{
/** The open song's details, opened from the (i) beside its name in the top bar: length and format,
    tempo and where it came from, the device the stems were prepared on, the original (or why it is
    unavailable), and how the visuals are drawn. Reference only, so it stays off the player.

    A two-column grid: small capital names on the left, values on the right, each pair on one
    baseline. Long values wrap and the card is exactly as tall as its text. The one action sits as a
    link under the original: Show in folder, or Locate Original when the file is missing. */
class SongCard final : public juce::Component, private juce::Timer
{
public:
    /** `exists` looks for the original on a background thread: its share may have gone since the song opened. */
    SongCard (
        const OpenSong& song,
        const juce::String& visualsDetail,
        std::function<bool (const juce::File&)> exists = [] (const juce::File& file) { return file.existsAsFile(); });

    /** Locate Original was pressed (the original is unavailable). */
    std::function<void()> onLocateOriginal;

    struct Row
    {
        juce::String name, value;
        bool warning = false;
    };

    const std::vector<Row>& getRows() const noexcept { return rows; }
    juce::Button& actionButton() noexcept { return action; }

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void checkOriginal();
    void timerCallback() override { checkOriginal(); } // its disk had too many checks waiting

    struct Laid
    {
        juce::TextLayout text;
        int y = 0;
    };

    std::vector<Row> rows;
    std::vector<Laid> laid;
    juce::File original;
    bool originalAvailable = false;
    const std::function<bool (const juce::File&)> exists;
    LinkButton action { {} };
    std::unique_ptr<AbandonableTask<bool>> originalCheck;
    int actionY = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SongCard)
};
} // namespace snds
