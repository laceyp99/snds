#include <juce_core/juce_core.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "FakeAudioDevice.h"
#include "SongFixtures.h"
#include "TestHelpers.h"
#include "app/CacheStore.h"
#include "app/DataPaths.h"
#include "app/RecentSongs.h"
#include "app/Settings.h"
#include "ui/ImportPanel.h"
#include "ui/RecentList.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <set>

namespace snds
{
namespace
{
using namespace snds::test;

juce::TextButton* findButton (juce::Component& parent, const juce::String& text)
{
    for (auto* child : parent.getChildren())
        if (auto* button = dynamic_cast<juce::TextButton*> (child);
            button != nullptr && button->getButtonText() == text)
            return button;

    return nullptr;
}

juce::ListBox* findList (juce::Component& parent)
{
    for (auto* child : parent.getChildren())
        if (auto* list = dynamic_cast<juce::ListBox*> (child))
            return list;

    return nullptr;
}

class RecentSongsTests final : public juce::UnitTest
{
public:
    RecentSongsTests()
        : juce::UnitTest ("RecentSongs", "snds")
    {
    }

    void runTest() override
    {
        testList();
        testSettings();
        testRows();
        testPlayableEntries();
        testDeadServer();
        testRefreshesWhileHanging();
        testStaleAnswers();
        testDestroyedWhileHanging();
        testRandomOrder();
        testPanel();
        testPanelKeepsItsPlace();
        testScreenReader();
        testPanelHeight();
    }

private:
    void testList()
    {
        beginTest ("RecentSongs: newest first, one entry per song, capped");
        std::vector<RecentSong> list;

        for (int i = 0; i < 25; ++i)
            list = recent::withRecorded (std::move (list), { "k" + juce::String (i), "t", "p" });

        expectEquals (static_cast<int> (list.size()), static_cast<int> (recent::maxEntries));
        expectEquals (list.front().key, juce::String ("k24"));
        expect (! recent::find (list, "k0").has_value(), "the oldest fell off");

        list = recent::withRecorded (std::move (list), { "k10", "renamed", "elsewhere" });
        expectEquals (list.front().key, juce::String ("k10"));
        expectEquals (list.front().sourcePath, juce::String ("elsewhere"));
        expectEquals (static_cast<int> (list.size()), static_cast<int> (recent::maxEntries), "no duplicate");

        list = recent::without (std::move (list), "k10");
        expect (! recent::find (list, "k10").has_value());
        expectEquals (static_cast<int> (list.size()), static_cast<int> (recent::maxEntries) - 1);
    }

    void testSettings()
    {
        beginTest ("RecentSongs: settings keep only references, survive a reload, and drop unusable entries");
        const ScopedTempDirectory temp;
        const auto file = temp.child ("settings.json");

        {
            Settings settings (file);
            settings.load();
            settings.setForceCpu (true);
            settings.setRecentSongs ({ { "abc-123", "a.wav", "C:\\Music\\a.wav" }, { "def-456", "b.mp3", "" } });
            expect (settings.save().wasOk());
        }

        const auto text = file.loadFileAsString();
        expect (! text.containsIgnoreCase ("volume") && ! text.containsIgnoreCase ("mute"), "no mix state is stored");

        Settings reloaded (file);
        expect (reloaded.load().status == Settings::LoadStatus::loaded);
        const auto songs = reloaded.getRecentSongs();
        expectEquals (static_cast<int> (songs.size()), 2);
        expectEquals (songs[0].key, juce::String ("abc-123"));
        expectEquals (songs[0].sourcePath, juce::String ("C:\\Music\\a.wav"));
        expect (reloaded.getForceCpu(), "other settings are kept");

        // A hand-edited file: a path-like key and a missing key are not references to the cache.
        file.replaceWithText (R"({"format":"snds-settings","version":1,"recentSongs":[
            {"key":"..\\..\\Windows","title":"x","path":"y"},
            {"title":"no key"},
            {"key":"good-1","title":"ok","path":"p"}]})");
        Settings edited (file);
        edited.load();
        const auto kept = edited.getRecentSongs();
        expectEquals (static_cast<int> (kept.size()), 1);
        expectEquals (kept[0].key, juce::String ("good-1"));

