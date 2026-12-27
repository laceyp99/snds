#include "ui/SongCard.h"

#include "app/DiskLimit.h"
#include "app/RevealFile.h"
#include "ui/SongPanel.h"
#include "ui/TempoFxSection.h"
#include "ui/Theme.h"

namespace snds
{
namespace
{
constexpr int cardWidth = 380;
constexpr int nameWidth = 84;
constexpr int rowGap = 9;
constexpr int linkHeight = 18;
constexpr int checkGraceMs = 20; // about a frame: a normal disk answers before the card shows
constexpr int maxChecks = 4;     // at once per disk, however often a card is opened while a server hangs
constexpr int retryMs = 250;     // while its disk has that many checks waiting already

juce::Font nameFont()
{
    return juce::Font (juce::FontOptions (10.0f, juce::Font::bold).withKerningFactor (0.14f));
}

juce::Font valueFont()
{
    return juce::Font (juce::FontOptions (12.5f));
}

juce::String sampleRateText (int rate)
{
    return juce::String (static_cast<double> (rate) / 1000.0, 1).trimCharactersAtEnd ("0").trimCharactersAtEnd (".")
         + " kHz";
}
} // namespace

SongCard::SongCard (const OpenSong& song,
                    const juce::String& visualsDetail,
                    std::function<bool (const juce::File&)> existsToUse)
    : original (song.originalFile),
      originalAvailable (song.originalAvailable),
      exists (std::move (existsToUse))
{
    const auto& metadata = song.song();
    const auto dot = juce::String::fromUTF8 (" \xc2\xb7 ");

    rows.push_back (
        { "LENGTH",
          formatDuration (metadata.source.durationSeconds) + dot + sampleRateText (metadata.source.sampleRate) + " "
              + (metadata.source.channels == 1 ? "mono" : "stereo") + dot + metadata.source.container.toUpperCase() });

    TempoFxSection::TempoInfo tempo;
    tempo.detected = metadata.bpm.value;
    tempo.overridden = metadata.bpm.userOverride.has_value();
    const auto bpm = metadata.effectiveBpm();
    const auto source = TempoFxSection::describeTempo (tempo, bpm);
    rows.push_back ({ "TEMPO",
                      song.bpmIsDefault() ? source
                                          : juce::String (bpm, 1).trimCharactersAtEnd ("0").trimCharactersAtEnd (".")
                                                + " BPM" + dot + source.toLowerCase() });

    rows.push_back ({ "STEMS", "Prepared on the " + juce::String (metadata.worker.device == "cuda" ? "GPU" : "CPU") });

    if (originalAvailable)
        rows.push_back ({ "ORIGINAL", original.getFullPathName() });
    else if (song.originalPending)
        rows.push_back ({ "ORIGINAL", "Looking for " + metadata.source.fileName + "..." });
    else
        rows.push_back ({ "ORIGINAL", "Unavailable. " + song.originalNote, true });

    rows.push_back ({ "VISUALS", visualsDetail.fromFirstOccurrenceOf ("Visuals: ", false, false).trim() });

    if (originalAvailable)
    {
        action.setButtonText ("Show in folder");
        checkOriginal();
        action.onClick = [this] { revealWithoutWaiting (original); };
    }
    else
    {
        action.setButtonText ("Locate Original...");
        action.onClick = [this]
        {
            if (onLocateOriginal)
                onLocateOriginal();
        };
    }

    addAndMakeVisible (action);

    // The card takes the keyboard focus when it opens, so the link shows no focus ring until Tab.
    setWantsKeyboardFocus (true);

    // Lay the values out once: each wraps in the value column, and the card is as tall as the text.
    const auto valueWidth = static_cast<float> (cardWidth - nameWidth);
    auto y = 0;

    for (const auto& row : rows)
    {
        juce::AttributedString text (row.value);
        text.setFont (valueFont());
        text.setColour (row.warning ? theme::warning : theme::ink);
        // A path has few spaces: it breaks anywhere. Sentences break between words.
        const auto isPath = row.name == "ORIGINAL" && originalAvailable;
        text.setWordWrap (isPath ? juce::AttributedString::byChar : juce::AttributedString::byWord);
        text.setLineSpacing (2.0f);

        Laid entry;
        entry.text.createLayout (text, valueWidth);
        entry.y = y;
        y += juce::roundToInt (entry.text.getHeight());

        if (row.name == "ORIGINAL")
        {
            y += 3;
            actionY = y;
            y += linkHeight;
        }

        laid.push_back (std::move (entry));
        y += rowGap;
    }

    setSize (cardWidth, y - rowGap + 4);
}

void SongCard::checkOriginal()
{
    // Checks of closed cards run on until their disk gives up, and keep their place until then.
    static const DiskLimit limit (maxChecks);
    const auto place = limit.enter (original);
    action.setEnabled (false);

    if (place == nullptr)
        return startTimer (retryMs);

    stopTimer();
    originalCheck = std::make_unique<AbandonableTask<bool>> (
        messageThreadDispatcher(),
        [exists = exists, file = original, place] { return exists (file); },
        [this] (bool found) { action.setEnabled (found); });
    action.setEnabled (originalCheck->waitBriefly (checkGraceMs).value_or (false));
}

void SongCard::paint (juce::Graphics& g)
{
    for (size_t i = 0; i < rows.size(); ++i)
    {
        const auto& text = laid[i].text;
        const auto top = static_cast<float> (laid[i].y);

        // The name sits on the value's first baseline.
        const auto baseline = top + (text.getNumLines() > 0 ? text.getLine (0).ascent : valueFont().getAscent());
        g.setColour (theme::inkMuted);
        g.setFont (nameFont());
        g.drawSingleLineText (rows[i].name, 0, juce::roundToInt (baseline));

        text.draw (g, { static_cast<float> (nameWidth), top, text.getWidth(), text.getHeight() });
    }
}

void SongCard::resized()
{
    action.setBounds (nameWidth - 5, actionY, action.getIdealWidth(), linkHeight); // its text lines up with the values
}
} // namespace snds
