#include "ui/MainComponent.h"

#include "app/AppInfo.h"
#include "app/DiagnosticsExport.h"
#include "app/Logging.h"
#include "app/WindowAttention.h"
#include "ui/RecentList.h"
#include "ui/SongCard.h"
#include "ui/Theme.h"

namespace snds
{
namespace
{
constexpr int margin = 24;
constexpr int topBarHeight = 60;
constexpr int keyWidth = 84;
constexpr int songsWidth = 920;

juce::Font titleFont()
{
    return juce::Font (juce::FontOptions (15.0f).withKerningFactor (0.18f));
}

enum MenuItem
{
    menuSongs = 1,
    menuImport,
    menuCache,
    menuAudio,
    menuDiagnostics,
    menuResetMix,
    menuFullscreen
};
} // namespace

MainComponent::MainComponent (WorkerLocation location,
                              int timeoutMs,
                              std::optional<DataPaths> dataPaths,
                              Settings* appSettings,
                              AudioService* audioService)
    : workerLocation (std::move (location)),
      readinessTimeoutMs (timeoutMs),
      paths (std::move (dataPaths)),
      settings (appSettings),
      audio (audioService)
{
    readinessPanel.onRecheck = [this] { startReadinessCheck(); };
    menuButton.setTooltip ("Songs and import, song cache, audio settings, diagnostics, reset mix");
    menuButton.onClick = [this] { showMenu(); };
    addAndMakeVisible (menuButton);
    songInfoButton.setTooltip ("Song details: length, tempo, the original and how the visuals are drawn");
    songInfoButton.onClick = [this] { showSongCard(); };
    addChildComponent (songInfoButton);
    backButton.onClick = [this] { setSongsRequested (false); };
    addChildComponent (backButton);
    noticeBanner.onAction = [this] (RecoveryKind kind)
    {
        if (kind == RecoveryKind::dismiss)
        {
            noticeBanner.setReport (std::nullopt);
            resized();
        }
        else
        {
            handleRecovery (kind);
        }
    };
    noticeBanner.onPreferredHeightChanged = [this] { resized(); };
    addChildComponent (noticeBanner);
    transport.onRecovery = [this] (RecoveryKind kind) { handleRecovery (kind); };
    songPanel.onRendererFallback = [this] (const RendererFallbackInfo& info) { reportRendererFallback (info); };
    readinessPanel.onPreferredHeightChanged = [this] { resized(); };
    importPanel.onPreferredHeightChanged = [this] { resized(); };

    addChildComponent (readinessPanel);
    addChildComponent (importPanel);
    addChildComponent (songPanel); // behind the mix: its free middle passes clicks through to the speaker
    addChildComponent (transport);

    fxKey.setTitle ("Shared effects");
    fxKey.onClick = [this]
    {
        if (mixPanel != nullptr)
            mixPanel->setFxOpen (fxKey.getToggleState());

        updateFxKey();
    };
    addChildComponent (fxKey);

    if (audio != nullptr)
    {
        playback = std::make_unique<PlaybackController> (
            audio->engine(), &audio->devices(), messageThreadDispatcher(), &audio->mix());

        mixPanel = std::make_unique<MixPanel> (audio->mix());
        mixPanel->setController (playback.get());
        mixPanel->onLayoutChanged = [this]
        {
            resized();
            updateFxKey(); // its own Close may have shut the effects
        };
        mixPanel->onLimiterChanged = [this] { updateFxKey(); };
        mixPanel->onTempoChosen = [this] (double bpm, const juce::String& mode) { applyTempoOverride (bpm, mode); };
        mixPanel->onTempoCleared = [this] { clearTempoOverride(); };
        addChildComponent (*mixPanel);

        songPanel.setController (playback.get());
        transport.setController (playback.get());
        songPanel.setMixService (&audio->mix()); // the visuals read the newest processor's analysis
        preview = std::make_unique<SongPreview> (audio->devices().getManager(), audio->engine());
        preview->onChanged = [this] { importPanel.setListening (preview->isListening(), preview->getNote()); };
        importPanel.onListen = [this]
        {
            if (preview->isListening())
                preview->stop();
            else if (session != nullptr)
                preview->start (session->status().sourceFile);
        };
        audio->devices().onStatusChanged = [this] (const audio::DeviceStatus& device)
        {
            if (! device.isUsable())
                preview->stop();

            importPanel.setListenAllowed (device.isUsable());
            playback->deviceStatusChanged();
            transport.refresh();
            updateActionsAllowed();
        };
        playback->onChanged = [this]
        {
            carryOnListening();
            transport.refresh();
        };
        playback->onOriginalRejected = [this] (const juce::String& key, const juce::String& reason)
        {
            if (session != nullptr && session->rejectOriginal (key, reason))
            {
                songPanel.setOriginalUnavailable (reason);
                refreshSongCard();
            }
        };
        importPanel.setListenAllowed (audio->devices().getStatus().isUsable());
        playback->deviceStatusChanged(); // the device may have started before this window
    }

    importPanel.setForceCpu (settings != nullptr && settings->getForceCpu());
    importPanel.onForceCpuChanged = [this] (bool forceCpu)
    {
        if (settings == nullptr)
            return;

        settings->setForceCpu (forceCpu);

        if (const auto saved = settings->save(); saved.failed())
            logWarning ("Could not save settings: " + saved.getErrorMessage());
    };

    if (paths.has_value())
    {
        cache = std::make_unique<CacheStore> (*paths);
        cache->recoverReplacements();
        originals = std::make_unique<OriginalLocations> (paths->home.getChildFile ("originals.json"));

        SessionEnvironment environment;
        environment.paths = *paths;
        environment.worker = workerLocation;
        environment.cache = cache.get();
        environment.originals = originals.get();
        environment.forceCpu = [this] { return settings != nullptr && settings->getForceCpu(); };
        // Windows will not delete files the player has open: let go of a song before its cache entry goes.
        environment.beforeCacheRemoval = [this] (const juce::String& key)
        {
            if (playback != nullptr)
                playback->releaseSong (key);
        };

        session = std::make_unique<SongSession> (std::move (environment));
        session->onStatusChanged = [this] (const SessionStatus& status)
        {
            // A song that was just prepared is opened next, which takes over from the preview.
            if (preview != nullptr && status.state != SessionState::preparing && ! status.justPrepared)
                preview->stop();

            importPanel.setStatus (status);
            songPanel.setLocateEnabled (! status.isBusy());
            updateActionsAllowed();

            if (status.state == SessionState::failed)
                setSongsRequested (true); // the import area explains what went wrong

            // The artwork question needs the import area's full height, and the window does not
            // scroll: fold the worker details away so they cannot push it off the bottom.
            if (status.state == SessionState::awaitingArtwork)
                readinessPanel.setDetailsShown (false);

            if (status.justPrepared)
                requestWindowAttention (*this);
        };
        session->onSongOpened = [this] (const OpenSong& song)
        {
            recordRecent (song);
            if (cacheWindow != nullptr)
                cacheWindow->view().setOpenKey (song.entry.key);

            if (preview != nullptr)
            {
                listenedToSeconds =
                    preview->isListening() ? std::optional (preview->getPositionSeconds()) : std::nullopt;
                preview->stop();
            }

            songPanel.setSong (song);
            if (playback != nullptr)
                playback->setSong (song);

            if (mixPanel != nullptr)
                mixPanel->setSong (song); // after the player: a new song has just reset the mix to its tempo

            refreshLibrary();
            updateActionsAllowed();
            setSongsRequested (false); // straight to the player
            refreshSongCard();         // a Locate that just passed: an open card shows the original
        };

        session->onOriginalResolved = [this] (const OpenSong& song)
        {
            if (song.originalAvailable)
                recordRecent (song);

            songPanel.updateOriginal (song);

            if (playback != nullptr)
                playback->originalResolved (song);

            refreshLibrary();
            refreshSongCard();
        };

        session->onSongClosed = [this]
        {
            songPanel.setSong (std::nullopt);

            if (playback != nullptr)
                playback->setSong (std::nullopt);

            if (mixPanel != nullptr)
                mixPanel->setSong (std::nullopt);

            if (cacheWindow != nullptr)
                cacheWindow->view().setOpenKey ({});

            refreshLibrary();
            updateActionsAllowed();
            closeSongCard(); // nothing to describe
            resized();       // nothing open: the songs view
        };

        session->onBpmChanged = [this] (const OpenSong& song)
        {
            songPanel.setSong (song);

            if (mixPanel != nullptr)
                mixPanel->setSong (song);

            refreshLibrary();
        };

        importPanel.onImport = [this] { chooseSourceFile(); };
        importPanel.onCancel = [this] { session->cancel(); };
        importPanel.onPlay = [this]
        {
            if (playback != nullptr && playback->view().canPlay() && playback->view().state != PlaybackState::playing)
                playback->togglePlay();

            setSongsRequested (false);
        };
        importPanel.onRecovery = [this] (RecoveryKind kind) { handleRecovery (kind); };
        importPanel.onArtworkChosen = [this] (ArtworkChoice choice) { session->provideArtwork (std::move (choice)); };
        importPanel.onOpenItem = [this] (const LibraryItem& item) { openLibraryItem (item); };
        importPanel.onLocateItem = [this] (const LibraryItem& item) { locateLibraryItem (item); };
        importPanel.onRemoveItem = [this] (const LibraryItem& item) { removeLibraryItem (item); };
        songPanel.onLocateOriginal = [this] { chooseOriginalFile(); };

        startQuarantine();
        refreshLibrary();
    }
    else
    {
        SessionStatus unavailable;
        unavailable.state = SessionState::failed;
        unavailable.headline = "SNDS has no data folder.";
        unavailable.detail = "Neither SNDS_HOME nor LOCALAPPDATA is set, so songs cannot be stored.";
        importPanel.setStatus (unavailable);
    }

    updateFxKey();
    setSize (1200, 800);
    startReadinessCheck();
}

MainComponent::~MainComponent()
{
    if (verificationCancel != nullptr)
        verificationCancel->store (true);
    verificationTask.reset();
    // The dialog holds the device controller; close it first, then let go of the engine.
    if (audioSettingsDialog != nullptr)
        delete audioSettingsDialog.getComponent();

    if (cacheWindow != nullptr)
        delete cacheWindow.getComponent();

    if (audio != nullptr)
        audio->devices().onStatusChanged = nullptr;

    // Cancels a check in progress and kills the worker process of a running job.
    checker.reset();
    session.reset();
    preview.reset();
    playback.reset(); // unloads the engine, so no stream still has the song files open
    quarantineTask.reset();
    libraryTask.reset();
    cacheTask.reset();
    removalTask.reset();
    diagnosticsTask.reset();
}

void MainComponent::startQuarantine()
{
    // Nothing is running yet, so every job folder is abandoned; a job started later is protected
    // by its active mark even if this pass is still going.
    quarantineTask = std::make_unique<AsyncTask<QuarantineReport>> (
        messageThreadDispatcher(),
        [store = cache.get()] { return store->quarantineAbandonedJobs(); },
        [this] (QuarantineReport report)
        {
            if (report.foldersCleaned > 0 || report.skippedActive > 0 || report.problems.size() > 0)
                logInfo ("Quarantined " + juce::String (report.foldersCleaned) + " abandoned job folder(s), freed "
                         + juce::String (report.bytesFreed) + " bytes"
                         + (report.problems.isEmpty() ? "" : "; problems: ") + report.problems.joinIntoString ("; "));

            refreshLibrary();
        });
}

void MainComponent::refreshLibrary()
{
    if (cache == nullptr)
        return;

    if (libraryTask != nullptr)
    {
        libraryReloadPending = true;
        return;
    }

    // The original locations are read here (message thread); the disk work happens in the task.
    auto recents = settings != nullptr ? settings->getRecentSongs() : std::vector<RecentSong>();
    std::vector<juce::File> originalPaths;

    for (const auto& song : recents)
    {
        const auto known = originals != nullptr ? originals->find (song.key) : std::nullopt;
        originalPaths.push_back (known ? *known : juce::File (song.sourcePath));
    }

    // The task may outlive this window (an original can be on a share that no longer answers), so it
    // reads the cache through its own store.
    libraryTask = std::make_unique<AbandonableTask<std::vector<LibraryItem>>> (
        messageThreadDispatcher(),
        [dataPaths = *paths, recents = std::move (recents), originalPaths = std::move (originalPaths)]
        { return buildRecentItems (recents, originalPaths, CacheStore (dataPaths).listPlayableEntries()); },
        [this] (std::vector<LibraryItem> items)
        {
            libraryTask.reset();
            importPanel.setLibrary (std::move (items));

            if (std::exchange (libraryReloadPending, false))
                refreshLibrary();
        });
}

void MainComponent::updateActionsAllowed()
{
    updateCacheLock();
    const bool idle = session != nullptr && ! session->status().isBusy();
    importAllowed = idle && readiness.isReady();
    importPanel.setImportAllowed (importAllowed);
    importPanel.setOpenAllowed (idle);

    // Diagnostics describe an open song or a problem; with neither there is nothing to report.
    const bool songOpen = session != nullptr && session->openSong().has_value();
    const bool workerFailed = ! readiness.isReady() && readiness.state != Readiness::State::checking;
    const bool sessionFailed = session == nullptr || session->status().state == SessionState::failed;
    const auto deviceState =
        audio != nullptr ? audio->devices().getStatus().state : audio::DeviceStatus::State::running;
    const bool deviceFailed =
        deviceState == audio::DeviceStatus::State::lost || deviceState == audio::DeviceStatus::State::failed;
    diagnosticsAvailable = songOpen || workerFailed || sessionFailed || deviceFailed;
}

void MainComponent::chooseSourceFile()
{
    chooser = std::make_unique<juce::FileChooser> ("Choose a song", juce::File(), "*.wav;*.mp3");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [safe = juce::Component::SafePointer<MainComponent> (this)] (const juce::FileChooser& fc)
                          {
                              if (safe != nullptr && safe->session != nullptr && fc.getResult() != juce::File())
                              {
                                  safe->setSongsRequested (true); // the progress is in the songs view
                                  safe->session->importSong (fc.getResult());
                              }
                          });
}