        file.replaceWithText (R"({"format":"snds-settings","version":1,"recentSongs":"nope"})");
        Settings wrongType (file);
        expect (! wrongType.load().warnings.isEmpty());
        expect (wrongType.getRecentSongs().empty());
    }

    void testRows()
    {
        beginTest ("RecentSongs: a prepared song opens from the cache even when its original moved");
        const ScopedTempDirectory temp;
        CacheStore cache (DataPaths { temp.child ("home") });

        SongFixture first, second;
        second.sha256 = juce::String::repeatedString ("cd", 32);
        first.write (cache.cacheDirectory());
        second.write (cache.cacheDirectory());

        const auto here = temp.child ("music/here.wav");
        here.getParentDirectory().createDirectory();
        here.replaceWithText ("x");
        const auto gone = temp.child ("moved/gone.wav");

        const std::vector<RecentSong> recents {
            { first.key(), "a.wav", "" },        { second.key(), "b.wav", "" }, { "never-prepared-1", "c.wav", "" },
            { "never-prepared-2", "d.wav", "" }, { first.key(), "a.wav", "" },  { "never-prepared-3", "e.wav", "" },
            { "never-prepared-4", "f.wav", "" }
        };
        const auto rows = buildRecentItems (
            recents,
            { { here, true }, { gone, false }, { here, true }, { gone, false }, { gone, {} }, { gone, {} }, {} },
            findPlayableEntries (cache, recents));

        expectEquals (static_cast<int> (rows.size()), 7);

        if (rows.size() != 7)
            return;

        expect (rows[0].state == LibraryItem::State::ready, "prepared, original found");
        expect (rows[0].opensFromCache() && ! rows[0].canLocate());
        expect (rows[1].state == LibraryItem::State::originalMoved, "prepared, original gone");
        expect (rows[1].opensFromCache() && rows[1].canOpen() && rows[1].canLocate());
        expect (rows[2].state == LibraryItem::State::needsPreparing, "not prepared, original exists");
        expect (! rows[2].opensFromCache() && rows[2].canOpen() && ! rows[2].canLocate());
        expect (rows[3].state == LibraryItem::State::missing, "not prepared, no original");
        expect (! rows[3].canOpen() && rows[3].canLocate());
        expectEquals (rows[2].sourcePath, here.getFullPathName());
        expectEquals (rows[3].title, juce::String ("d.wav"));

        // Nobody has answered for these originals yet: say only what is certain.
        expect (rows[4].opensFromCache() && ! rows[4].canLocate(), "prepared: opens whatever its original is doing");
        expectEquals (rows[4].subtitle, rows[0].subtitle);
        expect (rows[5].state == LibraryItem::State::checking && ! rows[5].canOpen() && ! rows[5].canLocate());
        expect (rows[5].subtitle.contains ("Looking for the original"), rows[5].subtitle);
        expect (rows[6].state == LibraryItem::State::missing, "no known place: nothing to wait for");

        // Sizes read as a person writes them ("8 KB"), never with every digit of the division.
        expect (rows[0].subtitle.endsWith (" KB") && ! rows[0].subtitle.contains ("."), rows[0].subtitle);
    }

