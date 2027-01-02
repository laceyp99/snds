#include "app/PlaybackController.h"

#include "app/Logging.h"
#include "audio/FrameSource.h"
#include "model/SourceFingerprint.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <mutex>

namespace snds
{
struct PlaybackController::Prepared
{
    juce::String key;
    std::int64_t frames = 0;
    int sampleRate = 0;
    std::int64_t keepFrame = 0;
    std::array<std::unique_ptr<audio::FrameSource>, 4> stems;
    std::unique_ptr<audio::FrameSource> original; // set if its check passed before there was a device
    juce::String error;                           // set when the stems cannot be played
};

namespace
{
/** Opens one stem and checks it against song.json. Returns null with `error` set on a problem. */
std::unique_ptr<audio::FrameSource> openStem (const OpenSong& song,
                                              int index,
                                              juce::AudioFormatManager& formats,
                                              juce::String& error)
{
    const auto& metadata = song.song();
    const auto& stem = metadata.stems[static_cast<size_t> (index)];
    const auto file = song.entry.directory.getChildFile (stem.file);

    // A cut-short file keeps its full-length header, so only its size shows the damage. Packages from
    // before stems recorded a size (sizeBytes 0) skip this; Verify still reads every sample.
    if (stem.sizeBytes > 0 && file.getSize() != stem.sizeBytes)
    {
        logWarning (stem.file + " is " + juce::String (file.getSize()) + " bytes; it was "
                    + juce::String (stem.sizeBytes) + " when the song was prepared.");
        error = stem.file + " is damaged.";
        return nullptr;
    }

    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));

    if (reader == nullptr)
    {
        error = stem.file + " cannot be read.";
        return nullptr;
    }

    if (static_cast<int> (reader->sampleRate) != metadata.source.sampleRate || reader->numChannels != 2)
    {
        error = stem.file + " is " + juce::String (reader->sampleRate) + " Hz with "
              + juce::String (reader->numChannels) + " channel(s); the song needs "
              + juce::String (metadata.source.sampleRate) + " Hz stereo.";
        return nullptr;
    }

    if (reader->lengthInSamples != metadata.source.frames)
    {
        error = stem.file + " has " + juce::String (reader->lengthInSamples) + " frames; the song has "
              + juce::String (metadata.source.frames) + ".";
        return nullptr;
    }

    return std::make_unique<audio::ReaderFrameSource> (std::move (reader));
}

std::shared_ptr<PlaybackController::Prepared> prepare (const OpenSong& song, std::int64_t keepFrame)
{
    auto prepared = std::make_shared<PlaybackController::Prepared>();
    const auto& metadata = song.song();
    prepared->key = song.entry.key;
    prepared->frames = metadata.source.frames;
    prepared->sampleRate = metadata.source.sampleRate;
    prepared->keepFrame = keepFrame;

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();

    for (int i = 0; i < 4; ++i)
    {
        prepared->stems[static_cast<size_t> (i)] = openStem (song, i, formats, prepared->error);

        if (prepared->stems[static_cast<size_t> (i)] == nullptr)
            return prepared;
    }

    return prepared;
}
} // namespace

//==============================================================================
/** Checks one song's original, content and alignment, on a background thread.

    The original may be on slow or stalled storage, where a read cannot be interrupted, so nothing waits
    for the thread: destroying the check abandons it. By then it holds no file of the song's package, its
    result is dropped, and it ends when the read in progress returns.
*/
class PlaybackController::OriginalCheck
{
public:
    struct Result
    {
        OriginalAvailability availability;
        std::unique_ptr<audio::FrameSource> source; // set when available
        juce::String summary;                       // for the log
        bool rejected = false;                      // the file is not the song's original, or cannot be read
    };

    OriginalCheck (const Dispatcher& dispatcher, OpenSong song, std::function<void (Result)> done);
    ~OriginalCheck();

private:
    struct Work;

    const std::shared_ptr<Work> work;
    AbandonableTask<Result> task;
};

/** All the thread uses; it may outlive the check. */
struct PlaybackController::OriginalCheck::Work
{
    explicit Work (OpenSong songToCheck)
        : song (std::move (songToCheck))
    {
    }