void MainComponent::chooseOriginalFile()
{
    if (session == nullptr || ! session->openSong())
        return;

    const auto& open = session->openSong();

    chooser = std::make_unique<juce::FileChooser> (
        "Locate " + open->song().source.fileName, open->originalFile.getParentDirectory(), "*.wav;*.mp3");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [safe = juce::Component::SafePointer<MainComponent> (this)] (const juce::FileChooser& fc)
                          {
                              if (safe != nullptr && safe->session != nullptr && fc.getResult() != juce::File())
                                  safe->session->locateOriginal (fc.getResult());
                          });
}

/** The song that was listened to while it was prepared plays on once its stems are loaded. */
void MainComponent::carryOnListening()
{
    const auto view = playback->view();

    if (! listenedToSeconds || (view.state == PlaybackState::preparing && view.deviceUsable()))
        return;

    const auto seconds = *std::exchange (listenedToSeconds, std::nullopt);

    // Not if its stems failed to load, the device went away, or it is over: play() would start it again.
    if (view.canPlay() && seconds < view.durationSeconds)
    {
        playback->seekToFraction (seconds / view.durationSeconds);
        playback->play();
    }
}

void MainComponent::recordRecent (const OpenSong& song)
{
    if (settings == nullptr)
        return;

    auto list = settings->getRecentSongs();
    const auto& metadata = song.song();
    const auto earlier = recent::find (list, song.entry.key);

    // Keep the last place the original was seen when this open could not find it.
    const auto path = song.originalAvailable ? song.originalFile.getFullPathName()
                    : earlier                ? earlier->sourcePath
                                             : metadata.source.path;

    settings->setRecentSongs (
        recent::withRecorded (std::move (list), { song.entry.key, metadata.source.fileName, path }));

    if (const auto saved = settings->save(); saved.failed())
        logWarning ("Could not save recent songs: " + saved.getErrorMessage());
}

