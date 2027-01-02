#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include "TestHelpers.h"
#include "app/SongSession.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <thread>

#define NOMINMAX
#include <windows.h>
#include <winioctl.h>

namespace snds
{
namespace
{
using State = SessionState;

/** A short 16-bit WAV: a sine of the given frequency, so two files can have equal sizes and
    different content. */
juce::File writeWav (const juce::File& file, double frequency, double seconds = 0.5, int channels = 2)
{
    file.getParentDirectory().createDirectory();
    file.deleteFile();

    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
    auto writer = format.createWriterFor (
        stream,
        juce::AudioFormatWriterOptions().withSampleRate (44100.0).withNumChannels (channels).withBitsPerSample (16));

    const auto frames = static_cast<int> (44100.0 * seconds);
    juce::AudioBuffer<float> buffer (channels, frames);

    for (int channel = 0; channel < channels; ++channel)
        for (int i = 0; i < frames; ++i)
            buffer.setSample (channel, i, 0.3f * std::sin (static_cast<float> (6.2831853 * frequency * i / 44100.0)));

    writer->writeFromAudioSampleBuffer (buffer, 0, frames);
    writer.reset();
    return file;
}

/** Makes every open of `file` hang until release(), as on a share that stopped answering: an
    opportunistic lock, which Windows breaks (and waits for) before letting anyone else in. */
class StalledFile
{
public:
    explicit StalledFile (const juce::File& file)
        : handle (CreateFileW (file.getFullPathName().toWideCharPointer(),
                               GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr,
                               OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED,
                               nullptr))
    {
        overlapped.hEvent = CreateEventW (nullptr, TRUE, FALSE, nullptr);
        granted =
            DeviceIoControl (handle, FSCTL_REQUEST_BATCH_OPLOCK, nullptr, 0, nullptr, 0, nullptr, &overlapped) == 0
            && GetLastError() == ERROR_IO_PENDING;
    }

    ~StalledFile()
    {
        release();
        CloseHandle (overlapped.hEvent);
    }

    /** True once somebody hangs in an open of the file. */
    bool waitUntilHit() const { return granted && WaitForSingleObject (overlapped.hEvent, 20000) == WAIT_OBJECT_0; }

    void release()
    {
        if (const auto open = handle.exchange (INVALID_HANDLE_VALUE); open != INVALID_HANDLE_VALUE)
            CloseHandle (open);
    }

private:
    std::atomic<HANDLE> handle;
    OVERLAPPED overlapped {};
    bool granted = false;

    JUCE_DECLARE_NON_COPYABLE (StalledFile)
};

class SongSessionTests final : public juce::UnitTest
{
public:
    SongSessionTests()
        : juce::UnitTest ("Song session", "snds")
    {
    }

    void runTest() override
    {
        beginTest ("Setup");
        // The test executable, copied as python.exe, plays the worker (see TestMain.cpp).
        fakeWorker = { workRoot.child ("worker"), "test" };
        fakeWorker.pythonExecutable().getParentDirectory().createDirectory();
        expect (juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                    .copyFileTo (fakeWorker.pythonExecutable()));

        runProgressHelpers();
        runImportFlow();
        runCacheHit();
        runFailures();
        runCancellation();
        runHungStorage();
        runCheckRaces();
        runRejections();
        runMissingOriginal();
        runSlowOriginalLookup();
        runLookupRaces();
        runDestruction();
    }

private:
    test::LazyTempDirectory workRoot;
    WorkerLocation fakeWorker;
    int homeCounter = 0;

    /** Everything one session needs, in its own SNDS_HOME. */
    struct Rig
    {
        explicit Rig (SongSessionTests& owner, const juce::String& initialMode)
            : paths { owner.workRoot.child ("home" + juce::String (++owner.homeCounter)) },
              cache (paths),
              originals (paths.home.getChildFile ("originals.json")),
              mode (initialMode)
        {
            environment.paths = paths;
            environment.worker = owner.fakeWorker;
            environment.cache = &cache;
            environment.originals = &originals;
            environment.forceCpu = [this] { return forceCpu; };
            environment.workerEnvironment = [this]
            {
                juce::StringPairArray variables;
                variables.set ("SNDS_FAKE_WORKER", mode);
                return variables;
            };
            environment.dispatcher = queue.dispatcher();
            environment.cancelGraceMs = 400;
            session = std::make_unique<SongSession> (environment);
            session->onStatusChanged = [this] (const SessionStatus& status) { history.push_back (status); };
            session->onSongOpened = [this] (const OpenSong&) { ++opens; };
        }

        bool waitFor (State state, int timeoutMs = 30000)
        {
            return queue.pumpUntil ([&] { return session->status().state == state; }, timeoutMs);
        }

        bool sawState (State state) const
        {
            for (const auto& status : history)
                if (status.state == state)
                    return true;

            return false;
        }

        /** Imports a file and answers the artwork question with the default art. */
        bool importAndPrepare (const juce::File& file)
        {
            session->importSong (file);

            if (! waitFor (State::awaitingArtwork))
                return false;

            session->provideArtwork (makeFallbackChoice (file.getFileName()));
            return queue.pumpUntil ([&] { return ! session->status().isBusy(); }, 60000);
        }

        /** The original of the open song was looked for: at once on a quick disk, else a moment later. */
        bool originalSettled()
        {
            return queue.pumpUntil ([&] { return session->openSong() && ! session->openSong()->originalPending; });
        }

        juce::File jobFolder() const { return paths.jobsDirectory(); }

        DataPaths paths;
        CacheStore cache;
        OriginalLocations originals;
        juce::String mode;
        bool forceCpu = false;
        test::DispatchQueue queue;
        SessionEnvironment environment;
        std::unique_ptr<SongSession> session;
        std::vector<SessionStatus> history;
        int opens = 0;
    };