    void testPlayableEntries()
    {
        beginTest ("RecentSongs: looking up only the recent songs finds what listing the whole cache finds");
        const ScopedTempDirectory temp;
        CacheStore cache (DataPaths { temp.child ("home") });
        std::vector<RecentSong> recents { { "absent", "absent.wav", "" } };
        std::vector<RecentOriginal> originals (5);

        for (const auto* pair : { "ab", "cd", "ef", "12" })
        {
            SongFixture fixture;
            fixture.sha256 = juce::String::repeatedString (pair, 32);
            const juce::String kind (pair);
            const auto package = fixture.write (cache.cacheDirectory(),
                                                [&] (juce::DynamicObject& d)
                                                {
                                                    if (kind == "cd")
                                                        d.setProperty ("cacheSchema", 2); // incompatible
                                                });

            if (kind == "ef")
                package.getChildFile ("vocals.wav").deleteFile(); // corrupt

            recents.push_back ({ fixture.key(), kind + ".wav", "" });
        }

        SongFixture other; // in the cache, not in the list
        other.sha256 = juce::String::repeatedString ("34", 32);
        other.write (cache.cacheDirectory());

        const auto found = findPlayableEntries (cache, recents);
        const auto rows = buildRecentItems (recents, originals, found);
        const auto expected = buildRecentItems (recents, originals, cache.listPlayableEntries());
        expectEquals (static_cast<int> (found.size()), 2);
        expect (rows.size() == 5 && expected.size() == 5);

        for (size_t i = 0; i < rows.size() && i < expected.size(); ++i)
            expect (rows[i].state == expected[i].state && rows[i].title == expected[i].title
                    && rows[i].subtitle == expected[i].subtitle);
    }

    /** A RecentLibrary with a prepared song and originals on made-up servers. Every original on
        \\\\dead... hangs until dead.release(), then is not there; the others are real files. */
    struct LibraryRig
    {
        LibraryRig()
        {
            prepared.write (DataPaths { temp.child ("home") }.cacheDirectory());
            here.replaceWithText ("x");
            library = std::make_unique<RecentLibrary> (
                DataPaths { temp.child ("home") },
                [this] (std::vector<LibraryItem> items)
                {
                    rows = std::move (items);
                    ++deliveries;
                },
                queue.dispatcher(),
                [held = dead.function(), counts = counts] (const juce::File& file)
                {
                    if (! file.getFullPathName().startsWith ("\\\\dead"))
                        return file.existsAsFile();

                    ++counts->asked;
                    ++counts->running;
                    held ({});
                    --counts->running;
                    return false;
                });
        }

        static juce::File onServer (const juce::String& server) { return juce::File ("\\\\" + server + "\\x\\y.wav"); }

        /** Rows for these songs, all given as { key, original }. */
        void refresh (const std::vector<std::pair<juce::String, juce::File>>& songs)
        {
            std::vector<RecentSong> recents;
            std::vector<juce::File> originals;

            for (const auto& [key, original] : songs)
            {
                recents.push_back ({ key, key + ".wav", original.getFullPathName() });
                originals.push_back (original);
            }

            library->refresh (std::move (recents), std::move (originals));
        }

        LibraryItem::State state (size_t row) const { return rows.at (row).state; }

        struct Counts
        {
            std::atomic<int> asked { 0 }, running { 0 };
        };

        ScopedTempDirectory temp;
        SongFixture prepared;
        const juce::File here { temp.child ("here.wav") }, gone { temp.child ("gone.wav") };
        DispatchQueue queue;
        HeldLookup dead;
        std::shared_ptr<Counts> counts { std::make_shared<Counts>() };
        std::vector<LibraryItem> rows;
        int deliveries = 0;
        std::unique_ptr<RecentLibrary> library;
    };

    void testDeadServer()
    {
        beginTest ("RecentSongs: a server that does not answer holds back only the state of its own songs");
        using State = LibraryItem::State;
        LibraryRig rig;
        const auto key = rig.prepared.key();
        rig.refresh ({ { key, rig.onServer ("dead") },
                       { "new-1", rig.onServer ("dead") },
                       { "new-2", rig.here },
                       { "new-3", rig.gone },
                       { "new-4", rig.onServer ("dead-too") } });

        expect (rig.queue.pumpUntil ([&] { return rig.rows.size() == 5 && rig.state (3) == State::missing; }));

        if (rig.rows.size() != 5)
            return;

        expect (rig.state (0) == State::ready && ! rig.rows[0].subtitle.contains ("not found"));
        expect (rig.state (1) == State::checking && rig.state (4) == State::checking);
        expect (rig.state (2) == State::needsPreparing, "a disk that answers is not held back");

        // The prepared song opens now, from the list a person sees.
        ImportPanel panel;
        panel.setSize (900, 600);
        panel.setLibrary (rig.rows);
        juce::String opened;
        panel.onOpenItem = [&] (const LibraryItem& item) { opened = item.key; };
        auto* list = findList (panel);
        list->getListBoxModel()->returnKeyPressed (1);
        expect (opened.isEmpty(), "nothing to open yet");
        list->getListBoxModel()->returnKeyPressed (0);
        expectEquals (opened, key);
        expectEquals (rig.counts->running.load(), 2);

        rig.dead.release();
        expect (
            rig.queue.pumpUntil ([&] { return rig.state (1) == State::missing && rig.state (4) == State::missing; }));
        expect (rig.state (0) == State::originalMoved && rig.rows[0].subtitle.contains ("original not found"));
        expect (rig.state (2) == State::needsPreparing && rig.state (3) == State::missing);
    }