    /** Waits at most for a read of a stem, which is a local file. */
    void closeStems()
    {
        const std::lock_guard lock (mutex);

        for (auto& stem : stems)
            stem.file.reset();
    }

    /** The check's own copy of a stem. Every use is under the mutex, so closeStems() can close the file. */
    struct Stem final : audio::FrameSource
    {
        int getSampleRate() const noexcept override { return owner->song.song().source.sampleRate; }
        std::int64_t getLengthInFrames() const noexcept override { return owner->song.song().source.frames; }

        bool read (std::int64_t startFrame, float* const* destination, int numFrames) override
        {
            const std::lock_guard lock (owner->mutex);

            if (file != nullptr)
                return file->read (startFrame, destination, numFrames);

            for (int channel = 0; channel < 2; ++channel)
                juce::FloatVectorOperations::clear (destination[channel], numFrames);

            return false;
        }

        Work* owner = nullptr;
        std::unique_ptr<audio::FrameSource> file;
    };

    static Result refused (OriginalAvailability::Kind kind,
                           const juce::String& reason,
                           const juce::String& summary = {})
    {
        return { { kind, reason }, nullptr, summary };
    }

    Result run()
    {
        using Kind = OriginalAvailability::Kind;
        const auto& source = song.song().source;
        const auto isCancelled = [this] { return cancelled.load(); };

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();

        {
            const std::lock_guard lock (mutex);

            for (int i = 0; i < 4; ++i)
            {
                if (cancelled)
                    return {};

                auto& stem = stems[static_cast<size_t> (i)];
                juce::String error;
                stem.owner = this;
                stem.file = openStem (song, i, formats, error);

                if (stem.file == nullptr)
                    return refused (Kind::unusable, error);
            }
        }

        const auto identity = computeFingerprint (song.originalFile, {}, isCancelled);

        if (cancelled)
            return {};

        if (! identity.ok() || ! (identity.fingerprint == SourceFingerprint { source.sha256, source.sizeBytes }))
        {
            auto result =
                refused (Kind::unusable,
                         identity.ok() ? juce::String ("The original does not match the cached source content.")
                                       : identity.error);
            result.rejected = true;
            return result;
        }

        auto plan = audio::planOriginal (song.originalFile,
                                         source.container,
                                         formats,
                                         source.frames,
                                         source.sampleRate,
                                         { &stems[0], &stems[1], &stems[2], &stems[3] },
                                         isCancelled);

        if (plan.usable)
            return { { Kind::available, {} }, std::move (plan.source), plan.summary };

        // The original matched the cached source byte for byte above, so a measured mismatch points at the stems.
        return refused (plan.measured.measurable ? Kind::misaligned : Kind::unusable, plan.reason, plan.summary);
    }

    const OpenSong song;
    std::atomic<bool> cancelled { false };
    std::mutex mutex; // guards the stem files; never held while the original is read
    std::array<Stem, 4> stems;
};

PlaybackController::OriginalCheck::OriginalCheck (const Dispatcher& dispatcher,
                                                  OpenSong song,
                                                  std::function<void (Result)> done)
    : work (std::make_shared<Work> (std::move (song))),
      task (
          dispatcher,
          [work = work]
          {
              auto result = work->run();
              work->closeStems();
              return result;
          },
          std::move (done))
{
}

PlaybackController::OriginalCheck::~OriginalCheck()
{
    work->cancelled = true;
    work->closeStems();
}

//==============================================================================
PlaybackController::PlaybackController (audio::PlaybackEngine& engineToUse,
                                        audio::AudioDeviceController* deviceController,
                                        Dispatcher dispatcherToUse,
                                        MixService* mix)
    : engine (engineToUse),
      devices (deviceController),
      dispatcher (std::move (dispatcherToUse)),
      mixService (mix)
{
}

PlaybackController::~PlaybackController()
{
    cancelPreparing();
    engine.unload();
}

void PlaybackController::announce()
{
    if (onChanged != nullptr)
        onChanged();
}

void PlaybackController::cancelPreparing()
{
    task.reset();          // waits for the stems to open: local files, a few milliseconds
    originalCheck.reset(); // does not wait: the original's storage may be slow or gone
    uncheckedOriginal.reset();
    originalPending = false;
}