void MainComponent::openLibraryItem (const LibraryItem& item)
{
    if (session == nullptr)
        return;

    // A valid prepared copy always opens as it is; only a song without one is prepared again.
    if (item.opensFromCache())
        session->openCached (item.key);
    else
        session->importSong (juce::File (item.sourcePath));
}

void MainComponent::locateLibraryItem (const LibraryItem& item)
{
    chooser = std::make_unique<juce::FileChooser> (
        "Locate " + item.title, juce::File (item.sourcePath).getParentDirectory(), "*.wav;*.mp3");
    chooser->launchAsync (
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe = juce::Component::SafePointer<MainComponent> (this), item] (const juce::FileChooser& fc)
        {
            if (safe == nullptr || safe->session == nullptr || fc.getResult() == juce::File())
                return;

            auto& session = *safe->session;

            if (! item.opensFromCache())
                return session.importSong (fc.getResult());

            // Prepared already: open it, then let the session check that this file is its original.
            if (! session.openSong() || session.openSong()->entry.key != item.key)
                session.openCached (item.key);

            if (session.openSong() && session.openSong()->entry.key == item.key)
                session.locateOriginal (fc.getResult());
        });
}

void MainComponent::removeLibraryItem (const LibraryItem& item)
{
    if (settings == nullptr)
        return;

    settings->setRecentSongs (recent::without (settings->getRecentSongs(), item.key));

    if (const auto saved = settings->save(); saved.failed())
        logWarning ("Could not save recent songs: " + saved.getErrorMessage());

    refreshLibrary();
}