    //==========================================================================
    void runProgressHelpers()
    {
        beginTest ("Stage weights add up and overall progress only moves forward");
        {
            double total = 0.0;
            double last = -1.0;

            for (int i = 0; i < worker::stageCount; ++i)
            {
                const auto stage = static_cast<worker::Stage> (i);
                total += stageWeight (stage);

                for (const double fraction : { 0.0, 0.5, 1.0 })
                {
                    const auto value = overallProgress (stage, fraction);
                    expect (value >= last, "monotonic");
                    last = value;
                }

                expect (stageDisplayName (stage).isNotEmpty());
            }

            expectWithinAbsoluteError (total, 1.0, 1.0e-9);
            expectWithinAbsoluteError (overallProgress (worker::Stage::finalizing, 1.0), 1.0, 1.0e-9);
            expectWithinAbsoluteError (overallProgress (worker::Stage::decoding, -3.0), 0.0, 1.0e-9);
        }
    }

    //==========================================================================
    void runImportFlow()
    {
        beginTest ("Import: validate, fingerprint, confirm artwork, prepare, open");
        Rig rig (*this, "publish");
        const auto wav = writeWav (workRoot.child ("music\\first.wav"), 440.0);

        rig.session->importSong (wav);
        expect (rig.waitFor (State::awaitingArtwork));
        expect (rig.sawState (State::checking));
        expectEquals (rig.session->status().songName, juce::String ("first.wav"));
        expect (! rig.session->status().detectedArtwork.has_value(), "a plain WAV has no embedded art");
        expect (rig.session->status().canCancel);
        expect (rig.jobFolder().getNumberOfChildFiles (juce::File::findDirectories) == 0,
                "no job before the artwork choice");

        rig.session->provideArtwork (makeFallbackChoice ("first.wav"));
        expect (rig.session->status().state == State::preparing);
        expect (rig.queue.pumpUntil ([&] { return rig.session->openSong().has_value(); }, 60000));
        expect (rig.queue.pumpUntil ([&] { return ! rig.session->status().isBusy(); }));

        double lastProgress = -1.0;
        bool sawSeparating = false;

        for (const auto& status : rig.history)
        {
            if (status.state != State::preparing)
                continue;

            expect (status.progress >= lastProgress, "progress never goes backwards");
            lastProgress = status.progress;
            sawSeparating = sawSeparating || status.stage.startsWith ("Separating stems (2 of 6)");
            expect (status.device.isEmpty() || status.device == "cuda");
        }

        expect (sawSeparating);
        expect (lastProgress > 0.0);

        expectEquals (rig.opens, 1);
        const auto& opened = rig.session->openSong();
        expect (opened.has_value() && opened->entry.isPlayable());

        if (opened)
        {
            expect (rig.originalSettled() && opened->originalAvailable);
            expect (opened->originalFile == wav);
            expectEquals (opened->song().worker.device, juce::String ("cuda"));
            expect (! opened->bpmIsDefault());
            expect (rig.originals.find (opened->entry.key).has_value(), "the original's location is remembered");
        }

        expect (rig.cache.listJobs().empty(), "the finished job folder is deleted");
        expect (rig.session->status().headline.startsWith ("Ready"));
        expect (rig.cache.listPlayableEntries().size() == 1);
        expect (rig.session->status().justPrepared, "a fresh preparation announces itself");
        expect (rig.session->status().detail.contains ("Prepared in"), rig.session->status().detail);
    }

    void runCacheHit()
    {
        beginTest ("Opening a song that is already cached skips artwork and the worker");
        Rig rig (*this, "publish");
        const auto wav = writeWav (workRoot.child ("music\\cached.wav"), 330.0);
        expect (rig.importAndPrepare (wav));
        expectEquals (rig.opens, 1);

        // Same cache, new session, and a worker that would fail if it ran.
        rig.mode = "fail";
        rig.history.clear();
        rig.session = std::make_unique<SongSession> (rig.environment);
        rig.session->onStatusChanged = [&rig] (const SessionStatus& status) { rig.history.push_back (status); };
        rig.session->onSongOpened = [&rig] (const OpenSong&) { ++rig.opens; };

        rig.session->importSong (wav);
        expect (rig.queue.pumpUntil ([&] { return ! rig.session->status().isBusy(); }));
        expectEquals (rig.opens, 2);
        expect (! rig.sawState (State::awaitingArtwork));
        expect (! rig.sawState (State::preparing));
        expect (rig.originalSettled() && rig.session->openSong()->originalAvailable);
        expect (! rig.session->status().justPrepared, "a library open is not announced as new");
        expect (rig.session->status().detail.contains ("already prepared"), rig.session->status().detail);

        // Closing the song lets go of it: nothing is open, the cache entry can go, and listeners hear it.
        int closed = 0;
        rig.session->onSongClosed = [&closed] { ++closed; };
        const auto key = rig.session->openSong()->entry.key;
        rig.session->closeSong();
        expect (! rig.session->openSong().has_value() && closed == 1);
        expect (! rig.session->status().isBusy());
        rig.session->closeSong();
        expectEquals (closed, 1, "closing nothing does nothing");
        expect (rig.cache.deleteEntry (key).wasOk());
        expect (rig.cache.listJobs().empty(), "no job folder was created");

        beginTest ("A damaged or outdated cache entry is replaced when the song is imported again");
        {
            Rig second (*this, "publish");
            const auto other = writeWav (workRoot.child ("music\\stale.wav"), 550.0);
            const auto fingerprint = computeFingerprint (other);
            expect (fingerprint.ok());
            const auto stale = second.paths.cacheDirectory().getChildFile (fingerprint.fingerprint.cacheKey());
            stale.createDirectory();
            stale.getChildFile ("song.json").replaceWithText ("{ not json");
            stale.getChildFile ("drums.wav").replaceWithText ("leftover");

            second.session->importSong (other);
            expect (second.waitFor (State::awaitingArtwork));
            second.session->cancel();
            expectEquals (stale.getChildFile ("drums.wav").loadFileAsString(), juce::String ("leftover"));

            second.mode = "disk-full";
            expect (second.importAndPrepare (other));
            expect (second.session->status().state == State::failed);
            expectEquals (stale.getChildFile ("drums.wav").loadFileAsString(), juce::String ("leftover"));

            second.mode = "publish";
            expect (second.importAndPrepare (other));
            expect (second.session->openSong().has_value());
            expect (second.sawState (State::awaitingArtwork), "a replacement needs the artwork decision");
            expect (second.cache.findEntry (fingerprint.fingerprint.cacheKey())->isPlayable());
        }
    }

