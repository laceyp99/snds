#include "audio/IndexedMp3Reader.h"

#include "audio/Mp3Gapless.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>

namespace snds::audio
{
namespace
{
// Large enough that a slow share's delay per read is small next to the transfer itself.
constexpr int scanBlockBytes = 256 * 1024;

// Header, checksum and the start of the side information: all that is read of a frame.
constexpr std::size_t frameLeadBytes = 8;

/** Bytes between the start of a frame and its main data (the coded audio). */
int mainDataOffset (const Mp3FrameHeader& header)
{
    return 4 + (header.crc ? 2 : 0) + header.sideInfoBytes;
}

/** main_data_begin: how many bytes of earlier frames' main data this frame starts with. */
int reservoirUse (const Mp3FrameHeader& header, const std::uint8_t* frame)
{
    const auto* sideInfo = frame + (header.crc ? 6 : 4);
    return header.mpeg1 ? (sideInfo[0] << 1) | (sideInfo[1] >> 7) : sideInfo[0];
}

/** Whether JUCE takes this frame for a Xing/Info tag and skips it. It ignores the checksum. */
bool isInfoFrame (const Mp3FrameHeader& header, const std::uint8_t* frame, std::size_t size)
{
    const auto tag = static_cast<std::size_t> (4 + header.sideInfoBytes);
    return tag + 4 <= size && (std::memcmp (frame + tag, "Xing", 4) == 0 || std::memcmp (frame + tag, "Info", 4) == 0);
}

/** `prefix`, then `source` from `start` to its end. Sets `failed` when `source` cannot be read. */
class SplicedStream final : public juce::InputStream
{
public:
    SplicedStream (juce::MemoryBlock prefixToUse,
                   juce::InputStream& sourceToUse,
                   juce::int64 startInSource,
                   juce::int64 sourceBytes,
                   bool& failedToUse)
        : prefix (std::move (prefixToUse)),
          source (sourceToUse),
          failed (failedToUse),
          sourceOffset (startInSource - static_cast<juce::int64> (prefix.getSize())),
          length (sourceBytes - sourceOffset)
    {
    }

    juce::int64 getTotalLength() override { return length; }
    juce::int64 getPosition() override { return position; }

    // A failed read ends the stream for good. JUCE's decoder looks for a frame until the stream is
    // exhausted, and one that carried on after a gap would be a frame out.
    bool isExhausted() override { return failed || position >= length; }

    bool setPosition (juce::int64 newPosition) override
    {
        position = juce::jlimit<juce::int64> (0, length, newPosition);
        return true;
    }