void MainComponent::openCachedSong (const juce::String& key)
{
    if (session != nullptr)
        session->openCached (key);
}

// What only the running app knows is gathered here; the export reads the rest from disk.
DiagnosticsInput MainComponent::gatherDiagnosticsInput() const
{
    DiagnosticsInput input;
    input.paths = paths;
    input.worker = workerLocation;
    input.readiness = readiness;
    // The visuals start with a song; before that their detail line only says "starting".
    if (session != nullptr && session->openSong())
        input.rendererStatus = songPanel.getVisualsDetail();

    if (settings != nullptr)
    {
        input.forceCpu = settings->getForceCpu();
        input.customAudioDevice = settings->getAudioDeviceState().isNotEmpty();
        input.recentSongCount = settings->getRecentSongs().size();
    }

    if (audio != nullptr)
        input.device = audio->devices().getStatus();

    return input;
}

void MainComponent::writeDiagnostics (const DiagnosticsInput& input,
                                      const juce::File& file,
                                      juce::Time when,
                                      std::function<void (const juce::Result&)> done)
{
    diagnosticsTask = std::make_unique<AsyncTask<juce::Result>> (
        messageThreadDispatcher(),
        [input, file, when] { return writeDiagnosticsZip (input, PathRedactor::fromEnvironment(), file, when); },
        [safe = juce::Component::SafePointer<MainComponent> (this), file, done = std::move (done)] (juce::Result result)
        {
            if (safe == nullptr)
                return;

            safe->diagnosticsTask.reset();
            safe->showDiagnosticsResult (file, result, ! done);

            if (done)
                done (result);
        });
}

void MainComponent::exportDiagnosticsTo (const juce::File& file, std::function<void (const juce::Result&)> done)
{
    if (diagnosticsTask != nullptr)
        return;

    writeDiagnostics (gatherDiagnosticsInput(), file, juce::Time::getCurrentTime(), std::move (done));
}