    void testRefreshesWhileHanging()
    {
        beginTest ("RecentSongs: refreshing again and again while servers hang starts no more checks");
        LibraryRig rig;
        std::vector<std::pair<juce::String, juce::File>> songs { { "local", rig.here } };

        for (int i = 0; i < 30; ++i)
            songs.push_back ({ "new-" + juce::String (i), rig.onServer ("dead-" + juce::String (i)) });

        for (int i = 0; i < 25; ++i)
        {
            const auto before = rig.deliveries;
            rig.refresh (songs);
            expect (rig.queue.pumpUntil ([&] { return rig.deliveries > before; }), "the rows do not wait");
        }

        const auto limit = static_cast<int> (recent::maxEntries);
        expect (rig.counts->asked <= limit && rig.counts->running <= limit, juce::String (rig.counts->asked.load()));

        rig.dead.release();
        const auto unknown = [] (const LibraryItem& item) { return item.state == LibraryItem::State::checking; };
        expect (rig.queue.pumpUntil ([&] { return std::none_of (rig.rows.begin(), rig.rows.end(), unknown); }),
                "the servers over the limit get their turn");
        expect (rig.counts->asked <= 30 + limit, "the 25 refreshes add one more check per server, not 25");
    }

    void testStaleAnswers()
    {
        beginTest ("RecentSongs: a late answer about a removed song or an old place changes nothing");
        using State = LibraryItem::State;
        LibraryRig rig;
        const auto key = rig.prepared.key();
        rig.refresh ({ { key, rig.onServer ("dead") }, { "removed", rig.onServer ("dead-too") } });
        expect (rig.queue.pumpUntil ([&] { return rig.rows.size() == 2; }));

        rig.refresh ({ { key, rig.here } }); // located, and the other one removed
        expect (rig.queue.pumpUntil ([&] { return rig.rows.size() == 1; }));
        rig.queue.pumpUntil ([] { return false; }, 100); // let the disk of the new place answer
        const auto deliveries = rig.deliveries;
        rig.dead.release();
        expect (rig.queue.pumpUntil ([&] { return rig.counts->running == 0; }));
        rig.queue.pumpUntil ([] { return false; }, 100);
        expect (rig.rows.size() == 1 && rig.state (0) == State::ready);
        expectEquals (rig.rows[0].sourcePath, rig.here.getFullPathName());
        expectEquals (rig.deliveries, deliveries);

        rig.here.deleteFile();
        rig.refresh ({ { key, rig.here } });
        expect (rig.queue.pumpUntil ([&] { return rig.state (0) == State::originalMoved; }), "asked again each time");
    }

    void testDestroyedWhileHanging()
    {
        beginTest ("RecentSongs: closing while a server hangs is immediate, and nothing is delivered afterwards");
        LibraryRig rig;
        rig.refresh ({ { rig.prepared.key(), rig.onServer ("dead") } });
        expect (rig.queue.pumpUntil ([&] { return rig.rows.size() == 1; }));
        const auto deliveries = rig.deliveries;

        const auto start = juce::Time::getMillisecondCounterHiRes();
        rig.library.reset();
        expect (juce::Time::getMillisecondCounterHiRes() - start < 500.0, "does not wait for the check");

        rig.dead.release();
        expect (rig.queue.pumpUntil ([&] { return rig.counts->running == 0; }));
        rig.queue.pumpUntil ([] { return false; }, 50);
        expectEquals (rig.deliveries, deliveries);
    }