    //==========================================================================
    void runFailures()
    {
        beginTest ("A CUDA failure offers a retry on the CPU, which then succeeds");
        {
            Rig rig (*this, "cuda-fail");
            const auto wav = writeWav (workRoot.child ("music\\cuda.wav"), 261.0);
            expect (rig.importAndPrepare (wav));

            const auto& status = rig.session->status();
            expect (status.state == State::failed);
            expectEquals (status.failureCode, juce::String ("cuda_failed"));
            expect (status.canRetryOnCpu);
            expect (! status.canRetry);
            expect (status.guidance.containsIgnoreCase ("CPU"), status.guidance);
            expect (! rig.session->openSong().has_value());
            expect (rig.cache.listPlayableEntries().empty());

            rig.mode = "publish";
            rig.session->retryOnCpu();
            expect (rig.queue.pumpUntil ([&] { return ! rig.session->status().isBusy(); }, 60000));
            expect (rig.session->openSong().has_value());

            if (rig.session->openSong())
                expectEquals (rig.session->openSong()->song().worker.device, juce::String ("cpu"));
            expect (rig.cache.listJobs().empty(), "the failed attempt's job folder is gone once the retry succeeds");
        }

        beginTest ("Settings.forceCpu reaches the worker request");
        {
            Rig rig (*this, "publish");
            rig.forceCpu = true;
            expect (rig.importAndPrepare (writeWav (workRoot.child ("music\\forced.wav"), 300.0)));
            expect (rig.session->openSong().has_value());

            if (rig.session->openSong())
                expectEquals (rig.session->openSong()->song().worker.device, juce::String ("cpu"));
        }

        beginTest ("cache_conflict preserves the unusable entry and offers to prepare again");
        {
            Rig rig (*this, "conflict");
            const auto wav = writeWav (workRoot.child ("music\\conflict.wav"), 350.0);
            const auto key = computeFingerprint (wav).fingerprint.cacheKey();
            expect (rig.importAndPrepare (wav));

            const auto& status = rig.session->status();
            expect (status.state == State::failed);
            expectEquals (status.failureCode, juce::String ("cache_conflict"));
            expect (status.canRetry);
            expect (rig.cache.findEntry (key).has_value(), "the conflicting entry is preserved");

            rig.mode = "publish";
            rig.session->retry();
            expect (rig.queue.pumpUntil ([&] { return ! rig.session->status().isBusy(); }, 60000));
            expect (rig.session->openSong().has_value());
            expect (rig.cache.findEntry (key)->isPlayable());
        }

        beginTest ("A full disk says how to fix it and does not offer a pointless retry");
        {
            Rig rig (*this, "disk-full");
            expect (rig.importAndPrepare (writeWav (workRoot.child ("music\\full.wav"), 280.0)));
            const auto& status = rig.session->status();
            expect (status.state == State::failed && ! status.canRetry && ! status.canRetryOnCpu);
            expect (status.guidance.contains ("Free some disk space"), status.guidance);
        }

        beginTest ("A crashed worker is reported with its stderr and keeps the job folder");
        {
            Rig rig (*this, "crash");
            expect (rig.importAndPrepare (writeWav (workRoot.child ("music\\crash.wav"), 290.0)));
            const auto& status = rig.session->status();
            expect (status.state == State::failed);
            expectEquals (status.failureCode, juce::String ("worker_crashed"));
            expect (status.detail.contains ("exit code"), status.detail);
            expect (status.failureDetails.contains ("fake worker stderr"), status.failureDetails);
            expect (status.canRetry);
            expect (rig.cache.listJobs().size() == 1, "kept for diagnosis");
            expect (! rig.cache.listJobs()[0].active, "but no longer owned by a running job");
            expect (rig.cache.listPlayableEntries().empty());
        }

        beginTest ("After a preparation timeout the same inputs can be retried, including on CPU after CUDA");
        for (const bool cpu : { false, true })
        {
            Rig rig (*this, cpu ? "hang" : "hang-cuda");
            rig.forceCpu = cpu;
            rig.environment.prepareTimeoutMs = 2000;
            rig.session = std::make_unique<SongSession> (rig.environment);
            expect (rig.importAndPrepare (writeWav (workRoot.child ("music\\timeout.wav"), 280.0)));
            const auto status = rig.session->status();
            expectEquals (status.failureCode, juce::String ("timeout"));
            expect (status.canRetry);
            expect (status.canRetryOnCpu == ! cpu);
            expect (status.guidance.contains ("CPU") == ! cpu);
            rig.mode = "publish";
            if (cpu)
                rig.session->retry();
            else
                rig.session->retryOnCpu();

            expect (rig.waitFor (State::idle));
            expect (rig.session->openSong() && rig.session->openSong()->song().worker.device == "cpu");
        }

        beginTest ("A worker that cannot be started points at the bootstrap script");
        {
            Rig rig (*this, "publish");
            rig.environment.worker = { workRoot.child ("no-worker"), "test" };
            rig.session = std::make_unique<SongSession> (rig.environment);
            rig.session->onStatusChanged = [&rig] (const SessionStatus& status) { rig.history.push_back (status); };
            expect (rig.importAndPrepare (writeWav (workRoot.child ("music\\nostart.wav"), 270.0)));
            expectEquals (rig.session->status().failureCode, juce::String ("launch_failed"));
            expect (rig.session->status().guidance.contains ("bootstrap.ps1"));
        }
    }