void MainComponent::exportDiagnostics()
{
    if (diagnosticsTask != nullptr)
        return;

    const auto input = gatherDiagnosticsInput();
    const auto now = juce::Time::getCurrentTime();
    const auto suggested =
        juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile (diagnosticsFileName (now));

    chooser = std::make_unique<juce::FileChooser> ("Save diagnostics", suggested, "*.zip");
    chooser->launchAsync (
        juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
            | juce::FileBrowserComponent::warnAboutOverwriting,
        [safe = juce::Component::SafePointer<MainComponent> (this), input, now] (const juce::FileChooser& fc)
        {
            if (safe != nullptr && fc.getResult() != juce::File())
                safe->writeDiagnostics (input, fc.getResult().withFileExtension ("zip"), now, {});
        });
}

void MainComponent::showDiagnosticsResult (const juce::File& file, const juce::Result& result, bool reveal)
{
    ErrorReport report;
    report.area = FailureArea::environment;
    report.severity = result.wasOk() ? Severity::info : Severity::error;
    report.code = result.wasOk() ? "diagnostics_saved" : "diagnostics_failed";
    report.message =
        result.wasOk() ? "Diagnostics saved to " + file.getFullPathName() + "." : "The diagnostics could not be saved.";
    report.guidance = result.wasOk() ? "Attach the zip to a bug report. Your user folder name is replaced in it, "
                                       "and no song audio is included."
                                     : result.getErrorMessage();
    report.actions.push_back ({ RecoveryKind::dismiss, "Dismiss" });
    noticeBanner.setReport (report);
    resized();

    logInfo (report.message + (result.wasOk() ? "" : " " + result.getErrorMessage()));

    if (result.wasOk() && reveal)
        file.revealToUser();
}

void MainComponent::showCacheWindow()
{
    if (cache == nullptr || session == nullptr)
        return;

    if (cacheWindow != nullptr)
    {
        cacheWindow->toFront (true);
        return;
    }

    auto* window = new CacheWindow();
    auto& view = window->view();
    view.onOpen = [this, safe = juce::Component::SafePointer<CacheWindow> (window)] (const juce::String& key)
    {
        // Close the window after this click has been handled, then open the song.
        juce::MessageManager::callAsync (
            [this, safe, key]
            {
                if (safe != nullptr)
                    delete safe.getComponent();

                if (session != nullptr)
                    session->openCached (key);
            });
    };
    view.onDelete = [this] (const juce::String& key) { removeFromCache (key); };
    view.onVerify = [this] (const juce::String& key) { verifyCachedSong (key); };
    view.onClearAll = [this] { removeFromCache (std::nullopt); };

    if (session->openSong())
        view.setOpenKey (session->openSong()->entry.key);

    window->centreAroundComponent (this, window->getWidth(), window->getHeight());
    window->setVisible (true);
    window->toFront (true);
    cacheWindow = window;
    updateCacheLock();
    refreshCache();
}

void MainComponent::updateCacheLock()
{
    if (cacheWindow == nullptr || session == nullptr)
        return;

    const auto reason = verificationTask != nullptr ? "Verifying prepared audio..."
                      : removalTask != nullptr      ? "Deleting..."
                      : session->status().isBusy()
                          ? "A song is being prepared or opened. Songs can be opened or deleted when that is done."
                          : "";
    cacheWindow->view().setLocked (verificationTask != nullptr || removalTask != nullptr || session->status().isBusy(),
                                   reason);
}

void MainComponent::verifyCachedSong (const juce::String& key)
{
    if (cache == nullptr || session == nullptr || session->status().isBusy() || verificationTask != nullptr
        || removalTask != nullptr)
        return;

    verificationCancel = std::make_shared<std::atomic<bool>> (false);
    verificationTask = std::make_unique<AsyncTask<CacheVerification>> (
        messageThreadDispatcher(),
        [store = cache.get(), key, flag = verificationCancel]
        { return store->verifyEntry (key, [flag] { return flag->load(); }); },
        [this] (CacheVerification result)
        {
            verificationTask.reset();
            verificationCancel.reset();
            if (cacheWindow != nullptr)
                cacheWindow->view().showMessage (result.message, ! result.ok);
            updateCacheLock();
        });
    if (cacheWindow != nullptr)
        cacheWindow->view().showMessage ("Checking every stem. Playback remains available; no files are changed.",
                                         false);
    updateCacheLock();
}

void MainComponent::refreshCache()
{
    if (cache == nullptr || cacheWindow == nullptr)
        return;

    if (cacheTask != nullptr)
    {
        cacheReloadPending = true;
        return;
    }

    cacheTask = std::make_unique<AsyncTask<CacheOverview>> (
        messageThreadDispatcher(),
        [store = cache.get()] { return readCacheOverview (*store); },
        [this] (CacheOverview overview)
        {
            cacheTask.reset();

            if (cacheWindow != nullptr)
                cacheWindow->view().setOverview (std::move (overview));

            if (std::exchange (cacheReloadPending, false))
                refreshCache();
        });
}