    /** Servers that answer one check at a time, when told to; exists() waits for its turn. */
    struct ScriptedServers
    {
        bool exists (const juce::File& file)
        {
            const auto path = file.getFullPathName();
            const auto server = serverOf (path);
            std::unique_lock<std::mutex> lock (mutex);
            turn.wait (lock, [&] { return closing || turns[server] > 0; });
            --turns[server];
            return present[path];
        }

        /** Lets the next `files` questions to this server be answered. */
        void answer (const juce::String& server, size_t files)
        {
            const std::lock_guard<std::mutex> lock (mutex);
            turns[server] += static_cast<int> (files);
            turn.notify_all();
        }

        void toggle (const juce::String& path)
        {
            const std::lock_guard<std::mutex> lock (mutex);
            present[path] = ! present[path];
        }

        bool isPresent (const juce::String& path)
        {
            const std::lock_guard<std::mutex> lock (mutex);
            return present[path];
        }

        void close()
        {
            const std::lock_guard<std::mutex> lock (mutex);
            closing = true;
            turn.notify_all();
        }

        static juce::String serverOf (const juce::String& path)
        {
            return path.substring (2).upToFirstOccurrenceOf ("\\", false, false);
        }

    private:
        std::mutex mutex;
        std::condition_variable turn;
        std::map<juce::String, int> turns;
        std::map<juce::String, bool> present;
        bool closing = false;
    };