void PlaybackController::setSong (const std::optional<OpenSong>& song)
{
    cancelPreparing();
    waiting.reset();

    if (! song.has_value())
    {
        engine.unload();
        if (mixService != nullptr)
            mixService->endSong();
        engineHasSong = false;
        startedSinceLoad = false;
        songKey = {};
        failure = {};
        originalAvailability = {};
        loadState = PlaybackState::unloaded;
        announce();
        return;
    }

    // Locating the original of the open song continues it. Anything else, including opening the
    // same song again from the library, starts it over from the default mix.
    const bool sameSong = song->originalJustLocated && engineHasSong && songKey == song->entry.key;
    const auto keepFrame = sameSong ? engine.getPositionFrames() : 0;

    if (! sameSong)
    {
        engine.unload(); // a different song: stop and release the old files at once
        engineHasSong = false;
        startedSinceLoad = false;

        // Every newly opened song starts from the default mix, at its own tempo.
        if (mixService != nullptr)
            mixService->beginSong (song->song().effectiveBpm());
    }

    songKey = song->entry.key;
    startPreparing (*song, keepFrame);
}

void PlaybackController::startPreparing (const OpenSong& song, std::int64_t keepFrame)
{
    loadState = PlaybackState::preparing;
    failure = {};
    originalPending = song.originalPending;
    setOriginal (song);
    announce();

    task = std::make_unique<AsyncTask<std::shared_ptr<Prepared>>> (
        dispatcher,
        [song, keepFrame] { return prepare (song, keepFrame); },
        [this] (std::shared_ptr<Prepared> prepared) { preparingFinished (std::move (prepared)); });
}

/** Notes what is known about the original, and that it needs checking if it was found. */
void PlaybackController::setOriginal (const OpenSong& song)
{
    originalAvailability = { song.originalMissing() ? OriginalAvailability::Kind::missing
                                                    : OriginalAvailability::Kind::checking,
                             song.originalNote };

    if (song.originalAvailable)
        uncheckedOriginal = song;
}

void PlaybackController::originalResolved (const OpenSong& song)
{
    if (! originalPending || songKey != song.entry.key)
        return;

    originalPending = false;
    setOriginal (song);

    if (task == nullptr) // else the check starts when the stems are open
        startOriginalCheck();

    announce();
}

void PlaybackController::startOriginalCheck()
{
    if (! uncheckedOriginal)
        return;

    auto song = *std::exchange (uncheckedOriginal, std::nullopt);
    const auto fileName = song.song().source.fileName;
    originalCheck = std::make_unique<OriginalCheck> (
        dispatcher,
        std::move (song),
        [this, fileName] (OriginalCheck::Result result)
        {
            if (result.summary.isNotEmpty())
                logInfo ("Original A/B for " + fileName + ": " + result.summary);

            if (! result.availability.isAvailable())
                logWarning ("Original A/B disabled for " + fileName + ": " + result.availability.reason);

            originalChecked (std::move (result.availability), std::move (result.source), result.rejected);
        });
}

void PlaybackController::preparingFinished (std::shared_ptr<Prepared> prepared)
{
    task.reset();

    if (prepared->key != songKey)
        return;

    if (prepared->error.isNotEmpty())
    {
        logWarning ("Cannot play " + songKey + ": " + prepared->error);
        engine.unload();
        if (mixService != nullptr)
            mixService->endSong();
        engineHasSong = false;
        cancelPreparing(); // the original is of no use without the stems
        failure = prepared->error;
        originalAvailability = {};
        loadState = PlaybackState::failed;
        announce();
        return;
    }

    startOriginalCheck();
    waiting = std::move (prepared);
    loadWhenPossible();
}

void PlaybackController::originalChecked (OriginalAvailability availability,
                                          std::unique_ptr<audio::FrameSource> source,
                                          bool rejected)
{
    originalCheck.reset();
    originalAvailability = std::move (availability);

    if (originalAvailability.isAvailable())
    {
        if (waiting != nullptr)
            waiting->original = std::move (source); // no device yet: it is loaded together with the stems
        else if (! engine.attachOriginal (std::move (source)))
            originalAvailability = { OriginalAvailability::Kind::unusable,
                                     "The audio engine could not load the original." };
    }

    if (rejected && onOriginalRejected)
        onOriginalRejected (songKey, originalAvailability.reason);

    announce();
}