    //==========================================================================
    void runCancellation()
    {
        beginTest ("Cancel during separation leaves no partial song and no job folder");
        {
            Rig rig (*this, "cooperative");
            const auto wav = writeWav (workRoot.child ("music\\cancel.wav"), 200.0);
            rig.session->importSong (wav);
            expect (rig.waitFor (State::awaitingArtwork));
            rig.session->provideArtwork (makeFallbackChoice ("cancel"));
            expect (rig.queue.pumpUntil ([&] { return rig.session->status().stage.startsWith ("Reading the audio"); }));
            expect (rig.session->status().canCancel);

            rig.session->cancel();
            expect (rig.session->status().state == State::cancelling);
            expect (! rig.session->status().canCancel);
            expect (rig.queue.pumpUntil ([&] { return ! rig.session->status().isBusy(); }));

            expect (rig.session->status().state == State::idle);
            expect (rig.session->status().headline.startsWith ("Cancelled"), rig.session->status().headline);
            expect (! rig.session->openSong().has_value());
            expect (rig.cache.listEntries().empty(), "nothing in the cache, playable or not");
            expect (rig.cache.listJobs().empty(), "the job folder was deleted");
            expectEquals (rig.opens, 0);
        }

        beginTest ("A worker that ignores cancel is terminated and the result is the same");
        {
            Rig rig (*this, "hang");
            rig.session->importSong (writeWav (workRoot.child ("music\\hang.wav"), 210.0));
            expect (rig.waitFor (State::awaitingArtwork));
            rig.session->provideArtwork (makeFallbackChoice ("hang"));
            expect (rig.queue.pumpUntil ([&] { return rig.session->status().stage.startsWith ("Reading the audio"); }));
            rig.session->cancel();
            expect (rig.queue.pumpUntil ([&] { return ! rig.session->status().isBusy(); }));
            expect (rig.session->status().headline.startsWith ("Cancelled"));
            expect (rig.cache.listEntries().empty() && rig.cache.listJobs().empty());
        }

        beginTest ("Cancel while reading the file and while confirming artwork");
        {
            Rig rig (*this, "publish");
            rig.session->importSong (writeWav (workRoot.child ("music\\early.wav"), 220.0));
            rig.session->cancel();
            expect (rig.queue.pumpUntil ([&] { return ! rig.session->status().isBusy(); }));
            expect (rig.session->status().headline.startsWith ("Import cancelled")
                    || rig.session->status().state == State::idle);
            expect (! rig.session->openSong().has_value());

            rig.session->importSong (writeWav (workRoot.child ("music\\early2.wav"), 230.0));
            expect (rig.waitFor (State::awaitingArtwork));
            rig.session->cancel();
            expect (rig.session->status().state == State::idle);
            expect (rig.cache.listJobs().empty());
        }
    }

    //==========================================================================
    /** Runs `action` while `stalled` hangs and expects it not to wait for the file. */
    void expectImmediate (StalledFile& stalled, const juce::String& what, const std::function<void()>& action)
    {
        juce::WaitableEvent done;
        std::thread rescue (
            [&]
            {
                if (! done.wait (4000))
                    stalled.release(); // so that code that does wait fails this test instead of hanging it
            });
        const auto before = juce::Time::getMillisecondCounterHiRes();
        action();
        expect (juce::Time::getMillisecondCounterHiRes() - before < 2000.0, what + " does not wait for the file");
        done.signal();
        rescue.join();
    }

    void runHungStorage()
    {
        const auto song = writeWav (workRoot.child ("music\\hung.wav"), 205.0);
        const auto other = writeWav (workRoot.child ("music\\answers.wav"), 206.0);

        beginTest ("Cancel and closing are immediate while the drive of the file being imported does not answer");
        for (const bool whileHashing : { false, true })
        {
            for (const bool destroy : { false, true })
            {
                Rig rig (*this, "publish");
                std::atomic<int> posted { 0 };
                rig.environment.dispatcher = [&posted, post = rig.queue.dispatcher()] (std::function<void()> work)
                {
                    post (std::move (work));
                    ++posted;
                };
                rig.session = std::make_unique<SongSession> (rig.environment);
                rig.session->onStatusChanged = [&rig] (const SessionStatus& status) { rig.history.push_back (status); };

                std::optional<StalledFile> stalled;

                if (! whileHashing)
                    stalled.emplace (song);

                rig.session->importSong (song);

                if (whileHashing)
                {
                    // Validated, but not delivered yet: the next open is the one that hashes.
                    while (posted == 0)
                        juce::Thread::sleep (1);

                    stalled.emplace (song);
                    rig.queue.runQueued();
                    expectEquals (rig.session->status().stage, juce::String ("Reading the file"));
                }

                expect (stalled->waitUntilHit());

                if (destroy)
                {
                    const auto calls = rig.history.size();
                    expectImmediate (*stalled, "closing", [&] { rig.session.reset(); });
                    stalled->release();
                    rig.queue.pumpUntil ([] { return false; }, 100);
                    expect (rig.history.size() == calls, "no status change after destruction");
                    continue;
                }

                expectImmediate (*stalled,
                                 "cancel",
                                 [&]
                                 {
                                     rig.session->cancel();
                                     rig.queue.pumpUntil ([&] { return ! rig.session->status().isBusy(); });
                                 });
                expectEquals (rig.session->status().headline, juce::String ("Import cancelled."));

                // Another song can be imported while the first read still hangs, whose answer changes nothing.
                rig.session->importSong (other);
                expect (rig.waitFor (State::awaitingArtwork));
                stalled->release();
                rig.queue.pumpUntil ([] { return false; }, 100);
                expect (rig.session->status().state == State::awaitingArtwork);
                expectEquals (rig.session->status().songName, other.getFileName());

                rig.session->cancel();
                rig.session->importSong (song);
                expect (rig.waitFor (State::awaitingArtwork), "the same song imports once the drive answers");
                expectEquals (rig.session->status().songName, song.getFileName());
            }
        }

        beginTest (
            "Cancel and closing are immediate while the drive of a file offered as the original does not answer");
        {
            Rig rig (*this, "publish");
            expect (rig.importAndPrepare (song));
            const auto key = rig.session->openSong()->entry.key;
            const auto moved = workRoot.child ("elsewhere\\hung moved.wav");
            moved.getParentDirectory().createDirectory();
            expect (song.moveFileTo (moved));
            rig.session->openCached (key);
            expect (rig.originalSettled() && rig.session->openSong()->originalMissing());

            StalledFile stalled (moved);
            rig.session->locateOriginal (moved);
            expect (stalled.waitUntilHit());
            expectImmediate (stalled,
                             "cancel",
                             [&]
                             {
                                 rig.session->cancel();
                                 rig.queue.pumpUntil ([&] { return ! rig.session->status().isBusy(); });
                             });
            expectEquals (rig.session->status().headline, juce::String ("Locate cancelled."));
            stalled.release();
            rig.queue.pumpUntil ([] { return false; }, 100);
            expect (rig.session->openSong()->originalMissing(), "the late answer is dropped");
            expect (! rig.originals.find (key).has_value() || *rig.originals.find (key) != moved, "and not remembered");

            StalledFile again (moved);
            rig.session->locateOriginal (moved);
            expect (again.waitUntilHit());
            expectImmediate (again, "closing", [&] { rig.session.reset(); });
        }

        beginTest ("Retrying against a drive that does not answer stops at a limit, until the drive answers");
        {
            Rig rig (*this, "publish");
            const auto dead = writeWav (workRoot.child ("music\\dead.wav"), 207.0);
            StalledFile stalled (dead);
            int refused = 0;

            for (int i = 0; i < 20; ++i)
            {
                rig.session->importSong (dead);
                refused += rig.session->status().failureCode == "storage_not_answering" ? 1 : 0;
                rig.session->cancel();
            }

            expect (stalled.waitUntilHit());
            expectEquals (refused, 12, "at most eight reads hang at once");
            expect (rig.session->status().guidance.isNotEmpty());

            stalled.release();
            expect (rig.queue.pumpUntil (
                        [&]
                        {
                            rig.session->importSong (other); // ignored while busy
                            return rig.session->status().state == State::awaitingArtwork;
                        }),
                    "imports work again");
        }
    }