    /** One random history of a RecentLibrary, compared after every step with a plain model of it: the rows are
        the newest wanted songs, each with its cache entry of that refresh and the newest answer about it. */
    void runRandomHistory (juce::int64 seed, int steps)
    {
        const auto label = "seed " + juce::String (seed);
        juce::Random random (seed);
        const ScopedTempDirectory temp;
        const DataPaths paths { temp.child ("home") };
        const auto servers = std::make_shared<ScriptedServers>();
        DispatchQueue queue;
        std::atomic<int> posted { 0 };
        std::vector<LibraryItem> rows;

        RecentLibrary library (
            paths,
            [&] (std::vector<LibraryItem> items) { rows = std::move (items); },
            [&, post = queue.dispatcher()] (std::function<void()> work)
            {
                post (std::move (work));
                ++posted; // after the queue has it, so a test that saw the count can run it
            },
            [servers] (const juce::File& file) { return servers->exists (file); });

        // The model. A server has one running check, and is asked again when that ends if a refresh wanted it.
        std::vector<std::pair<juce::String, juce::String>> wanted; // key, original
        std::set<juce::String> prepared, preparedAtRefresh, due;
        std::map<juce::String, std::set<juce::String>> running;
        std::map<juce::String, bool> known;
        int expectedPosts = 0;

        const auto isWanted = [&] (const juce::String& path)
        { return std::any_of (wanted.begin(), wanted.end(), [&] (const auto& song) { return song.second == path; }); };
        const auto startChecks = [&]
        {
            for (const auto& server : std::exchange (due, {}))
            {
                if (running.count (server) > 0)
                {
                    due.insert (server);
                    continue;
                }

                std::set<juce::String> files;

                for (const auto& [key, path] : wanted)
                    if (ScriptedServers::serverOf (path) == server)
                        files.insert (path);

                if (! files.empty())
                    running[server] = files;
            }
        };
        const auto takeAnswer = [&] (const juce::String& server)
        {
            for (const auto& path : running[server])
                if (isWanted (path))
                    known[path] = servers->isPresent (path);

            running.erase (server);
            startChecks();
        };
        const auto refresh = [&] (int times)
        {
            for (int i = 0; i < times; ++i)
            {
                wanted.clear();
                std::vector<RecentSong> recents;
                std::vector<juce::File> originals;

                for (int song = 0; song < 8; ++song)
                    if (random.nextInt (4) > 0)
                    {
                        const auto key = keyOf (song);
                        const auto path = "\\\\server" + juce::String (random.nextInt (5)) + "\\x\\"
                                        + juce::String (random.nextInt (2)) + ".wav";
                        wanted.insert (wanted.begin() + random.nextInt (static_cast<int> (wanted.size()) + 1),
                                       { key, path });
                    }

                for (const auto& [key, path] : wanted)
                {
                    recents.push_back ({ key, key, path });
                    originals.emplace_back (path);
                    due.insert (ScriptedServers::serverOf (path));
                }

                startChecks();
                library.refresh (std::move (recents), std::move (originals));
            }

            // Refreshes that come while the cache is read share one more read.
            expectedPosts += juce::jmin (times, 2);
            preparedAtRefresh = prepared;
        };
        const auto settle = [&]
        {
            const auto arrived = queue.pumpUntil ([&] { return posted == expectedPosts; }, 10000);
            queue.runQueued();
            std::erase_if (known, [&] (const auto& answer) { return ! isWanted (answer.first); });
            return arrived;
        };
        const auto rowsMatch = [&]
        {
            if (rows.size() != wanted.size())
                return false;

            for (size_t i = 0; i < rows.size(); ++i)
            {
                using State = LibraryItem::State;
                const auto& [key, path] = wanted[i];
                const auto answer = known.find (path);
                const auto unknown = answer == known.end();
                const auto expected = preparedAtRefresh.count (key) > 0
                                        ? (unknown || answer->second ? State::ready : State::originalMoved)
                                        : (unknown          ? State::checking
                                           : answer->second ? State::needsPreparing
                                                            : State::missing);

                if (rows[i].key != key || rows[i].sourcePath != path || rows[i].state != expected)
                    return false;
            }

            return true;
        };

        for (int step = 0; step < steps; ++step)
        {
            // Server 4 never answers at all.
            const auto server = "server" + juce::String (random.nextInt (4));
            const auto canAnswer = running.count (server) > 0;
            const auto answer = [&]
            {
                servers->answer (server, running[server].size());
                ++expectedPosts;
            };

            switch (random.nextInt (6))
            {
                case 0: // a song is prepared, or its cache entry deleted; seen at the next refresh
                {
                    const auto song = random.nextInt (8);
                    const auto key = keyOf (song);

                    if (prepared.erase (key) > 0)
                        paths.cacheDirectory().getChildFile (key).deleteRecursively();
                    else
                    {
                        fixtureOf (song).write (paths.cacheDirectory(), {}, 10);
                        prepared.insert (key);
                    }

                    break;
                }

                case 1: // an original appears or goes away; seen at the next answer
                    servers->toggle ("\\\\" + server + "\\x\\" + juce::String (random.nextInt (2)) + ".wav");
                    break;

                case 2:
                    refresh (1);
                    break;
                case 3:
                    refresh (2 + random.nextInt (3));
                    break;

                case 4:
                    if (canAnswer)
                    {
                        answer();
                        takeAnswer (server);
                    }

                    break;

                default: // the answer has arrived but is only handled after a newer refresh: it can be stale
                    if (canAnswer)
                    {
                        answer();

                        while (posted < expectedPosts)
                            juce::Thread::sleep (1);

                        refresh (1 + random.nextInt (2));
                        takeAnswer (server);
                    }
            }

            const auto arrived = settle();
            expect (arrived && rowsMatch(), label + ", step " + juce::String (step));

            if (! arrived || ! rowsMatch())
                break;
        }

        servers->close();
    }

    static SongFixture fixtureOf (int song)
    {
        SongFixture fixture;
        fixture.sha256 = juce::String::repeatedString ("a" + juce::String (song), 32);
        return fixture;
    }

    static juce::String keyOf (int song) { return fixtureOf (song).key(); }

