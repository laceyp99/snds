#include "audio/FrameSource.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace snds::audio
{
CheckedInputStream::CheckedInputStream (std::unique_ptr<juce::InputStream> streamToUse)
    : stream (std::move (streamToUse)),
      length (stream->getTotalLength()),
      failed (length <= 0) // JUCE's answer for a file whose size it cannot ask for
{
}

bool CheckedInputStream::setPosition (juce::int64 position)
{
    const bool ok = stream->setPosition (position);
    failed = failed || ! ok;
    return ok;
}

int CheckedInputStream::read (void* destination, int bytes)
{
    const auto expected = std::min<juce::int64> (bytes, length - stream->getPosition());
    const auto count = stream->read (destination, bytes);
    failed = failed || count < expected;
    return count;
}

std::unique_ptr<juce::AudioFormatReader> openCheckedReader (const juce::File& file, juce::AudioFormatManager& formats)
{
    for (auto* format : formats)
    {
        if (! format->canHandleFile (file))
            continue;

        auto stream = file.createInputStream();

        if (stream == nullptr)
            return nullptr;

        auto* const checked = new CheckedInputStream (std::move (stream)); // the reader or createReaderFor() deletes it

        if (std::unique_ptr<juce::AudioFormatReader> reader (format->createReaderFor (checked, true));
            reader != nullptr)
            return checked->takeFailure() ? nullptr : std::move (reader); // half a header is not to be trusted
    }

    return nullptr;
}

ReaderFrameSource::ReaderFrameSource (std::unique_ptr<juce::AudioFormatReader> readerToUse,
                                      std::int64_t leadingFramesToSkip,
                                      std::int64_t usableFrames,
                                      std::function<std::unique_ptr<juce::AudioFormatReader>()> reopenToUse)
    : reader (std::move (readerToUse)),
      reopen (std::move (reopenToUse)),
      sampleRate (reader != nullptr ? static_cast<int> (reader->sampleRate) : 0),
      channels (reader != nullptr ? static_cast<int> (reader->numChannels) : 0),
      skip (std::max<std::int64_t> (0, leadingFramesToSkip))
{
    const auto decoded = reader != nullptr ? std::max<std::int64_t> (0, reader->lengthInSamples - skip) : 0;
    length = usableFrames >= 0 ? std::min (decoded, usableFrames) : decoded;
}

bool ReaderFrameSource::read (std::int64_t startFrame, float* const* destination, int numFrames)
{
    for (int channel = 0; channel < 2; ++channel)
        std::memset (destination[channel], 0, sizeof (float) * static_cast<size_t> (numFrames));

    if (reader == nullptr || channels < 1)
        return false;

    // Only the part that overlaps [0, length) is read; the rest stays zero.
    const auto first = std::max<std::int64_t> (startFrame, 0);
    const auto last = std::min<std::int64_t> (startFrame + numFrames, length);

    if (last <= first)
        return true;

    const auto offset = static_cast<int> (first - startFrame);
    const auto count = static_cast<int> (last - first);
    float* targets[2] = { destination[0] + offset, destination[1] + offset };

    // A reader with no stream of its own opens its file by itself, and is not to be replaced.
    if (lastReadFailed && reopen != nullptr && reader->input != nullptr)
    {
        auto fresh = reopen();

        if (fresh == nullptr || fresh->lengthInSamples != reader->lengthInSamples
            || fresh->sampleRate != reader->sampleRate || fresh->numChannels != reader->numChannels)
            return false;

        if (walkTo (*fresh, first) && readFrom (*fresh, targets, first, count))
        {
            reader = std::move (fresh);
            lastReadFailed = false;
            return true;
        }

        // Never the old reader: its MP3 decoder is out of place, and would give audio from elsewhere in the song.
        for (int channel = 0; channel < 2; ++channel)
            std::memset (destination[channel], 0, sizeof (float) * static_cast<size_t> (numFrames));

        return false;
    }

    lastReadFailed = ! readFrom (*reader, targets, first, count);
    return ! lastReadFailed;
}

bool ReaderFrameSource::walkTo (juce::AudioFormatReader& fresh, std::int64_t firstFrame)
{
    if (! fresh.getFormatName().startsWithIgnoreCase ("MP3"))
        return true;

    auto* const checked = dynamic_cast<CheckedInputStream*> (fresh.input);
    const auto end = skip + firstFrame;
    constexpr int blockFrames = 4096;
    constexpr int mostFailuresInARow = 8;
    std::vector<float> left (blockFrames), right (blockFrames);
    float* const scratch[2] = { left.data(), right.data() };
    int failuresInARow = 0;

    for (std::int64_t position = 0; position < end; position += blockFrames)
    {
        const auto count = static_cast<int> (std::min<std::int64_t> (blockFrames, end - position));
        const bool ok = fresh.read (scratch, std::min (channels, 2), position, count);

        if (checked != nullptr && checked->takeFailure())
            return false;

        // The decoder finds its way after a damaged frame, but never gets past a gap of more than 32 KB. Giving up
        // also leaves out a file with a long run of damaged frames that it could have passed. At the end of the file,
        // being short of audio is no failure: see readFrom().
        failuresInARow = ok ? 0 : failuresInARow + 1;

        if (failuresInARow >= mostFailuresInARow)
            return checked != nullptr && checked->isExhausted();
    }

    return true;
}

bool ReaderFrameSource::readFrom (juce::AudioFormatReader& from,
                                  float* const* destination,
                                  std::int64_t firstFrame,
                                  int numFrames)
{
    auto* const checked = dynamic_cast<CheckedInputStream*> (from.input);

    if (checked != nullptr)
        checked->takeFailure();

    bool ok = from.read (destination, std::min (channels, 2), skip + firstFrame, numFrames);

    // Being short of audio at the end of the file is no failure: JUCE only estimates the length of an MP3.
    if (checked != nullptr)
        ok = ! checked->takeFailure() && (ok || checked->isExhausted());

    if (channels == 1)
        std::memcpy (destination[1], destination[0], sizeof (float) * static_cast<size_t> (numFrames));

    return ok;
}

std::unique_ptr<ReaderFrameSource> openFrameSource (const juce::File& file,
                                                    juce::AudioFormatManager& formats,
                                                    juce::String& error,
                                                    std::int64_t leadingFramesToSkip,
                                                    std::int64_t usableFrames)
{
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));

    if (reader == nullptr || reader->sampleRate <= 0 || reader->numChannels < 1)
    {
        error = "Cannot read audio from " + file.getFullPathName();
        return nullptr;
    }

    return std::make_unique<ReaderFrameSource> (std::move (reader), leadingFramesToSkip, usableFrames);
}
} // namespace snds::audio