void MainComponent::removeFromCache (std::optional<juce::String> key)
{
    if (cache == nullptr || session == nullptr || session->status().isBusy() || removalTask != nullptr
        || verificationTask != nullptr)
        return;

    // Windows will not delete files the player has open: close the song first, which lets go of its
    // stems, artwork and visuals. Clearing the cache closes whatever is open.
    if (session->openSong() && (! key || *key == session->openSong()->entry.key))
        session->closeSong();

    removalTask = std::make_unique<AsyncTask<juce::Result>> (
        messageThreadDispatcher(),
        [store = cache.get(), key] { return key ? store->deleteEntry (*key) : store->clearAll(); },
        [this, key] (juce::Result result)
        {
            removalTask.reset();
            logInfo (key ? "Deleted cache entry " + *key + ": " + (result.wasOk() ? "ok" : result.getErrorMessage())
                         : juce::String ("Cleared the cache: ") + (result.wasOk() ? "ok" : result.getErrorMessage()));

            if (cacheWindow != nullptr)
                cacheWindow->view().showMessage (result.wasOk() ? (key ? "Deleted." : "The cache is empty.")
                                                                : result.getErrorMessage(),
                                                 result.failed());

            updateCacheLock();
            refreshCache();
            refreshLibrary();
        });

    updateCacheLock();
}

void MainComponent::showAudioSettings()
{
    if (audio == nullptr)
        return;

    if (audioSettingsDialog != nullptr)
        audioSettingsDialog->toFront (true);
    else
        audioSettingsDialog = showAudioSettingsDialog (audio->devices(), this);
}

void MainComponent::startReadinessCheck()
{
    if (checker != nullptr && readiness.state == Readiness::State::checking)
        return;

    readiness = {};
    readinessPanel.setReadiness (readiness);
    updateActionsAllowed();
    repaint();

    logInfo ("Checking worker readiness: " + workerLocation.pythonExecutable().getFullPathName() + " ("
             + workerLocation.source + ")");

    checker.reset();
    checker = std::make_unique<ReadinessChecker> (
        workerLocation,
        readinessTimeoutMs,
        [safeThis = juce::Component::SafePointer<MainComponent> (this)] (const Readiness& result)
        {
            juce::MessageManager::callAsync (
                [safeThis, result]
                {
                    if (safeThis != nullptr)
                        safeThis->readinessFinished (result);
                });
        });
}

void MainComponent::readinessFinished (const Readiness& result)
{
    readiness = result;
    readinessPanel.setReadiness (result);
    updateActionsAllowed();
    repaint();

    const auto summary = "Worker readiness: " + Readiness::stateName (result.state) + ": " + result.headline;

    if (result.isReady())
        logInfo (summary + "\n" + result.details);
    else
        logWarning (summary + "\n" + result.details);

    if (onReadinessChanged != nullptr)
        onReadinessChanged (result);
}

bool MainComponent::hasOpenSong() const
{
    return session != nullptr && session->openSong().has_value();
}

bool MainComponent::isSongsViewShown() const
{
    return songsRequested || ! hasOpenSong();
}

void MainComponent::setSongsRequested (bool requested)
{
    songsRequested = requested;

    if (requested)
        closeSongCard(); // the songs view hides the card's (i), for example after a failed Locate

    resized();
}

void MainComponent::updateFxKey()
{
    // Ink while the effects panel is open; a red dot while the limiter works (even with it closed).
    const bool limiting = mixPanel != nullptr && mixPanel->master().isLimiterLit();
    fxKey.setEnabled (mixPanel != nullptr);
    fxKey.setToggleState (mixPanel != nullptr && mixPanel->isFxOpen(), juce::dontSendNotification);
    fxKey.setAlert (limiting);
    fxKey.setTooltip (limiting ? "The limiter is working: open the effects to lower the master or the sends"
                               : "Reverb, delay, tempo and the master: open or close the effects");
}

void MainComponent::showSongCard()
{
    if (! hasOpenSong())
        return;

    auto card = std::make_unique<SongCard> (*session->openSong(), songPanel.getVisualsDetail());
    card->onLocateOriginal = [this] { chooseOriginalFile(); };

    // On the desktop (no parent), so the card can lie over the speaker's GL surface.
    songCardBox = &juce::CallOutBox::launchAsynchronously (std::move (card), songInfoButton.getScreenBounds(), nullptr);
}

bool MainComponent::closeSongCard()
{
    if (songCardBox == nullptr)
        return false;

    // Esc or a click outside can already have ended it; it is deleted a message later.
    const bool wasOpen = songCardBox->isCurrentlyModal();

    // Hidden now; it goes on the next message.
    songCardBox->setVisible (false);
    songCardBox->dismiss();
    songCardBox = nullptr;
    return wasOpen;
}