    int read (void* destination, int bytes) override
    {
        if (failed)
            return 0;

        const auto prefixBytes = static_cast<juce::int64> (prefix.getSize());
        const auto fromPrefix = static_cast<int> (juce::jlimit<juce::int64> (0, bytes, prefixBytes - position));

        if (fromPrefix > 0)
            std::memcpy (destination, prefix.begin() + position, static_cast<std::size_t> (fromPrefix));

        position += fromPrefix;
        const auto wanted = static_cast<int> (std::min<juce::int64> (bytes - fromPrefix, length - position));

        if (wanted <= 0)
            return fromPrefix;

        const auto got = source.setPosition (sourceOffset + position)
                           ? source.read (static_cast<char*> (destination) + fromPrefix, wanted)
                           : 0;
        failed = got < wanted;
        position += std::max (0, got);
        return fromPrefix + std::max (0, got);
    }

private:
    const juce::MemoryBlock prefix;
    juce::InputStream& source;
    bool& failed;
    const juce::int64 sourceOffset;
    const juce::int64 length;
    juce::int64 position = 0;
};
} // namespace

IndexedMp3Reader::IndexedMp3Reader (const juce::AudioFormatReader& juceReader, OpenStream openStreamToUse)
    : juce::AudioFormatReader (nullptr, juceReader.getFormatName()),
      openStream (std::move (openStreamToUse)),
      sourceBytes (juceReader.input->getTotalLength()),
      samplesPerFrame (juceReader.sampleRate >= 32000.0 ? 1152 : 576) // MPEG-1 : MPEG-2 and 2.5
{
    sampleRate = juceReader.sampleRate;
    bitsPerSample = juceReader.bitsPerSample;
    lengthInSamples = juceReader.lengthInSamples;
    numChannels = juceReader.numChannels;
    usesFloatingPointData = juceReader.usesFloatingPointData;
}

IndexedMp3Reader::~IndexedMp3Reader() = default;

bool IndexedMp3Reader::readSamples (
    int* const* destination, int numDestinationChannels, int destinationOffset, juce::int64 startSample, int numSamples)
{
    bool ok = openSource() && ((current != nullptr && startSample == nextSample) || seek (startSample));

    if (ok)
    {
        ok = current->readSamples (
            destination, numDestinationChannels, destinationOffset, startSample - currentOrigin, numSamples);
        nextSample = startSample + numSamples;

        // JUCE's reader hands out silence for data that it could not read.
        if (! sourceFailed)
        {
            if (ok)
                return true;

            // The decoder's position is unknown now: the next read finds its place again. Being short of audio
            // at the end of the file is no failure, as JUCE only estimates the length.
            return std::exchange (current, nullptr)->input->isExhausted();
        }
    }

    for (int channel = 0; channel < numDestinationChannels; ++channel)
        if (destination[channel] != nullptr)
            std::fill_n (destination[channel] + destinationOffset, numSamples, 0);

    current = nullptr;
    return false;
}

/** Makes `source` ready to read, opening it anew after a failure. */
bool IndexedMp3Reader::openSource()
{
    if (source != nullptr && ! sourceFailed)
        return true;

    current = nullptr;
    decoder.reset();
    fallback.reset();
    source = openStream();
    sourceFailed = source == nullptr || source->getTotalLength() != sourceBytes;
    return ! sourceFailed;
}

std::unique_ptr<juce::AudioFormatReader> IndexedMp3Reader::openDecoder (juce::MemoryBlock prefix,
                                                                        juce::int64 startInSource)
{
    auto stream =
        std::make_unique<SplicedStream> (std::move (prefix), *source, startInSource, sourceBytes, sourceFailed);
    return std::unique_ptr<juce::AudioFormatReader> (juce::MP3AudioFormat().createReaderFor (stream.release(), true));
}

bool IndexedMp3Reader::seek (juce::int64 sample)
{
    current = nullptr;
    decoder.reset();

    // One frame further than the target may need: silentFrames is only known after the first scan.
    if (! indexThrough (static_cast<std::size_t> (sample / samplesPerFrame + 1)))
        return false;

    const auto target = static_cast<std::size_t> (sample / samplesPerFrame + silentFrames);

    if (target < frameStarts.size() && ! openDecoderBefore (target))
        return false;

    usingFallback = decoder == nullptr;

    if (usingFallback)
    {
        if (fallback == nullptr)
            fallback = openDecoder ({}, 0);

        if (fallback == nullptr || sourceFailed)
            return false;

        current = fallback.get();
        currentOrigin = 0;
        return true;
    }

    std::array<std::array<int, 1152>, 2> discarded;
    int* const channels[2] = { discarded[0].data(), discarded[1].data() };

    for (auto position = currentOrigin; position < sample;)
    {
        const auto count = static_cast<int> (std::min<juce::int64> (1152, sample - position));

        if (! decoder->readSamples (channels, static_cast<int> (numChannels), 0, position - currentOrigin, count))
            return false;

        position += count;
    }

    current = decoder.get();
    return true;
}

/** Extends the list until it holds `frame` or cannot grow. False only if the file cannot be read. */
bool IndexedMp3Reader::indexThrough (std::size_t frame)
{
    while (! indexEnded && frame >= frameStarts.size())
        if (! indexBlock())
            return false;

    return true;
}

/** Adds the next block of the file to the list, or ends it. False only if the file cannot be read. */
bool IndexedMp3Reader::indexBlock()
{
    if (scanPosition < 0)
    {
        // Where JUCE starts looking: after an ID3v2 tag, not counting a footer.
        std::array<std::uint8_t, 10> tag {};

        if (sourceBytes < static_cast<juce::int64> (tag.size()))
        {
            indexEnded = true;
            return true;
        }

        if (! readAt (0, tag.data(), static_cast<int> (tag.size())))
            return false;

        const bool isTag = std::memcmp (tag.data(), "ID3", 3) == 0 && tag[4] != 0xFF
                        && ((tag[6] | tag[7] | tag[8] | tag[9]) & 0x80) == 0;
        scanPosition = isTag ? 10 + ((tag[6] << 21) | (tag[7] << 14) | (tag[8] << 7) | tag[9]) : 0;
    }

    const auto bytes = std::min<juce::int64> (scanBlockBytes, sourceBytes - scanPosition);

    if (bytes < static_cast<juce::int64> (frameLeadBytes))
    {
        indexEnded = true;
        return true;
    }

    std::vector<std::uint8_t> block (static_cast<std::size_t> (bytes));

    if (! readAt (scanPosition, block.data(), static_cast<int> (bytes)))
        return false;

    addFrames (block.data(), block.size());
    return true;
}

/** Adds the frames that start in `bytes`, which begin at scanPosition. */
void IndexedMp3Reader::addFrames (const std::uint8_t* bytes, std::size_t size)
{
    const auto blockStart = scanPosition;

    for (std::size_t at = 0; at + frameLeadBytes <= size; at = static_cast<std::size_t> (scanPosition - blockStart))
    {
        const auto* frame = bytes + at;
        const auto header = parseMp3FrameHeader (frame);
        const bool reservedEmphasis = (frame[3] & 3) == 2; // JUCE does not accept such a header

        if (! header.valid || reservedEmphasis || header.sampleRate != static_cast<int> (sampleRate)
            || header.channels != static_cast<int> (numChannels)
            || scanPosition > std::numeric_limits<std::uint32_t>::max())
        {
            indexEnded = true;
            return;
        }

        if (frameStarts.empty() && isInfoFrame (header, frame, size - at))
        {
            // JUCE skips the tag by its unpadded size, so a padded one would throw it off.
            indexEnded = header.padded;
            scanPosition += header.frameBytes;

            if (indexEnded)
                return;

            continue;
        }

        const auto used = reservoirUse (header, frame);
        const auto mainData = header.frameBytes - mainDataOffset (header);

        if (frameStarts.empty())
        {
            silentFrames = used > 0 ? 1 : 0;
            reservoirBytes = mainData;
        }
        else if (used > reservoirBytes)
        {
            indexEnded = true;
            return;
        }
        else
        {
            reservoirBytes = used + mainData;
        }

        frameStarts.push_back (static_cast<std::uint32_t> (scanPosition));
        scanPosition += header.frameBytes;
    }
}

/** Opens `decoder` so that everything it outputs from `frame` on is exact. False only if the file cannot
    be read; `decoder` stays null if JUCE will not open what is left of a file this short.

    A frame needs three things from before it: up to 511 bytes of earlier main data (the bit
    reservoir), the overlap of the previous granule's transform, and the filter bank's memory of the
    granule before. A decoder that simply starts at a frame has no reservoir, and JUCE's outputs either
    a full frame or nothing for it, so its later positions would be a guess. Instead the decoder is
    fed a made-up silent frame first, which carries the reservoir bytes. It always outputs one frame;
    the next two granules settle the rest.
*/
bool IndexedMp3Reader::openDecoderBefore (std::size_t frame)
{
    const bool mpeg1 = samplesPerFrame == 1152;

    // One frame is two granules in MPEG-1 and one in MPEG-2 and 2.5.
    const std::size_t settlingFrames = mpeg1 ? 1 : 2;

    // JUCE's filter bank rounds differently at each of its 16 rotations, which repeat after this many
    // frames. Starting on a multiple makes the output identical to the last bit.
    const std::size_t rotation = mpeg1 ? 4 : 8;

    const auto audible = frame - static_cast<std::size_t> (silentFrames);
    const auto before = audible > settlingFrames ? (audible - settlingFrames - 1) / rotation * rotation : 0;
    juce::MemoryBlock carrier;
    std::size_t firstFrame = 0;

    if (before > 0)
    {
        firstFrame = before + static_cast<std::size_t> (silentFrames) + 1;

        if (! readCarrierFrame (firstFrame, carrier))
            return false;
    }

    decoder = openDecoder (std::move (carrier), frameStarts[firstFrame]);
    currentOrigin = static_cast<juce::int64> (before) * samplesPerFrame;
    return ! sourceFailed;
}

/** Builds a silent frame of the file's format that ends with the main data preceding `frame`. */
bool IndexedMp3Reader::readCarrierFrame (std::size_t frame, juce::MemoryBlock& carrier)
{
    const int needed = samplesPerFrame == 1152 ? 511 : 255; // the most main_data_begin can ask for
    auto first = frame;
    int found = 0;

    // Frame sizes come from the list; assume each has a checksum, so there is never too little.
    while (first > 0 && found < needed)
    {
        --first;
        const int worstOffset = 4 + 2 + (samplesPerFrame == 1152 ? 32 : 17);
        found += std::max (0, static_cast<int> (frameStarts[first + 1] - frameStarts[first]) - worstOffset);
    }

    // Read on into `frame` for the header the carrier is modelled on.
    const auto start = frameStarts[first];
    juce::MemoryBlock bytes (frameStarts[frame] - start + 4);

    if (! readAt (start, bytes.getData(), static_cast<int> (bytes.getSize())))
        return false;

    const auto* data = reinterpret_cast<const std::uint8_t*> (bytes.begin());
    juce::MemoryBlock mainData;

    for (auto i = first; i < frame; ++i)
    {
        const auto* at = data + (frameStarts[i] - start);
        const auto offset = mainDataOffset (parseMp3FrameHeader (at));
        const auto size = static_cast<int> (frameStarts[i + 1] - frameStarts[i]) - offset;

        if (size > 0)
            mainData.append (at + offset, static_cast<std::size_t> (size));
    }

    // The highest bitrate always has room; no checksum, no padding. Zeroed side information means
    // no reservoir and no coded audio.
    std::array<std::uint8_t, 4> header {};
    std::memcpy (header.data(), data + (frameStarts[frame] - start), header.size());
    header[1] |= 1;
    header[2] = static_cast<std::uint8_t> (0xE0 | (header[2] & 0x0C));
    carrier.setSize (static_cast<std::size_t> (parseMp3FrameHeader (header.data()).frameBytes), true);
    carrier.copyFrom (header.data(), 0, header.size());

    const auto kept = std::min (mainData.getSize(), static_cast<std::size_t> (needed));
    carrier.copyFrom (
        mainData.begin() + (mainData.getSize() - kept), static_cast<int> (carrier.getSize() - kept), kept);
    return true;
}

bool IndexedMp3Reader::readAt (juce::int64 position, void* destination, int bytes)
{
    sourceFailed = ! source->setPosition (position) || source->read (destination, bytes) != bytes;
    return ! sourceFailed;
}
} // namespace snds::audio