    void testRandomOrder()
    {
        beginTest ("RecentSongs: refreshes, removals, moves and answers in any order always end in the newest rows");
        // SNDS_RANDOM_HISTORIES=<n> runs n of them, for a long local run.
        const auto count = juce::SystemStats::getEnvironmentVariable ("SNDS_RANDOM_HISTORIES", "4").getIntValue();

        for (int seed = 1; seed <= count; ++seed)
            runRandomHistory (seed, 60);
    }

    void testPanel()
    {
        beginTest ("RecentSongs: the list offers Open, Locate and Remove only where they apply");
        ImportPanel panel;
        panel.setSize (900, 600);

        LibraryItem moved { "k1", "moved.wav", "prepared", "C:\\x\\moved.wav", LibraryItem::State::originalMoved };
        LibraryItem missing { "k2", "lost.wav", "gone", "C:\\x\\lost.wav", LibraryItem::State::missing };
        LibraryItem ready { "k3", "fine.wav", "ok", "C:\\x\\fine.wav", LibraryItem::State::ready };
        panel.setLibrary ({ moved, missing, ready });

        std::vector<juce::String> located, removed, opened;
        panel.onLocateItem = [&] (const LibraryItem& item) { located.push_back (item.key); };
        panel.onRemoveItem = [&] (const LibraryItem& item) { removed.push_back (item.key); };
        panel.onOpenItem = [&] (const LibraryItem& item) { opened.push_back (item.key); };

        auto* list = findList (panel);
        auto* open = findButton (panel, "Open");
        auto* locate = findButton (panel, "Locate...");
        auto* remove = findButton (panel, "Remove");
        expect (list != nullptr && open != nullptr && locate != nullptr && remove != nullptr);

        if (list == nullptr || open == nullptr || locate == nullptr || remove == nullptr)
            return;

        list->selectRow (1);
        expect (! open->isEnabled(), "a missing song cannot be opened");
        expect (locate->isEnabled() && remove->isEnabled());
        locate->triggerClick();
        remove->triggerClick();
        MessageLoop::pump (40);
        expect (located.size() == 1 && located[0] == "k2");
        expect (removed.size() == 1 && removed[0] == "k2");

        list->selectRow (2);
        expect (open->isEnabled() && ! locate->isEnabled(), "a found original needs no Locate");
        open->triggerClick();
        MessageLoop::pump (40);
        expect (opened.size() == 1 && opened[0] == "k3");

        list->selectRow (0);
        expect (open->isEnabled() && locate->isEnabled());

        // The list is rebuilt after each open; the same song stays selected.
        panel.setLibrary ({ ready, moved });
        expect (list->getSelectedRow() == 1, "selection follows the song, not the row number");
    }

    void testPanelKeepsItsPlace()
    {
        beginTest ("RecentSongs: a state that is filled in keeps the selection and scroll position, and is read out");
        ImportPanel panel;
        panel.setSize (900, 300);
        std::vector<LibraryItem> songs;

        for (int i = 0; i < 20; ++i)
            songs.push_back ({ "k" + juce::String (i), "song", "Looking", "C:\\a.wav", LibraryItem::State::checking });

        panel.setLibrary (songs);
        auto* list = findList (panel);
        auto* locate = findButton (panel, "Locate...");
        list->selectRow (12);
        list->setVerticalPosition (0.5);
        const auto position = list->getVerticalPosition();
        expect (position > 0.0 && ! locate->isEnabled());

        songs[12].state = LibraryItem::State::missing;
        songs[12].subtitle = "Gone";
        panel.setLibrary (songs);
        expectEquals (list->getSelectedRow(), 12);
        expectEquals (list->getVerticalPosition(), position);
        expect (locate->isEnabled(), "the buttons follow the new state");
        expectEquals (list->getListBoxModel()->getNameForRow (12), juce::String ("song, Gone"));
    }