void MainComponent::refreshSongCard()
{
    // The card copies the details when it opens, so replace it.
    if (closeSongCard() && ! isSongsViewShown())
        showSongCard();
}

void MainComponent::showMenu()
{
    const bool songOpen = hasOpenSong();
    const bool songsShown = isSongsViewShown();

    juce::PopupMenu menu;
    menu.addItem (menuSongs, songsShown && songOpen ? "Back to the player" : "Songs and import", songOpen);
    menu.addItem (menuImport, "Import song...", session != nullptr && importAllowed);
    menu.addSeparator();
    menu.addItem (menuCache, "Song cache...", cache != nullptr);
    menu.addItem (menuAudio, "Audio settings...", audio != nullptr);
    menu.addItem (menuDiagnostics, "Export diagnostics...", diagnosticsAvailable);
    menu.addSeparator();
    menu.addItem (menuResetMix, "Reset mix...", mixPanel != nullptr && songOpen);
    menu.addItem (menuFullscreen, "Fullscreen visuals", songOpen);

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&menuButton),
                        [safe = juce::Component::SafePointer<MainComponent> (this)] (int chosen)
                        {
                            if (safe == nullptr)
                                return;

                            switch (chosen)
                            {
                                case menuSongs:
                                    safe->setSongsRequested (! safe->isSongsViewShown());
                                    break;
                                case menuImport:
                                    safe->chooseSourceFile();
                                    break;
                                case menuCache:
                                    safe->showCacheWindow();
                                    break;
                                case menuAudio:
                                    safe->showAudioSettings();
                                    break;
                                case menuDiagnostics:
                                    safe->exportDiagnostics();
                                    break;
                                case menuResetMix:
                                    if (safe->mixPanel != nullptr)
                                        safe->mixPanel->requestResetMix();
                                    break;
                                case menuFullscreen:
                                    safe->songPanel.enterFullscreen();
                                    break;
                                default:
                                    break;
                            }
                        });
}

void MainComponent::paint (juce::Graphics& g)
{
    // The room: a wall, and a floor the speaker stands on.
    g.fillAll (theme::wall);
    g.setColour (theme::floor);
    g.fillRect (0, floorY, getWidth(), getHeight() - floorY);

    auto bar = topBar;
    // The wordmark, the version and the song's name share one baseline, so they read as one line
    // whatever their sizes.
    const auto wordmark = juce::Font (juce::FontOptions (19.0f, juce::Font::bold).withKerningFactor (0.32f));
    const auto versionFont = juce::Font (juce::FontOptions (12.0f));
    const auto baseline =
        static_cast<float> (topBar.getCentreY()) + (wordmark.getAscent() - wordmark.getDescent()) * 0.5f;

    const auto wordmarkWidth = juce::GlyphArrangement::getStringWidth (wordmark, appinfo::name);
    g.setColour (theme::ink);
    g.setFont (wordmark);
    g.drawSingleLineText (appinfo::name, bar.getX(), juce::roundToInt (baseline));
    g.setColour (theme::inkMuted);
    g.setFont (versionFont);
    g.drawSingleLineText (
        "v" + appinfo::version(), bar.getX() + juce::roundToInt (wordmarkWidth) + 8, juce::roundToInt (baseline));

    if (titleText.isNotEmpty())
    {
        g.setColour (theme::ink);
        g.setFont (titleFont());
        g.drawSingleLineText (titleText, titleX, juce::roundToInt (baseline));
    }

    theme::paintPlate (g, bottomPlate.toFloat());
}

bool MainComponent::keyPressed (const juce::KeyPress& key)
{
    if (key.isKeyCode (juce::KeyPress::escapeKey) && mixPanel != nullptr && mixPanel->closePanels())
        return true;

    return false;
}