    void runCheckRaces()
    {
        beginTest ("Cancelling just as a check finishes drops the result");
        {
            Rig rig (*this, "publish");
            const auto song = writeWav (workRoot.child ("music\\just finished.wav"), 208.0, 0.1);
            std::atomic<int> posted { 0 };
            rig.environment.dispatcher = [&posted, post = rig.queue.dispatcher()] (std::function<void()> work)
            {
                post (std::move (work));
                ++posted;
            };
            rig.session = std::make_unique<SongSession> (rig.environment);

            // The first post is the validation; the hash of a small file posts its last progress, then the result.
            for (const int posts : { 1, 2, 3 })
            {
                posted = 0;
                rig.session->importSong (song);

                while (posted < posts)
                {
                    if (posted == 1)
                        rig.queue.runQueued();

                    juce::Thread::sleep (1);
                }

                rig.session->cancel();
                rig.queue.pumpUntil ([] { return false; }, 50);
                expect (rig.session->status().state == State::idle, "after " + juce::String (posts) + " posts");
                expectEquals (rig.session->status().headline, juce::String ("Import cancelled."));
            }
        }

        beginTest ("Importing, cancelling, locating and closing at random never lets a cancelled check through");
        Rig rig (*this, "publish");
        const auto prepared = writeWav (workRoot.child ("music\\check race.wav"), 209.0, 0.1);
        expect (rig.importAndPrepare (prepared));
        const auto key = rig.session->openSong()->entry.key;
        const auto copy = workRoot.child ("elsewhere\\check race copy.wav");
        copy.getParentDirectory().createDirectory();
        expect (prepared.moveFileTo (copy));

        const std::vector<juce::File> songs { writeWav (workRoot.child ("music\\check a.wav"), 211.0, 0.1),
                                              writeWav (workRoot.child ("music\\check b.wav"), 212.0, 0.1) };
        std::vector<std::unique_ptr<StalledFile>> stalls (songs.size());
        juce::Random random (20261227);
        juce::String active; // the song being checked, "locating", or empty when nothing may be reported
        int unexpected = 0, finished = 0, located = 0, refused = 0;

        const auto restart = [&]
        {
            rig.session.reset();
            active = {};
            rig.session = std::make_unique<SongSession> (rig.environment);
            rig.session->onStatusChanged = [&] (const SessionStatus& status)
            {
                if (status.state == State::checking || status.state == State::awaitingArtwork)
                    unexpected += status.songName == active ? 0 : 1;
                else if (status.state == State::locating)
                    unexpected += active == "locating" ? 0 : 1;
                else if (status.state == State::failed && status.failureCode != "storage_not_answering")
                    ++unexpected;

                finished += status.state == State::awaitingArtwork ? 1 : 0;
            };
            rig.session->onSongOpened = [&] (const OpenSong& song)
            {
                unexpected += song.originalJustLocated && active != "locating" ? 1 : 0;
                located += song.originalJustLocated ? 1 : 0;
            };
        };

        rig.environment.originalSize = [] (const juce::File&) -> std::optional<juce::int64> { return std::nullopt; };
        restart();
        const auto rounds = juce::SystemStats::getEnvironmentVariable ("SNDS_HEAVY_TESTS", {}) == "1" ? 20000 : 600;

        for (int i = 0; i < rounds; ++i)
        {
            const auto action = random.nextInt (12);
            const auto pick = static_cast<size_t> (random.nextInt (2));
            const bool busy = rig.session->status().isBusy();

            if (action < 4 && ! busy)
            {
                active = songs[pick].getFileName();
                rig.session->importSong (songs[pick]);
                refused += rig.session->status().failureCode == "storage_not_answering" ? 1 : 0;
            }
            else if (action < 6 && ! busy)
            {
                rig.session->openCached (key);
                rig.queue.pumpUntil ([&] { return ! rig.session->openSong()->originalPending; });
                active = "locating";
                rig.session->locateOriginal (copy);
            }
            else if (action < 7)
            {
                active = {};
                rig.session->cancel();
                unexpected += rig.session->status().isBusy() ? 1 : 0;
            }
            else if (action < 8)
                restart();
            else if (action < 9)
            {
                stalls[pick].reset(); // first: opening the file to stall it would hang on an earlier stall

                if (random.nextInt (3) == 0)
                    stalls[pick] = std::make_unique<StalledFile> (songs[pick]);
            }
            else
                rig.queue.pumpUntil ([] { return false; }, random.nextInt (25));

            rig.queue.runQueued();
        }

        logMessage (juce::String (rounds) + " rounds: " + juce::String (finished) + " checks finished, "
                    + juce::String (located) + " originals located, " + juce::String (refused) + " refused");
        expectEquals (unexpected, 0);
        expect (finished > 0 && located > 0);
        expect (rig.cache.listJobs().empty(), "no check wrote a job folder");

        stalls.clear();
        rig.session->cancel();
        active = songs.front().getFileName();
        expect (rig.queue.pumpUntil (
                    [&]
                    {
                        rig.session->importSong (songs.front());
                        return rig.session->status().state == State::awaitingArtwork;
                    }),
                "the session still works");
        rig.session.reset(); // its callbacks refer to this scope
    }

