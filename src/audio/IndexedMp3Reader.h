#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace snds::audio
{
/** Makes JUCE's MP3 reader seek quickly, without moving a single sample.

    JUCE's reader finds a position by parsing every frame before it. This one keeps a list of where
    each frame starts and begins decoding just before the target. Positions are those of decoding the
    file from its first frame, with every frame counted in full. The worker's decoder counts the same way,
    even through damaged frames, of which JUCE's outputs only a part.

    The list grows as far as seeks need, in large sequential reads, so a seek never reads more of the
    file than JUCE's would. It covers the unbroken run of frames from the start: it ends
    at anything it cannot account for (junk between frames, another sample rate or channel count, free
    format, frames whose bit reservoir is missing). A target past that run, and any file whose first
    frame is not exactly where JUCE looks for it, goes to JUCE's own reader.

    A read fails if any byte it needs cannot be read. The next one opens the file anew, as a handle to a
    share that went away stays dead, and keeps the list.

    Blocks on disk like any reader: use it on the prefetch or a background thread, one at a time.
*/
class IndexedMp3Reader final : public juce::AudioFormatReader
{
public:
    using OpenStream = std::function<std::unique_ptr<juce::InputStream>()>;

    /** `juceReader` is JUCE's reader of the file that `openStream` opens; only its length and format are used. */
    IndexedMp3Reader (const juce::AudioFormatReader& juceReader, OpenStream openStream);
    ~IndexedMp3Reader() override;

    bool readSamples (int* const* destination,
                      int numDestinationChannels,
                      int destinationOffset,
                      juce::int64 startSample,
                      int numSamples) override;

    /** True if the last read came from JUCE's own reader because the list does not reach it. */
    bool isUsingFallback() const noexcept { return usingFallback; }

private:
    bool openSource();
    std::unique_ptr<juce::AudioFormatReader> openDecoder (juce::MemoryBlock prefix, juce::int64 startInSource);
    bool seek (juce::int64 sample);
    bool indexThrough (std::size_t frame);
    bool indexBlock();
    void addFrames (const std::uint8_t* bytes, std::size_t size);
    bool openDecoderBefore (std::size_t frame);
    bool readCarrierFrame (std::size_t frame, juce::MemoryBlock& carrier);
    bool readAt (juce::int64 position, void* destination, int bytes);

    const OpenStream openStream;
    std::unique_ptr<juce::InputStream> source; // null before the first read

    // Both read `source`, so they are declared after it.
    std::unique_ptr<juce::AudioFormatReader> fallback; // JUCE's own, from the start of the file; opened when needed
    std::unique_ptr<juce::AudioFormatReader> decoder;

    juce::AudioFormatReader* current = nullptr; // `decoder`, `fallback`, or null before the first seek
    juce::int64 currentOrigin = 0;              // the sample at which `current` starts
    juce::int64 nextSample = 0;                 // where `current` stands

    const juce::int64 sourceBytes;
    const int samplesPerFrame;
    std::vector<std::uint32_t> frameStarts;
    juce::int64 scanPosition = -1; // where the next frame should start; -1 before the first scan
    int reservoirBytes = 0;        // main data the next frame can refer back to
    int silentFrames = 0;          // 1 if the first frame lacks its reservoir: JUCE outputs nothing for it
    bool indexEnded = false;
    bool usingFallback = false;
    bool sourceFailed = false; // `source` gave less than was asked of it
};
} // namespace snds::audio