void MainComponent::resized()
{
    auto bounds = getLocalBounds();
    topBar = bounds.removeFromTop (topBarHeight).reduced (margin, 0);
    auto bar = topBar;
    menuButton.setBounds (bar.removeFromRight (38).withSizeKeepingCentre (38, 38));

    // The song's name, centred together with its (i), shortened to fit between the sides.
    titleText = {};

    if (hasOpenSong())
    {
        constexpr int infoSize = 24;
        const auto font = titleFont();
        auto title = juce::File::createFileWithoutCheckingPath (session->openSong()->song().source.fileName)
                         .getFileNameWithoutExtension()
                         .toUpperCase();
        const auto room = static_cast<float> (juce::jmax (0, getWidth() - 2 * 260 - infoSize - 8));

        while (title.isNotEmpty() && juce::GlyphArrangement::getStringWidth (font, title) > room)
            title = title.dropLastCharacters (2) + juce::String::fromUTF8 ("\xe2\x80\xa6"); // ends in an ellipsis

        titleText = title;
        const auto width = juce::roundToInt (juce::GlyphArrangement::getStringWidth (font, title));
        titleX = topBar.getCentreX() - (width + 8 + infoSize) / 2;
        songInfoButton.setBounds (titleX + width + 8, topBar.getCentreY() - infoSize / 2, infoSize, infoSize);
    }

    songInfoButton.setVisible (titleText.isNotEmpty());

    const bool songsView = isSongsViewShown();
    backButton.setVisible (songsView && hasOpenSong());

    if (backButton.isVisible())
    {
        bar.removeFromRight (10);
        backButton.setBounds (bar.removeFromRight (160).withSizeKeepingCentre (160, 30));
    }

    bounds = bounds.reduced (margin, 0).withTrimmedBottom (18);

    if (noticeBanner.isVisible())
    {
        noticeBanner.setBounds (bounds.removeFromTop (noticeBanner.getPreferredHeight()));
        bounds.removeFromTop (12);
    }

    readinessPanel.setVisible (songsView);
    importPanel.setVisible (songsView);
    songPanel.setVisible (! songsView);
    transport.setVisible (! songsView);
    fxKey.setVisible (! songsView);

    if (mixPanel != nullptr)
        mixPanel->setVisible (! songsView);

    if (songsView)
    {
        bottomPlate = {};
        auto column = bounds.withSizeKeepingCentre (juce::jmin (bounds.getWidth(), songsWidth), bounds.getHeight());
        readinessPanel.setBounds (column.removeFromTop (readinessPanel.getPreferredHeight()));
        column.removeFromTop (12);
        importPanel.setBounds (column);
        floorY = juce::roundToInt (static_cast<float> (getHeight()) * 0.78f);
        repaint();
        return;
    }

    bottomPlate = bounds.removeFromBottom (TransportBar::preferredHeight + 20);
    bounds.removeFromBottom (14);

    auto inner = bottomPlate.reduced (18, 10);
    fxKey.setBounds (inner.removeFromRight (keyWidth).withSizeKeepingCentre (keyWidth, 36));
    inner.removeFromRight (10);
    transport.setBounds (inner);

    auto centre = bounds;

    if (mixPanel != nullptr)
    {
        mixPanel->setBounds (bounds);
        centre = mixPanel->getCentreArea() + mixPanel->getPosition();
    }

    songPanel.setBounds (centre);

    if (mixPanel != nullptr) // a floating mix panel may lie over the speaker
        songPanel.setCoveredArea (mixPanel->getOverlayBounds() + mixPanel->getPosition() - songPanel.getPosition());

    // The floor meets the wall a little above the speaker's feet.
    const auto cabinet = songPanel.getCabinetBounds() + songPanel.getPosition();
    floorY = cabinet.isEmpty() ? bottomPlate.getY() - 40 : cabinet.getBottom() - cabinet.getHeight() / 8;
    repaint();
}

void MainComponent::reportRendererFallback (const RendererFallbackInfo& info)
{
    const auto report = reportFromRenderer (info);
    logWarning ("Renderer: " + report.toText());
    noticeBanner.setReport (report);
    resized();
}

void MainComponent::handleRecovery (RecoveryKind kind)
{
    switch (kind)
    {
        case RecoveryKind::recheck:
            startReadinessCheck();
            break;
        case RecoveryKind::retry:
            if (session != nullptr)
                session->retry();
            break;
        case RecoveryKind::retryOnCpu:
            if (session != nullptr)
                session->retryOnCpu();
            break;
        case RecoveryKind::chooseAnotherFile:
            chooseSourceFile();
            break;
        case RecoveryKind::locateOriginal:
            chooseOriginalFile();
            break;
        case RecoveryKind::openAudioSettings:
            showAudioSettings();
            break;
        case RecoveryKind::reconnectDevice:
            if (audio != nullptr)
                audio->devices().reconnect();
            break;
        case RecoveryKind::openLogs:
            if (paths.has_value())
                paths->logsDirectory().revealToUser();
            break;
        case RecoveryKind::exportDiagnostics:
            exportDiagnostics();
            break;
        case RecoveryKind::dismiss:
            if (session != nullptr)
                session->dismissFailure();
            break;
    }
}

void MainComponent::applyTempoOverride (double bpm, const juce::String& mode)
{
    if (session == nullptr)
        return;

    SongMetadata::BpmOverride entry;
    entry.value = bpm;
    entry.mode = mode;

    if (const auto saved = session->setBpmOverride (entry); saved.failed())
    {
        logWarning ("Could not store the tempo: " + saved.getErrorMessage());
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                                "The tempo was not saved",
                                                "It is in use for now, but " + saved.getErrorMessage());
    }
}

void MainComponent::clearTempoOverride()
{
    if (session == nullptr || ! session->openSong())
        return;

    if (const auto saved = session->setBpmOverride (std::nullopt); saved.failed())
    {
        logWarning ("Could not clear the tempo: " + saved.getErrorMessage());
        return;
    }

    if (audio != nullptr) // the tempo the song would have had: detected, else the default
        audio->mix().parameters().set (dsp::GlobalControl::tempoBpm,
                                       static_cast<float> (session->openSong()->song().effectiveBpm()));
}
} // namespace snds