    void testScreenReader()
    {
        beginTest ("RecentSongs: in a real window a screen reader gets each row's text and state, and keeps its place");
        ImportPanel panel;
        panel.setSize (900, 400);
        std::vector<LibraryItem> songs {
            { "k0", "first.wav", "0:10", "", LibraryItem::State::ready },
            { "k1", "second.wav", "Looking for the original...", "", LibraryItem::State::checking },
        };
        panel.setLibrary (songs);
        panel.addToDesktop (juce::ComponentPeer::windowHasTitleBar);
        panel.setVisible (true);
        panel.toFront (true);
        MessageLoop::pump (100);
        auto* list = findList (panel);
        list->selectRow (1);

        const auto rowHandler = [&] (int row)
        {
            auto* component = list->getComponentAt (list->getRowPosition (row, true).getCentre());
            return component != nullptr ? component->getAccessibilityHandler() : nullptr;
        };
        const auto* before = rowHandler (1);
        expect (before != nullptr && rowHandler (0) != nullptr);

        if (before == nullptr || rowHandler (0) == nullptr)
            return;

        expectEquals (rowHandler (0)->getTitle(), juce::String ("first.wav, 0:10"));
        expectEquals (before->getTitle(), juce::String ("second.wav, Looking for the original..."));
        expect (before->getCurrentState().isSelected() && ! rowHandler (0)->getCurrentState().isSelected());

        // Another program can hold the keyboard (or no one is signed in): then only the focus check is left out.
        list->grabKeyboardFocus();
        MessageLoop::pump (50);
        const auto focused = list->hasKeyboardFocus (true);

        if (! focused)
            logMessage ("The window could not get the keyboard focus; the focus check was skipped.");

        songs[1].state = LibraryItem::State::missing;
        songs[1].subtitle = "Gone";
        panel.setLibrary (songs);
        MessageLoop::pump (50);

        expect (rowHandler (1) == before, "the same row, so a reader stays on it");
        expectEquals (before->getTitle(), juce::String ("second.wav, Gone"));
        expect (before->getCurrentState().isSelected());
        expect (! focused || list->hasKeyboardFocus (true));

        // With the focus on a button, an answer that leaves it usable does not move the focus.
        if (auto* remove = findButton (panel, "Remove"); focused && remove != nullptr)
        {
            remove->grabKeyboardFocus();
            songs[1].subtitle = "Gone again";
            panel.setLibrary (songs);
            expect (remove->hasKeyboardFocus (false));
        }
    }

    void testPanelHeight()
    {
        beginTest ("RecentSongs: the panel asks for room for five rows, in every state, and gets them");
        ImportPanel panel;
        int asked = 0;
        panel.onPreferredHeightChanged = [&] { ++asked; };

        std::vector<LibraryItem> songs;

        for (int i = 0; i < 6; ++i)
            songs.push_back ({ "k" + juce::String (i),
                               "song " + juce::String (i),
                               "ok",
                               "C:\\Music\\a.wav",
                               LibraryItem::State::ready });

        panel.setLibrary (songs);
        const auto idle = panel.getPreferredHeight();
        panel.setSize (900, idle);
        auto* list = findList (panel);
        expect (list != nullptr);

        if (list == nullptr)
            return;

        expect (list->getHeight() >= 5 * 30, "five rows with nothing open: " + juce::String (list->getHeight()));

        // A song is open: a headline and a detail line take space above the list, and the panel says so.
        asked = 0;
        SessionStatus open;
        open.headline = "Ready: song";
        open.detail = "Opened from your library; it was already prepared, so nothing was separated.";
        panel.setStatus (open);
        expect (asked > 0, "the owner is told the panel needs more room");
        expect (panel.getPreferredHeight() >= idle + 36, "the detail line is paid for");
        panel.setSize (900, panel.getPreferredHeight());
        expect (list->getHeight() >= 5 * 30, "five rows with a song open: " + juce::String (list->getHeight()));

        // The artwork question has no list, so it asks only for its own height.
        SessionStatus artwork;
        artwork.state = SessionState::awaitingArtwork;
        artwork.songName = "song.wav";
        panel.setStatus (artwork);
        expect (! list->isVisible());
        expect (panel.getPreferredHeight() < idle + 36 + 5 * 30 + 200);
    }
};

RecentSongsTests recentSongsTests;
} // namespace
} // namespace snds