void PlaybackController::loadWhenPossible()
{
    if (waiting == nullptr)
        return;

    if (engine.getDeviceSampleRate() <= 0.0)
    {
        announce(); // prepared, waiting for an audio device
        return;
    }

    audio::PlaybackSources sources;
    sources.sampleRate = waiting->sampleRate;
    sources.lengthFrames = waiting->frames;
    sources.stems = std::move (waiting->stems);
    sources.original = std::move (waiting->original);
    const auto keepFrame = waiting->keepFrame;
    waiting.reset();

    if (! engine.load (std::move (sources), keepFrame))
    {
        failure = "The audio engine could not load this song.";
        logWarning (failure);
        cancelPreparing(); // the original is of no use without the stems
        engineHasSong = false;
        loadState = PlaybackState::failed;
        originalAvailability = {};
        announce();
        return;
    }

    engineHasSong = true;
    loadState = PlaybackState::ready;
    startedSinceLoad = false;
    announce();
}

void PlaybackController::releaseSong (const juce::String& key)
{
    if (songKey != key)
        return;

    cancelPreparing();
    waiting.reset();
    engine.unload();
    if (mixService != nullptr)
        mixService->endSong();
    engineHasSong = false;
    startedSinceLoad = false;
    songKey = {};
    failure = {};
    originalAvailability = {};
    loadState = PlaybackState::unloaded;
    announce();
}

void PlaybackController::deviceStatusChanged()
{
    if (waiting != nullptr)
        loadWhenPossible();

    announce();
}

//==============================================================================
void PlaybackController::play()
{
    if (! view().canPlay())
        return;

    engine.play();
    startedSinceLoad = true;
    announce();
}

void PlaybackController::pause()
{
    engine.pause();
    announce();
}

void PlaybackController::togglePlay()
{
    if (engine.isPlaying())
        pause();
    else
        play();
}

void PlaybackController::stop()
{
    if (! engineHasSong)
        return;

    engine.stop();
    startedSinceLoad = false;
    announce();
}

void PlaybackController::seekToFraction (double fraction)
{
    if (engineHasSong)
        engine.seek (static_cast<std::int64_t> (juce::jlimit (0.0, 1.0, fraction)
                                                * static_cast<double> (engine.getLengthFrames())));
}

void PlaybackController::setLooping (bool shouldLoop)
{
    engine.setLooping (shouldLoop);
    announce();
}

void PlaybackController::setOriginalSelected (bool shouldPlayOriginal)
{
    if (engineHasSong && originalAvailability.isAvailable())
        engine.setOriginalSelected (shouldPlayOriginal);

    announce();
}

PlaybackView PlaybackController::view() const
{
    PlaybackView v;
    v.original = originalAvailability;
    v.looping = engine.isLooping();

    if (devices != nullptr)
        v.device = devices->getStatus();
    else
        v.device.state = engine.getDeviceSampleRate() > 0.0 ? audio::DeviceStatus::State::running
                                                            : audio::DeviceStatus::State::notStarted;

    if (loadState == PlaybackState::preparing)
    {
        v.state = PlaybackState::preparing;
        v.message = waiting != nullptr ? "Waiting for an audio device." : juce::String();
        return v;
    }

    if (loadState == PlaybackState::failed)
    {
        v.state = PlaybackState::failed;
        v.message = failure;
        return v;
    }

    if (! engineHasSong)
        return v;

    v.originalSelected = engine.isOriginalSelected();
    v.stemsStandIn = engine.isStemMixStandingIn();
    v.buffering = engine.isBuffering();
    v.underruns = engine.getUnderrunCount();
    v.durationSeconds = engine.getDurationSeconds();
    v.positionSeconds = engine.getPositionSeconds();
    v.fraction = v.durationSeconds > 0.0 ? juce::jlimit (0.0, 1.0, v.positionSeconds / v.durationSeconds) : 0.0;

    if (engine.isPlaying() || engine.isAudible())
        v.state = PlaybackState::playing;
    else
        v.state = (startedSinceLoad || engine.getPositionFrames() > 0) ? PlaybackState::paused : PlaybackState::ready;

    return v;
}
} // namespace snds
