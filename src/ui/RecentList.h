#pragma once

#include "app/AsyncTask.h"
#include "app/CacheStore.h"
#include "app/RecentSongs.h"
#include "ui/ImportPanel.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace snds
{
/** Where the original of a recent song was last seen, and whether it is there. */
struct RecentOriginal
{
    juce::File file;           // empty if unknown
    std::optional<bool> found; // empty until its disk has answered
};

/** The rows of the recent list; `originals[i]` belongs to `recents[i]`. A row's state comes from two
    facts only: is there a playable cache entry for its key, and does the original file exist. A
    playable entry always wins, so a song that is already prepared is never prepared again just because
    its original moved. An original nobody has answered for yet is never called missing. */
std::vector<LibraryItem> buildRecentItems (const std::vector<RecentSong>& recents,
                                           const std::vector<RecentOriginal>& originals,
                                           const std::vector<CacheEntry>& playable);

/** The playable cache entries of these songs. Reads only their folders, but call it off the message thread. */
std::vector<CacheEntry> findPlayableEntries (const CacheStore& store, const std::vector<RecentSong>& recents);

/** Keeps the recent list's rows up to date without waiting for a disk that does not answer (Windows
    takes about 21 seconds to give up on a network share).

    The rows are delivered as soon as the cache is read. Whether the originals exist is asked in the
    background, one check at a time per disk or server, so a dead server delays only its own songs; the
    rows are delivered again when an answer changes them. However often refresh() is called, at most
    `recent::maxEntries` checks run at once. Use from the dispatcher's thread. Destroying it is immediate.
*/
class RecentLibrary
{
public:
    using Exists = std::function<bool (const juce::File&)>;

    /** `exists` runs on background threads and may outlive this object, so it must own what it uses. */
    RecentLibrary (
        DataPaths paths,
        std::function<void (std::vector<LibraryItem>)> onRows,
        Dispatcher dispatcher = messageThreadDispatcher(),
        Exists exists = [] (const juce::File& file) { return file.existsAsFile(); });

    /** Reads the cache and looks for the originals again. Known answers stay on show meanwhile. */
    void refresh (std::vector<RecentSong> songs, std::vector<juce::File> originals);

private:
    using Answers = std::map<juce::String, bool>; // by full path

    struct Songs
    {
        std::vector<RecentSong> recents;
        std::vector<juce::File> originals;
    };

    struct Check
    {
        std::unique_ptr<AbandonableTask<Answers>> task;
        bool worthWaiting = false; // the rows depend on it, and it was not waited for yet
    };

    void readCache();
    void startChecks();
    void waitBrieflyForChecks();
    bool finishCheck (const juce::String& disk, const Answers& answers); // true if an answer is new
    bool isListed (const juce::String& path) const;                      // the original of a song wanted or shown
    void deliverRows();

    const DataPaths paths;
    const std::function<void (std::vector<LibraryItem>)> onRows;
    const Dispatcher dispatcher;
    const Exists exists;

    Songs wanted;               // from the last refresh
    std::optional<Songs> shown; // what the cache was last read for
    std::vector<CacheEntry> playable;
    Answers known; // only for the songs wanted or shown

    std::unique_ptr<AbandonableTask<std::vector<CacheEntry>>> cacheTask;
    bool cacheDue = false;
    std::map<juce::String, Check> checks; // running, by disk
    std::set<juce::String> disksDue;      // to be asked (again) once their running check is over

    JUCE_DECLARE_NON_COPYABLE (RecentLibrary)
};
} // namespace snds