    //==========================================================================
    void runRejections()
    {
        beginTest ("Unusable files fail with the reason and never reach the worker");
        {
            Rig rig (*this, "fail");

            const auto text = workRoot.child ("music\\notes.txt");
            text.getParentDirectory().createDirectory();
            text.replaceWithText ("hello");
            rig.session->importSong (text);
            expect (rig.queue.pumpUntil ([&] { return rig.session->status().state == State::failed; }));
            expectEquals (rig.session->status().failureCode, juce::String ("import_rejected"));
            expect (rig.session->status().detail.contains ("WAV and MP3"));

            rig.session->dismissFailure();
            expect (rig.session->status().state == State::idle);

            rig.session->importSong (writeWav (workRoot.child ("music\\surround.wav"), 100.0, 0.2, 6));
            expect (rig.queue.pumpUntil ([&] { return rig.session->status().state == State::failed; }));
            expect (rig.session->status().detail.contains ("6 channels"), rig.session->status().detail);

            rig.session->importSong (workRoot.child ("music\\gone.wav"));
            expect (rig.queue.pumpUntil ([&] { return rig.session->status().state == State::failed; }));
            expect (rig.session->status().detail.contains ("not found"));

            expect (rig.cache.listJobs().empty() && rig.cache.listEntries().empty());
        }
    }

    //==========================================================================
    void runMissingOriginal()
    {
        beginTest ("A song whose original is gone still opens; Locate Original accepts only the real file");
        Rig rig (*this, "publish");
        const auto wav = writeWav (workRoot.child ("music\\locate.wav"), 247.0);
        expect (rig.importAndPrepare (wav));
        const auto key = rig.session->openSong()->entry.key;

        const auto moved = workRoot.child ("elsewhere\\renamed copy.wav");
        moved.getParentDirectory().createDirectory();
        expect (wav.moveFileTo (moved));

        const auto reopen = [&]
        {
            rig.session = std::make_unique<SongSession> (rig.environment);
            rig.session->onStatusChanged = [&rig] (const SessionStatus& status) { rig.history.push_back (status); };
            rig.session->onSongOpened = [&rig] (const OpenSong&) { ++rig.opens; };
        };

        reopen();
        rig.session->openCached (key);
        expect (rig.session->openSong().has_value(), "the stems open without the original");

        if (! rig.session->openSong())
            return;

        expect (rig.session->openSong()->entry.isPlayable());
        expect (rig.originalSettled() && ! rig.session->openSong()->originalAvailable);
        expect (rig.session->openSong()->originalNote.contains ("not found"), rig.session->openSong()->originalNote);

        // A file with the same length but other content: refused after hashing.
        const auto impostor = writeWav (workRoot.child ("elsewhere\\impostor.wav"), 880.0);
        expectEquals (impostor.getSize(), moved.getSize());
        rig.session->locateOriginal (impostor);
        expect (rig.queue.pumpUntil ([&] { return rig.session->status().state == State::failed; }));
        expectEquals (rig.session->status().failureCode, juce::String ("locate_mismatch"));
        expect (! rig.session->openSong()->originalAvailable);

        // A file of another size: refused without reading it.
        rig.session->dismissFailure();
        rig.session->locateOriginal (writeWav (workRoot.child ("elsewhere\\longer.wav"), 247.0, 1.0));
        expect (rig.queue.pumpUntil ([&] { return rig.session->status().state == State::failed; }));
        expect (rig.session->status().detail.contains ("different size"), rig.session->status().detail);
        expectEquals (rig.session->status().failureCode, juce::String ("locate_mismatch"));
        expect (! rig.session->openSong()->originalAvailable);

        // A file that is gone: also a Locate failure, so the banner offers Locate again and not an import.
        rig.session->dismissFailure();
        rig.session->locateOriginal (workRoot.child ("elsewhere\\gone.wav"));
        expect (rig.queue.pumpUntil ([&] { return rig.session->status().state == State::failed; }));
        expectEquals (rig.session->status().failureCode, juce::String ("locate_mismatch"));

        // The real original, renamed and moved: accepted by its content.
        rig.session->dismissFailure();
        const auto opensBefore = rig.opens;
        rig.session->locateOriginal (moved);
        expect (rig.session->status().state == State::locating);
        expect (rig.queue.pumpUntil ([&] { return rig.session->openSong()->originalAvailable; }));
        expect (rig.session->openSong()->originalFile == moved);
        expectEquals (rig.opens, opensBefore + 1);
        expect (rig.session->status().headline.startsWith ("Original located"));

        // The location survives a restart.
        OriginalLocations reloaded (rig.paths.home.getChildFile ("originals.json"));
        expect (reloaded.find (key).has_value() && *reloaded.find (key) == moved);
        reopen();
        rig.session->openCached (key);
        expect (rig.originalSettled() && rig.session->openSong()->originalAvailable);

        beginTest ("A cache entry that is gone or unusable cannot be opened");
        rig.session->openCached ("0000-1");
        expect (rig.session->status().state == State::failed);
        expectEquals (rig.session->status().failureCode, juce::String ("cache_missing"));
    }

