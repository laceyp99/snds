#include "ui/RecentList.h"

#include "app/CacheOverview.h"
#include "ui/SongPanel.h"

#include <algorithm>
#include <utility>

namespace snds
{
namespace
{
juce::String describeCached (const CacheEntry& entry)
{
    const auto& song = entry.song.value();

    return formatDuration (song.source.durationSeconds) + "  -  "
         + (song.hasKnownBpm() ? juce::String (juce::roundToInt (song.effectiveBpm())) + " BPM"
                               : juce::String ("no tempo"))
         + "  -  " + formatBytes (entry.sizeBytes);
}

/** How long the rows wait for the originals: about a frame, so a normal disk fills them in at once. */
constexpr int checkGraceMs = 20;

/** What fails together: the server of a network path, or the drive ("c:"). */
juce::String diskOf (const juce::File& file)
{
    const auto path = file.getFullPathName().toLowerCase();
    return path.startsWith ("\\\\") ? path.substring (2).upToFirstOccurrenceOf ("\\", false, false)
                                    : path.substring (0, 2);
}
} // namespace

std::vector<LibraryItem> buildRecentItems (const std::vector<RecentSong>& recents,
                                           const std::vector<RecentOriginal>& originals,
                                           const std::vector<CacheEntry>& playable)
{
    std::vector<LibraryItem> items;

    for (size_t i = 0; i < recents.size(); ++i)
    {
        const auto& recentSong = recents[i];
        const auto original = i < originals.size() ? originals[i].file : juce::File();
        const auto found = original != juce::File() ? originals[i].found : std::optional<bool> (false);

        const CacheEntry* cached = nullptr;

        for (const auto& entry : playable)
            if (entry.key == recentSong.key)
                cached = &entry;

        LibraryItem item;
        item.key = recentSong.key;
        item.sourcePath = original != juce::File() ? original.getFullPathName() : recentSong.sourcePath;

        if (cached != nullptr)
        {
            item.title = cached->song->source.fileName;
            const auto moved = found == false; // while unknown, only what is certain: it opens
            item.state = moved ? LibraryItem::State::originalMoved : LibraryItem::State::ready;
            item.subtitle = describeCached (*cached) + (moved ? "  -  original not found" : "");
        }
        else
        {
            item.title = recentSong.title.isNotEmpty() ? recentSong.title : original.getFileName();

            if (! found)
            {
                item.state = LibraryItem::State::checking;
                item.subtitle = "Not prepared on this computer. Looking for the original...";
            }
            else
            {
                item.state = *found ? LibraryItem::State::needsPreparing : LibraryItem::State::missing;
                item.subtitle = *found ? "Not prepared on this computer. Opening prepares it."
                                       : "Not prepared and the original is missing. Locate it or remove.";
            }
        }

        items.push_back (std::move (item));
    }

    return items;
}

std::vector<CacheEntry> findPlayableEntries (const CacheStore& store, const std::vector<RecentSong>& recents)
{
    std::vector<CacheEntry> playable;

    for (const auto& song : recents)
        if (auto entry = store.findEntry (song.key); entry && entry->isPlayable())
            playable.push_back (std::move (*entry));

    return playable;
}

//==============================================================================
RecentLibrary::RecentLibrary (DataPaths dataPaths,
                              std::function<void (std::vector<LibraryItem>)> rowsCallback,
                              Dispatcher dispatcherToUse,
                              Exists existsToUse)
    : paths (std::move (dataPaths)),
      onRows (std::move (rowsCallback)),
      dispatcher (std::move (dispatcherToUse)),
      exists (std::move (existsToUse))
{
}

void RecentLibrary::refresh (std::vector<RecentSong> songs, std::vector<juce::File> originals)
{
    wanted = { std::move (songs), std::move (originals) };

    for (const auto& file : wanted.originals)
        if (file != juce::File())
            disksDue.insert (diskOf (file));

    startChecks(); // first, so a normal disk has usually answered by the time the cache is read
    readCache();
}

void RecentLibrary::readCache()
{
    cacheDue = cacheTask != nullptr;

    if (cacheDue)
        return;

    // The task may outlive this object, so it reads the cache through its own store.
    cacheTask = std::make_unique<AbandonableTask<std::vector<CacheEntry>>> (
        dispatcher,
        [dataPaths = paths, recents = wanted.recents] { return findPlayableEntries (CacheStore (dataPaths), recents); },
        [this, songs = wanted] (std::vector<CacheEntry> entries)
        {
            cacheTask.reset();
            shown = songs;
            playable = std::move (entries);
            waitBrieflyForChecks();

            if (cacheDue)
                readCache();

            deliverRows();
        });
}

void RecentLibrary::startChecks()
{
    for (auto due = disksDue.begin(); due != disksDue.end();)
    {
        const auto disk = *due;

        if (checks.size() >= recent::maxEntries)
            return;

        if (checks.count (disk) > 0)
        {
            ++due;
            continue;
        }

        due = disksDue.erase (due);
        std::set<juce::String> files;
        bool worthWaiting = false;

        for (const auto& file : wanted.originals)
            if (file != juce::File() && diskOf (file) == disk)
            {
                files.insert (file.getFullPathName());
                worthWaiting = worthWaiting || known.count (file.getFullPathName()) == 0;
            }

        if (files.empty())
            continue;

        checks[disk] = { std::make_unique<AbandonableTask<Answers>> (
                             dispatcher,
                             [files = std::move (files), exists = exists]
                             {
                                 Answers answers;

                                 for (const auto& file : files)
                                     answers[file] = exists (juce::File (file));

                                 return answers;
                             },
                             [this, disk] (const Answers& answers)
                             {
                                 if (finishCheck (disk, answers) && shown)
                                     deliverRows();
                             }),
                         worthWaiting };
    }
}

void RecentLibrary::waitBrieflyForChecks()
{
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + checkGraceMs;
    std::map<juce::String, Answers> answered;

    // Each check is waited for once, so a dead server costs this one time, not at every refresh.
    for (auto& [disk, check] : checks)
        if (std::exchange (check.worthWaiting, false))
            if (auto answers = check.task->waitBriefly (
                    juce::jmax (0, juce::roundToInt (deadline - juce::Time::getMillisecondCounterHiRes()))))
                answered[disk] = std::move (*answers);

    for (const auto& [disk, answers] : answered)
        finishCheck (disk, answers);
}

bool RecentLibrary::isListed (const juce::String& path) const
{
    const auto listedIn = [&] (const Songs& songs)
    {
        return std::any_of (songs.originals.begin(),
                            songs.originals.end(),
                            [&] (const juce::File& file) { return file.getFullPathName() == path; });
    };

    return listedIn (wanted) || (shown && listedIn (*shown));
}

bool RecentLibrary::finishCheck (const juce::String& disk, const Answers& answers)
{
    bool changed = false;

    for (const auto& [path, found] : answers)
    {
        if (! isListed (path))
            continue; // removed or located elsewhere since

        const auto before = known.find (path);
        changed = changed || before == known.end() || before->second != found;
        known[path] = found;
    }

    checks.erase (disk);
    startChecks();
    return changed;
}

void RecentLibrary::deliverRows()
{
    // Forget songs that are gone: an old answer must not come back with them.
    std::erase_if (known, [this] (const auto& answer) { return ! isListed (answer.first); });
    std::vector<RecentOriginal> originals;

    for (const auto& file : shown->originals)
    {
        const auto answer = known.find (file.getFullPathName());
        originals.push_back ({ file, answer != known.end() ? std::optional<bool> (answer->second) : std::nullopt });
    }

    onRows (buildRecentItems (shown->recents, originals, playable));
}
} // namespace snds
