#pragma once

#include "app/AsyncTask.h"
#include "audio/FrameSource.h"
#include "audio/PlaybackEngine.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_events/juce_events.h>

#include <atomic>
#include <functional>
#include <memory>

namespace snds
{
/** Plays a song file itself while its stems are being prepared ("Listen").

    It has an engine of its own, added to the device as a second callback while it plays, so the open song
    keeps its mix, playhead and engine. The two never play together: starting pauses the open song and waits
    for its fade-out, and playing the open song stops this.

    The song is the engine's Original, over silent stems: the engine reads that on a thread of its own, waits
    for it when it is late, and leaves the thread behind when a read hangs. The file closes when it returns.

    Message thread only, except the audio callback.
*/
class SongPreview final : private juce::AudioIODeviceCallback, private juce::Timer
{
public:
    /** Opens a file for playing; null if it cannot be read. `onFailure` is for when a later read has failed.
        Both are called on background threads that may outlive this object. */
    using Opener =
        std::function<std::unique_ptr<audio::FrameSource> (const juce::File&, std::function<void()> onFailure)>;
    static std::unique_ptr<audio::FrameSource> openSongFile (const juce::File& file, std::function<void()> onFailure);

    SongPreview (juce::AudioDeviceManager& manager, audio::PlaybackEngine& openSong, Opener opener = openSongFile);
    ~SongPreview() override;

    /** Called when listening starts or stops, for whatever reason, and when the note changes. */
    std::function<void()> onChanged { [] {} };

    void start (const juce::File& file);

    /** Fades out and lets go of the file. `why` becomes the note. */
    void stop (const juce::String& why = {});

    /** From start() until it stops, so also while the file is being opened. */
    bool isListening() const noexcept { return listening; }
    double getPositionSeconds() const noexcept { return listening ? engine.getPositionSeconds() : 0.0; }
    int getUnderrunCount() const noexcept { return engine.getUnderrunCount(); }

    /** For the user: that the file is waited for, or why listening ended early. Usually empty. */
    const juce::String& getNote() const noexcept { return note; }

private:
    void timerCallback() override;
    void play();
    void release();

    void audioDeviceIOCallbackWithContext (const float* const* input,
                                           int numInputChannels,
                                           float* const* output,
                                           int numOutputChannels,
                                           int numSamples,
                                           const juce::AudioIODeviceCallbackContext& context) override;
    void audioDeviceAboutToStart (juce::AudioIODevice* device) override;
    void audioDeviceStopped() override { engine.deviceStopped(); }
    void audioDeviceError (const juce::String&) override { engine.deviceStopped(); }

    juce::AudioDeviceManager& manager;
    audio::PlaybackEngine& openSong;
    const Opener opener;

    audio::PlaybackEngine engine;
    std::unique_ptr<AbandonableTask<std::unique_ptr<audio::FrameSource>>> opening;
    std::unique_ptr<audio::FrameSource> opened; // waits until nothing else sounds
    std::shared_ptr<std::atomic<bool>> readFailed;
    int ticksWithoutSound = 0;
    bool listening = false;
    juce::String note;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SongPreview)
};
} // namespace snds