    //==========================================================================
    void runSlowOriginalLookup()
    {
        beginTest ("Setup: two prepared songs");
        Rig rig (*this, "publish");
        const auto first = writeWav (workRoot.child ("music\\slow first.wav"), 210.0);
        const auto second = writeWav (workRoot.child ("music\\slow second.wav"), 215.0);
        expect (rig.importAndPrepare (first));
        const auto firstKey = rig.session->openSong()->entry.key;
        expect (rig.importAndPrepare (second));
        const auto secondKey = rig.session->openSong()->entry.key;
        expect (rig.originalSettled());

        std::vector<OpenSong> resolved;

        // A session whose lookups hang until `lookup` is released.
        const auto restart = [&] (const test::HeldLookup& lookup)
        {
            resolved.clear();
            rig.opens = 0;
            rig.environment.originalSize = lookup.function();
            rig.session = std::make_unique<SongSession> (rig.environment);
            rig.session->onSongOpened = [&rig] (const OpenSong&) { ++rig.opens; };
            rig.session->onOriginalResolved = [&resolved] (const OpenSong& song) { resolved.push_back (song); };
        };
        const auto promptly = [this] (const juce::String& what, const std::function<void()>& action)
        {
            const auto before = juce::Time::getMillisecondCounterHiRes();
            action();
            expect (juce::Time::getMillisecondCounterHiRes() - before < 2000.0, what + " does not wait for the lookup");
        };
        const auto expectNothingMore = [&]
        {
            rig.queue.pumpUntil ([] { return false; }, 100);
            expect (resolved.empty(), "the stale answer is dropped");
        };

        beginTest ("A song opens while its original is still being looked for; found late, it is announced once");
        {
            test::HeldLookup lookup;
            restart (lookup);
            promptly ("opening", [&] { rig.session->openCached (firstKey); });
            expectEquals (rig.opens, 1);
            const auto& song = rig.session->openSong();
            expect (song && song->originalPending && ! song->originalAvailable && ! song->originalMissing());
            expect (rig.session->status().state == State::idle);
            expect (! rig.session->status().detail.contains ("not found"), rig.session->status().detail);

            lookup.release();
            expect (rig.originalSettled());
            expect (song->originalAvailable && song->originalFile == first);
            expectEquals (static_cast<int> (resolved.size()), 1);
            expectEquals (rig.opens, 1, "the song is not opened again");
        }

        beginTest ("An original found missing late is reported with its note");
        {
            const auto away = workRoot.child ("elsewhere\\slow first.wav");
            away.getParentDirectory().createDirectory();
            expect (first.moveFileTo (away));

            test::HeldLookup lookup;
            restart (lookup);
            rig.session->openCached (firstKey);
            lookup.release();
            expect (rig.originalSettled());
            expect (rig.session->openSong()->originalMissing());
            expectEquals (static_cast<int> (resolved.size()), 1);
            expect (resolved.front().originalNote.contains ("not found"), resolved.front().originalNote);
            expect (rig.session->status().detail.contains ("not found"), rig.session->status().detail);
            expect (away.moveFileTo (first));
        }

        beginTest ("Opening another song during a lookup is immediate and drops the first answer");
        {
            test::HeldLookup slow;
            restart (slow);
            rig.session->openCached (firstKey);
            promptly ("switching", [&] { rig.session->openCached (secondKey); });
            slow.release();
            expect (rig.originalSettled());
            rig.queue.pumpUntil ([] { return false; }, 100);
            expectEquals (static_cast<int> (resolved.size()), 1);
            expectEquals (resolved.front().entry.key, secondKey);
            expect (rig.session->openSong()->originalFile == second);
        }

        beginTest ("Closing the song, or destroying the session, during a lookup is immediate and drops the answer");
        for (const bool destroy : { true, false })
        {
            test::HeldLookup lookup;
            restart (lookup);
            rig.session->openCached (secondKey);
            promptly (destroy ? "destroying" : "closing",
                      [&]
                      {
                          if (destroy)
                              rig.session.reset();
                          else
                              rig.session->closeSong();
                      });

            if (! destroy)
                expect (rig.cache.deleteEntry (secondKey).wasOk(), "its cache entry can be deleted meanwhile");

            lookup.release();
            expectNothingMore();
        }

        beginTest ("An original located by hand wins over a lookup that answers later");
        {
            const auto copy = workRoot.child ("elsewhere\\my copy.wav");
            expect (first.copyFileTo (copy));

            test::HeldLookup lookup;
            restart (lookup);
            rig.session->openCached (firstKey);
            rig.session->locateOriginal (copy);
            expect (rig.queue.pumpUntil ([&] { return rig.session->openSong()->originalAvailable; }));
            lookup.release();
            expectNothingMore();
            expect (rig.session->openSong()->originalFile == copy);
            expect (! rig.session->openSong()->originalPending);
        }
    }

