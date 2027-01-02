#pragma once

#include "app/RecentSongs.h"

#include <juce_core/juce_core.h>

#include <memory>
#include <thread>

namespace snds
{
/** App settings stored as JSON in settings.json.

    Loading never fails: a missing, unreadable, invalid, foreign, or newer file means defaults.
    A file that exists but is not usable is backed up once (settings.json.bak, or a numbered
    sibling if that exists) before the first save replaces it. Unknown keys in an SNDS file are
    kept on save. Use from the message thread only.

    The app saves with saveInBackground(), so a settings.json that another program holds, or a
    slow disk, never stops the window. One thread, started by the first such save and kept until
    the end, does every background write.
*/
class Settings
{
public:
    static constexpr auto formatName = "snds-settings";
    static constexpr int formatVersion = 1;

    enum class LoadStatus
    {
        missing,
        loaded,
        unreadable,
        invalid,
        foreign,
        newerVersion
    };

    struct LoadResult
    {
        LoadStatus status = LoadStatus::missing;

        /** Human-readable warnings for the log; empty when the file was missing or fully valid. */
        juce::StringArray warnings;
    };

    /** How long the destructor waits for unfinished saves. A file that is only locked takes about
        1 s at worst (two saves of five attempts each). */
    static constexpr int defaultExitLimitMs = 5000;

    explicit Settings (juce::File settingsFile, int exitLimitMs = defaultExitLimitMs);

    /** Finishes the saves asked for so far. If the disk does not answer within the exit limit,
        logs a warning and gives up: what changed since the last finished save is lost, and the
        file keeps its earlier contents. */
    ~Settings();

    /** Finishes any background save first, so it always reads the newest settings. */
    LoadResult load();

    /** Backs up an unusable existing file if needed, then writes atomically. Waits for the disk. */
    juce::Result save();

    /** Saves the settings as they are now without waiting for the disk. Saves run one at a time;
        one that has not started yet is replaced by a newer one. A failure is logged as a
        warning: `failureMessage`, then the reason. */
    void saveInBackground (const juce::String& failureMessage);

    const juce::File& getFile() const noexcept { return file; }

    /** Where save() backed up the previous file, or a default File if it did not. */
    const juce::File& getLastBackup() const noexcept;

    /** Use the CPU even when CUDA is available. */
    bool getForceCpu() const;
    void setForceCpu (bool shouldForceCpu);

    /** The audio device the user chose, as the XML AudioDeviceManager::createStateXml() wrote
        it (empty: use the system default). Only the preferred device is stored. */
    juce::String getAudioDeviceState() const;
    void setAudioDeviceState (const juce::String& stateXml);

    /** Recent songs, newest first, at most recent::maxEntries. Entries that are not usable
        references (no valid key) are dropped on load. */
    std::vector<RecentSong> getRecentSongs() const;
    void setRecentSongs (const std::vector<RecentSong>& songs);

private:
    struct Writer;

    juce::String toText() const;

    const juce::File file;
    const int exitLimit;
    juce::DynamicObject::Ptr values;

    // Shared with the thread, which is left behind if the disk never answers.
    const std::shared_ptr<Writer> writer;
    std::thread thread;

    JUCE_DECLARE_NON_COPYABLE (Settings)
};
} // namespace snds
