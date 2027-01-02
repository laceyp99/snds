#include "app/SongPreview.h"

#include "app/Logging.h"

namespace snds
{
namespace
{
constexpr int tickMs = 20;
constexpr int waitingTicks = 1000 / tickMs; // how long nothing may come before the user is told

/** Stands in for each of the engine's stems; the song is its Original. */
class SilentSource final : public audio::FrameSource
{
public:
    explicit SilentSource (int rate)
        : sampleRate (rate)
    {
    }

    int getSampleRate() const noexcept override { return sampleRate; }
    std::int64_t getLengthInFrames() const noexcept override { return 0; }

    bool read (std::int64_t, float* const* destination, int numFrames) override
    {
        for (int channel = 0; channel < 2; ++channel)
            juce::FloatVectorOperations::clear (destination[channel], numFrames);

        return true;
    }

private:
    const int sampleRate;
};
} // namespace

//==============================================================================
std::unique_ptr<audio::FrameSource> SongPreview::openSongFile (const juce::File& file, std::function<void()> onFailure)
{
    auto stream = file.createInputStream();

    if (stream == nullptr)
        return nullptr;

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    // Like audio::openCheckedReader(), with a buffer: JUCE reads a WAV 5.6 KB at a time, too little for a slow share.
    std::unique_ptr<juce::AudioFormatReader> reader (
        formats.createReaderFor (std::make_unique<audio::CheckedInputStream> (
            std::make_unique<juce::BufferedInputStream> (stream.release(), 128 * 1024, true))));

    if (reader == nullptr || reader->sampleRate <= 0 || reader->numChannels < 1)
        return nullptr;

    // It is asked for a new reader after a failed read. There is none: that is where listening ends.
    return std::make_unique<audio::ReaderFrameSource> (std::move (reader),
                                                       0,
                                                       -1,
                                                       [onFailure = std::move (onFailure)]
                                                       {
                                                           onFailure();
                                                           return nullptr;
                                                       });
}

SongPreview::SongPreview (juce::AudioDeviceManager& deviceManager,
                          audio::PlaybackEngine& openSongEngine,
                          Opener openerToUse)
    : manager (deviceManager),
      openSong (openSongEngine),
      opener (std::move (openerToUse))
{
}

SongPreview::~SongPreview()
{
    onChanged = [] {};
    stop();
    release(); // now, without the fade
}

void SongPreview::start (const juce::File& file)
{
    stop();
    openSong.pause();
    listening = true;
    note = {};
    ticksWithoutSound = 0;
    readFailed = std::make_shared<std::atomic<bool>> (false);
    opening = std::make_unique<AbandonableTask<std::unique_ptr<audio::FrameSource>>> (
        messageThreadDispatcher(),
        [open = opener, file, failed = readFailed] { return open (file, [failed] { failed->store (true); }); },
        [this] (std::unique_ptr<audio::FrameSource> source)
        {
            opening.reset();

            if (source == nullptr)
                return stop ("The song file could not be read, so it cannot be played yet.");

            opened = std::move (source);
            timerCallback();
        });
    startTimer (tickMs);

    onChanged();
}

void SongPreview::stop (const juce::String& why)
{
    if (! listening)
        return;

    listening = false;
    note = why;
    opening.reset();
    opened.reset();
    engine.pause(); // fades out; the timer then unloads it

    if (why.isNotEmpty())
        logWarning ("Listen: " + why);

    onChanged();
}

void SongPreview::timerCallback()
{
    if (opened != nullptr && ! openSong.isAudible() && ! engine.isAudible())
        play();

    if (listening && *readFailed)
        stop ("The song file could not be read any further.");
    else if (listening && (opening != nullptr || opened != nullptr ? openSong.isPlaying() : ! engine.isPlaying()))
        stop(); // the song ended, the device stopped, or the open song was played

    if (! listening)
    {
        if (! engine.isAudible())
            release();

        return;
    }

    ticksWithoutSound = opening != nullptr || engine.isBuffering() ? ticksWithoutSound + 1 : 0;

    if (const bool waiting = ticksWithoutSound > waitingTicks; waiting != note.isNotEmpty())
    {
        note = waiting ? "Waiting for the song file..." : "";
        onChanged();
    }
}

void SongPreview::play()
{
    release(); // an earlier song that has just faded out
    startTimer (tickMs);

    if (manager.getCurrentAudioDevice() == nullptr)
        return stop ("There is no working audio output.");

    manager.addAudioCallback (this); // prepares the engine for the device

    audio::PlaybackSources sources;
    sources.sampleRate = opened->getSampleRate();
    sources.lengthFrames = opened->getLengthInFrames();
    sources.original = std::move (opened);

    for (auto& stem : sources.stems)
        stem = std::make_unique<SilentSource> (sources.sampleRate);

    if (engine.load (std::move (sources)))
    {
        engine.setOriginalSelected (true); // before play(), which then waits for it and starts at its first frame
        engine.play();
    }
}

void SongPreview::release()
{
    stopTimer();
    manager.removeAudioCallback (this);
    engine.unload(); // waits at most 50 ms for a read that hangs
}

//==============================================================================
void SongPreview::audioDeviceIOCallbackWithContext (const float* const*,
                                                    int,
                                                    float* const* output,
                                                    int numOutputChannels,
                                                    int numSamples,
                                                    const juce::AudioIODeviceCallbackContext&)
{
    // The open song was played: fade out in the same block as it fades in.
    if (openSong.isPlaying())
        engine.setPlaying (false);

    engine.process (output, numOutputChannels, numSamples);
}

void SongPreview::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    engine.prepare (device->getCurrentSampleRate(), std::max (1, device->getCurrentBufferSizeSamples()));
}
} // namespace snds