    //==========================================================================
    void runLookupRaces()
    {
        beginTest ("Opening, closing, switching, locating and restarting at random never lets a stale answer through");
        Rig rig (*this, "publish");
        const std::vector<juce::File> sources { writeWav (workRoot.child ("music\\race a.wav"), 220.0, 0.1),
                                                writeWav (workRoot.child ("music\\race b.wav"), 225.0, 0.1) };
        std::map<juce::String, juce::File> sourceOf; // by cache key
        std::vector<juce::String> keys;

        for (const auto& source : sources)
        {
            expect (rig.importAndPrepare (source));
            keys.push_back (rig.session->openSong()->entry.key);
            sourceOf[keys.back()] = source;
        }

        const auto copy = workRoot.child ("elsewhere\\race copy.wav");
        copy.getParentDirectory().createDirectory();
        expect (sources.front().copyFileTo (copy));

        // Answers take 0 to 60 ms (either side of the wait in openEntry), so they also overtake each other,
        // and every third one is "no such file".
        const auto calls = std::make_shared<std::atomic<int>> (0);
        rig.environment.originalSize = [calls] (const juce::File& file) -> std::optional<juce::int64>
        {
            const auto call = calls->fetch_add (1);
            std::this_thread::sleep_for (std::chrono::milliseconds (call * 37 % 61));
            return call % 3 == 2 ? std::nullopt : std::optional<juce::int64> (file.getSize());
        };

        // Every closure is delivered twice, as if each answer came in twice.
        rig.environment.dispatcher = [post = rig.queue.dispatcher()] (std::function<void()> work)
        {
            post (work);
            post (work);
        };

        juce::Random random (20261227);
        juce::String openKey; // what the callbacks may talk about; empty when nothing is open
        bool mayResolve = false;
        int resolvedCount = 0, unexpected = 0;

        const auto restart = [&]
        {
            rig.session.reset();
            openKey = {};
            mayResolve = false;
            rig.session = std::make_unique<SongSession> (rig.environment);
            rig.session->onSongOpened = [&] (const OpenSong& song)
            {
                openKey = song.entry.key;
                mayResolve = song.originalPending;
            };
            rig.session->onOriginalResolved = [&] (const OpenSong& song)
            {
                const bool right = mayResolve && song.entry.key == openKey && ! song.originalPending
                                && (! song.originalAvailable || song.originalFile == sourceOf[openKey]
                                    || (openKey == keys.front() && song.originalFile == copy));
                unexpected += right ? 0 : 1;
                mayResolve = false; // once per opening
                ++resolvedCount;
            };
        };

        restart();
        const auto rounds = juce::SystemStats::getEnvironmentVariable ("SNDS_HEAVY_TESTS", {}) == "1" ? 3000 : 150;

        for (int i = 0; i < rounds; ++i)
        {
            const auto action = random.nextInt (10);

            if (action < 5)
                rig.session->openCached (keys[static_cast<size_t> (random.nextInt (2))]);
            else if (action < 6)
                rig.session->closeSong();
            else if (action < 7)
                restart();
            else if (action < 8)
                rig.session->locateOriginal (copy); // right for one song, refused for the other
            else
                rig.queue.pumpUntil ([] { return false; }, random.nextInt (40));

            if (! rig.session->openSong())
                openKey = {};

            rig.queue.runQueued();
        }

        expectEquals (unexpected, 0, "every answer was for the song then open, once");
        expect (resolvedCount > 0, "some answers came late");

        expect (rig.queue.pumpUntil ([&] { return ! rig.session->status().isBusy(); }));
        rig.session->openCached (keys.back());
        expect (rig.originalSettled(), "the session still works");
    }

    //==========================================================================
    void runDestruction()
    {
        beginTest ("Destroying the session mid-prepare kills the worker and delivers nothing later");
        {
            Rig rig (*this, "hang");
            rig.session->importSong (writeWav (workRoot.child ("music\\destroy.wav"), 190.0));
            expect (rig.waitFor (State::awaitingArtwork));
            rig.session->provideArtwork (makeFallbackChoice ("destroy"));
            expect (rig.queue.pumpUntil ([&] { return rig.session->status().stage.startsWith ("Reading the audio"); }));

            const auto before = juce::Time::getMillisecondCounterHiRes();
            const auto calls = rig.history.size();
            rig.session.reset();
            expect (juce::Time::getMillisecondCounterHiRes() - before < 15000.0);

            rig.queue.pumpUntil ([] { return false; }, 100);
            expect (rig.history.size() == calls, "no status change after destruction");
        }
    }
};

SongSessionTests songSessionTests;

class AbandonableTaskTests final : public juce::UnitTest
{
public:
    AbandonableTaskTests()
        : juce::UnitTest ("Abandonable task", "snds")
    {
    }

    void runTest() override
    {
        const auto rounds = juce::SystemStats::getEnvironmentVariable ("SNDS_HEAVY_TESTS", {}) == "1" ? 20000 : 1000;

        beginTest ("The result arrives exactly once, from waitBriefly or from the callback");
        {
            test::DispatchQueue queue;
            int twice = 0, lost = 0;

            for (int i = 0; i < rounds; ++i)
            {
                int results = 0;
                AbandonableTask<int> task (
                    queue.dispatcher(), [i] { return spin (i % 50), 1; }, [&results] (int value) { results += value; });
                results += task.waitBriefly (i % 2).value_or (0);

                for (const auto start = juce::Time::getMillisecondCounter();
                     results == 0 && juce::Time::getMillisecondCounter() - start < 5000;)
                {
                    std::this_thread::yield();
                    queue.runQueued();
                }

                queue.runQueued();
                lost += results == 0 ? 1 : 0;
                twice += results > 1 ? 1 : 0;
            }

            expectEquals (lost, 0);
            expectEquals (twice, 0);
        }

        beginTest ("Once a task is destroyed neither its callback nor its dispatcher is used, whenever the work ends");
        {
            int late = 0;

            for (int i = 0; i < rounds; ++i)
            {
                // Destroyed right after the task: AddressSanitizer reports any later use.
                auto queue = std::make_unique<test::DispatchQueue>();
                bool destroyed = false;
                auto task = std::make_unique<AbandonableTask<int>> (
                    queue->dispatcher(), [i] { return spin (i % 50), 1; }, [&] (int) { late += destroyed ? 1 : 0; });
                spin (i * 7 % 50);
                task.reset();
                destroyed = true;
                queue->runQueued();
            }

            expectEquals (late, 0);
        }
    }

private:
    static void spin (int microseconds)
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds (microseconds);

        while (std::chrono::steady_clock::now() < end)
            std::this_thread::yield();
    }
};

AbandonableTaskTests abandonableTaskTests;
} // namespace
} // namespace snds
