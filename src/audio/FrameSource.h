#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

namespace snds::audio
{
/** A random-access, stereo, float source of audio at one sample rate. Everything the playback
    engine streams (stems and original) is a FrameSource, so tests can supply synthetic signals.

    read() is called from one thread at a time (the prefetch thread), never from the audio
    callback. It may block on disk.
*/
class FrameSource
{
public:
    virtual ~FrameSource() = default;

    virtual int getSampleRate() const noexcept = 0;

    /** Frames the source really has; reads past this are zero-filled. */
    virtual std::int64_t getLengthInFrames() const noexcept = 0;

    /** Writes `numFrames` frames of two channels starting at `startFrame`. Frames outside
        [0, length) are zeros. Returns false if the data could not be read (the destination is
        then zero-filled so the stream stays aligned). */
    virtual bool read (std::int64_t startFrame, float* const* destination, int numFrames) = 0;
};

/** Passes reads on and notes those that gave less than the stream still holds. JUCE's readers do not look: they
    hand out silence for the missing bytes and report success. */
class CheckedInputStream final : public juce::InputStream
{
public:
    explicit CheckedInputStream (std::unique_ptr<juce::InputStream> stream);

    /** Whether a read has failed since the last call. */
    bool takeFailure() noexcept { return std::exchange (failed, false); }

    juce::int64 getTotalLength() override { return length; }
    juce::int64 getPosition() override { return stream->getPosition(); }

    /** Also after a failure: JUCE's MP3 decoder looks for its next frame, reading on and on, until this is true. */
    bool isExhausted() override { return failed || stream->getPosition() >= length; }

    bool setPosition (juce::int64 position) override;
    int read (void* destination, int bytes) override;

private:
    const std::unique_ptr<juce::InputStream> stream;
    const juce::int64 length;
    bool failed;
};

/** Opens a file like AudioFormatManager::createReaderFor(), through a CheckedInputStream. Returns null if it
    cannot be read. */
std::unique_ptr<juce::AudioFormatReader> openCheckedReader (const juce::File& file, juce::AudioFormatManager& formats);

/** Reads a WAV or MP3 through a JUCE AudioFormatReader. Mono is duplicated to both channels;
    channels beyond the second are ignored.

    `leadingFramesToSkip` drops that many decoded frames from the start (decoder delay of an
    MP3 whose decoder does not trim it); `usableFrames` (when >= 0) caps the length.

    With a reader from openCheckedReader(), read() also returns false for data that is missing.
    `reopen` gives a new reader of the same file, for the read after a failed one: a handle to a share that
    went away stays dead, and JUCE's MP3 decoder is out of place after a gap. It is not used for a reader
    whose `input` is null: that one has to recover by itself.
*/
class ReaderFrameSource final : public FrameSource
{
public:
    explicit ReaderFrameSource (std::unique_ptr<juce::AudioFormatReader> reader,
                                std::int64_t leadingFramesToSkip = 0,
                                std::int64_t usableFrames = -1,
                                std::function<std::unique_ptr<juce::AudioFormatReader>()> reopen = {});

    int getSampleRate() const noexcept override { return sampleRate; }
    std::int64_t getLengthInFrames() const noexcept override { return length; }
    bool read (std::int64_t startFrame, float* const* destination, int numFrames) override;

    int getSourceChannelCount() const noexcept { return channels; }

private:
    /** Takes a new MP3 reader to a frame by decoding everything before it, which JUCE does anyway. Sent there
        directly, it comes in one MP3 frame late at multiples of 1152 samples, and seconds early if a frame on
        the way is damaged. Other formats need no walk. */
    bool walkTo (juce::AudioFormatReader& fresh, float* const* scratch, std::int64_t firstFrame, int scratchFrames);
    bool readFrom (juce::AudioFormatReader& from, float* const* destination, std::int64_t firstFrame, int numFrames);

    std::unique_ptr<juce::AudioFormatReader> reader;
    std::function<std::unique_ptr<juce::AudioFormatReader>()> reopen;
    bool lastReadFailed = false;
    int sampleRate = 0;
    int channels = 0;
    std::int64_t skip = 0;
    std::int64_t length = 0;
};

/** Opens a WAV or MP3 as a FrameSource. Returns null (with `error` set) if it cannot be read. */
std::unique_ptr<ReaderFrameSource> openFrameSource (const juce::File& file,
                                                    juce::AudioFormatManager& formats,
                                                    juce::String& error,
                                                    std::int64_t leadingFramesToSkip = 0,
                                                    std::int64_t usableFrames = -1);
} // namespace snds::audio
