#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include "PlaybackTestKit.h"
#include "TestHelpers.h"
#include "audio/IndexedMp3Reader.h"
#include "audio/Mp3Gapless.h"
#include "audio/OriginalAlignment.h"

#include <algorithm>
#include <functional>
#include <vector>

namespace snds
{
namespace
{
using namespace snds::audio;
using namespace snds::test;

using Bytes = std::vector<std::uint8_t>;

/** A stream of Layer III frames, one element per frame. */
using Mp3Frames = std::vector<Bytes>;

class BitWriter
{
public:
    void write (std::uint32_t value, int bits)
    {
        for (int bit = bits - 1; bit >= 0; --bit)
        {
            if (count % 8 == 0)
                bytes.push_back (0);

            bytes.back() = static_cast<std::uint8_t> (bytes.back() | (((value >> bit) & 1) << (7 - count % 8)));
            ++count;
        }
    }

    Bytes bytes;
    int count = 0;
};

struct Mp3Shape
{
    const char* name;
    int version;   // the two version bits: 3 = MPEG-1, 2 = MPEG-2, 0 = MPEG-2.5
    int rateIndex; // the two sample rate bits
    int mode;      // 0 = stereo, 1 = joint stereo with mid/side, 3 = mono
    int lowBitrate;
    int highBitrate; // bitrate indices; each frame picks one between these
    bool crc = false;
};

/** Encodes noise-like frames whose main data runs through the bit reservoir as far back as the format
    allows. Every coefficient is -1, 0 or 1, coded with Huffman table 1. */
Mp3Frames makeMp3 (const Mp3Shape& shape, int frameCount, int seed = 1)
{
    juce::Random random (seed);
    const bool mpeg1 = shape.version == 3;
    const int channels = shape.mode == 3 ? 1 : 2;
    const int maxReservoir = mpeg1 ? 511 : 255;
    Mp3Frames frames;
    Bytes mainData;                 // all frames' main data, back to back
    std::vector<int> slots { 0 };   // where each frame's share of mainData starts
    std::vector<Bytes> frameStarts; // header, checksum, side information

    for (int i = 0; i < frameCount; ++i)
    {
        const int bitrate = shape.lowBitrate + random.nextInt (shape.highBitrate - shape.lowBitrate + 1);
        const std::uint8_t header[4] = {
            0xFF,
            static_cast<std::uint8_t> (0xE0 | (shape.version << 3) | (1 << 1) | (shape.crc ? 0 : 1)),
            static_cast<std::uint8_t> ((bitrate << 4) | (shape.rateIndex << 2) | (random.nextInt (2) << 1)),
            static_cast<std::uint8_t> ((shape.mode << 6) | (shape.mode == 1 ? 0x20 : 0)),
        };
        const auto info = parseMp3FrameHeader (header);
        const int start = slots.back();
        const int end = start + info.frameBytes - 4 - (shape.crc ? 2 : 0) - info.sideInfoBytes;
        slots.push_back (end);

        // Stuffing keeps the reservoir within what main_data_begin can say.
        mainData.resize (static_cast<size_t> (std::max (static_cast<int> (mainData.size()), start - maxReservoir)));
        const int reservoir = start - static_cast<int> (mainData.size());
        const int blocks = (mpeg1 ? 2 : 1) * channels;
        const int bitsPerBlock = std::min (4095, (end - static_cast<int> (mainData.size())) * 8 / blocks);

        BitWriter side, audio;
        side.write (static_cast<std::uint32_t> (reservoir), mpeg1 ? 9 : 8);
        side.write (0, mpeg1 ? (channels == 1 ? 5 : 3) + 4 * channels : channels);

        for (int block = 0; block < blocks; ++block)
        {
            // A pair takes at most 5 bits. A random share is left over, so the reservoir ebbs and flows.
            const int pairs = std::min (200, random.nextInt (bitsPerBlock / 5 + 1));
            const int before = audio.count;

            for (int pair = 0; pair < pairs; ++pair)
            {
                static constexpr int code[4] = { 1, 1, 1, 0 }, length[4] = { 1, 3, 2, 3 }; // indexed by 2x + y
                const int x = random.nextInt (2), y = random.nextInt (2);
                audio.write (static_cast<std::uint32_t> (code[2 * x + y]), length[2 * x + y]);
                audio.write (static_cast<std::uint32_t> (random.nextInt (1 << (x + y))), x + y); // signs
            }

            side.write (static_cast<std::uint32_t> (audio.count - before), 12);
            side.write (static_cast<std::uint32_t> (pairs), 9);
            side.write (190 + static_cast<std::uint32_t> (random.nextInt (8)), 8); // gain
            side.write (0, mpeg1 ? 4 : 9);                                         // no scale factors
            side.write (0, 1);                                                     // long blocks
            side.write ((1 << 10) | (1 << 5) | 1, 15);                             // table 1 in all three regions
            side.write (0, 7);
            side.write (0, mpeg1 ? 3 : 2);
        }

        Bytes lead (header, header + 4);
        lead.resize (shape.crc ? 6 : 4);
        lead.insert (lead.end(), side.bytes.begin(), side.bytes.end());
        jassert (static_cast<int> (side.bytes.size()) == info.sideInfoBytes);
        frameStarts.push_back (std::move (lead));
        mainData.insert (mainData.end(), audio.bytes.begin(), audio.bytes.end());
    }

    mainData.resize (static_cast<size_t> (slots.back()));

    for (size_t i = 0; i < frameStarts.size(); ++i)
    {
        frames.push_back (frameStarts[i]);
        frames.back().insert (frames.back().end(), mainData.begin() + slots[i], mainData.begin() + slots[i + 1]);
    }

    return frames;
}

Bytes join (const Mp3Frames& frames)
{
    Bytes all;

    for (const auto& frame : frames)
        all.insert (all.end(), frame.begin(), frame.end());

    return all;
}

Bytes operator+ (Bytes a, const Bytes& b)
{
    a.insert (a.end(), b.begin(), b.end());
    return a;
}

Bytes text (const char* characters)
{
    return Bytes (characters, characters + std::strlen (characters));
}

/** An ID3v2.4 tag around `size` bytes that look like frame headers, as artwork by chance can. */
Bytes id3v2 (int size, bool footer = false)
{
    const Bytes sizes { static_cast<std::uint8_t> (size >> 21 & 127),
                        static_cast<std::uint8_t> (size >> 14 & 127),
                        static_cast<std::uint8_t> (size >> 7 & 127),
                        static_cast<std::uint8_t> (size & 127) };
    const Bytes rest = Bytes { 4, 0, static_cast<std::uint8_t> (footer ? 0x10 : 0) } + sizes;
    return text ("ID3") + rest + Bytes (static_cast<size_t> (size), 0xFB) + (footer ? text ("3DI") + rest : Bytes());
}

Mp3Frames slice (const Mp3Frames& frames, size_t first, size_t last)
{
    return { frames.begin() + static_cast<std::ptrdiff_t> (first),
             frames.begin() + static_cast<std::ptrdiff_t> (last) };
}

/** Splits the frames of a committed fixture. */
Mp3Frames fixtureFrames (const char* name)
{
    juce::MemoryBlock block;
    juce::File (SNDS_TESTDATA_DIR).getChildFile (name).loadFileAsData (block);
    const auto* bytes = reinterpret_cast<const std::uint8_t*> (block.begin());
    Mp3Frames frames;

    for (size_t at = 0; at + 4 <= block.getSize();)
    {
        const auto size = static_cast<size_t> (parseMp3FrameHeader (bytes + at).frameBytes);

        if (size == 0 || at + size > block.getSize())
            break;

        frames.emplace_back (bytes + at, bytes + at + size);
        at += size;
    }

    return frames;
}

/** Counts opens and reads. Reads that touch [badStart, badEnd) fail, all of them while `broken`; `dead` handles
    stay dead. */
class ProbeStream final : public juce::InputStream
{
public:
    struct Log
    {
        juce::int64 bytes = 0;
        int reads = 0;
        int opens = 0;
        bool broken = false;
        juce::int64 badStart = 0, badEnd = 0;
    };

    ProbeStream (const Bytes& bytes, Log& logToUse)
        : stream (bytes.data(), bytes.size(), false),
          log (logToUse)
    {
        ++log.opens;
    }

    juce::int64 getTotalLength() override { return stream.getTotalLength(); }
    juce::int64 getPosition() override { return stream.getPosition(); }
    bool isExhausted() override { return stream.isExhausted(); }
    bool setPosition (juce::int64 position) override { return stream.setPosition (position); }

    int read (void* destination, int bytes) override
    {
        const auto from = stream.getPosition();
        ++log.reads;
        dead = dead || log.broken;

        if (dead || (from < log.badEnd && from + bytes > log.badStart))
            return 0;

        const auto got = stream.read (destination, bytes);
        log.bytes += got;
        return got;
    }

private:
    juce::MemoryInputStream stream;
    Log& log;
    bool dead = false;
};

std::unique_ptr<juce::AudioFormatReader> openJuceReader (const Bytes& bytes)
{
    return std::unique_ptr<juce::AudioFormatReader> (
        juce::MP3AudioFormat().createReaderFor (new juce::MemoryInputStream (bytes.data(), bytes.size(), false), true));
}

IndexedMp3Reader::OpenStream opener (const Bytes& bytes)
{
    return [&bytes] { return std::make_unique<juce::MemoryInputStream> (bytes.data(), bytes.size(), false); };
}

struct Stereo
{
    std::vector<float> left, right;
    bool ok = false;

    bool operator== (const Stereo& other) const { return left == other.left && right == other.right; }
};

Stereo readFrom (juce::AudioFormatReader& reader, juce::int64 start, int count)
{
    Stereo result { std::vector<float> (static_cast<size_t> (count)),
                    std::vector<float> (static_cast<size_t> (count)) };
    float* channels[2] = { result.left.data(), result.right.data() };
    result.ok = reader.read (channels, std::min (2, static_cast<int> (reader.numChannels)), start, count);
    return result;
}

Stereo silence (int count)
{
    return { std::vector<float> (static_cast<size_t> (count)), std::vector<float> (static_cast<size_t> (count)) };
}

/** Everything the bytes decode to, read once from front to back: the positions to match. */
Stereo decodeInOrder (const Bytes& bytes)
{
    Stereo all;
    auto reader = openJuceReader (bytes);

    for (juce::int64 start = 0; reader != nullptr; start += 1000)
    {
        const auto part = readFrom (*reader, start, 1000);
        all.left.insert (all.left.end(), part.left.begin(), part.left.end());
        all.right.insert (all.right.end(), part.right.begin(), part.right.end());

        if (! part.ok)
            break;
    }

    return all;
}

Stereo part (const Stereo& all, juce::int64 start, int count)
{
    const auto cut = [&] (const std::vector<float>& from)
    { return std::vector<float> (from.begin() + start, from.begin() + start + count); };
    return { cut (all.left), cut (all.right) };
}

//==============================================================================
class IndexedMp3Tests final : public juce::UnitTest
{
public:
    IndexedMp3Tests()
        : juce::UnitTest ("IndexedMp3", "snds")
    {
    }

    void runTest() override
    {
        testFormats();
        testRealMusic();
        testWrappers();
        testFallback();
        testReading();
        testUnreadableSpot();
        testArtwork();
        testAlignment();
    }

private:
    /** Seeks all over the first `frames` frames and expects exactly what decoding in order gives. */
    void expectExactSeeks (const Bytes& bytes, int samplesPerFrame, int frames, const juce::String& what)
    {
        const auto all = decodeInOrder (bytes);
        const auto end = static_cast<juce::int64> (frames) * samplesPerFrame;
        expect (static_cast<juce::int64> (all.left.size()) >= end, what + ": every frame decodes in full");
        const auto juceReader = openJuceReader (bytes);

        if (static_cast<juce::int64> (all.left.size()) < end || juceReader == nullptr)
            return;

        IndexedMp3Reader reader (*juceReader, opener (bytes));
        expectEquals (reader.lengthInSamples, juceReader->lengthInSamples, what);

        // Both sides of frame boundaries, first and last frames, backwards, then anywhere.
        std::vector<juce::int64> starts { end - 1, 0, 1 };

        for (int frame = frames - 1; frame >= 0; frame -= frame > frames - 4 || frame < 14 ? 1 : 7)
            for (int offset : { 1, 0, -1 })
                starts.push_back (static_cast<juce::int64> (frame) * samplesPerFrame + offset);

        for (int i = 0; i < 60; ++i)
            starts.push_back (random.nextInt (static_cast<int> (end)));

        int wrong = 0, fallbacks = 0;
        juce::int64 firstWrong = -1;

        for (auto start : starts)
        {
            if (start < 0)
                continue;

            // A second read carries on where the first ended.
            for (const auto from : { start, start + 700 })
            {
                const auto count = static_cast<int> (std::min<juce::int64> (700, end - from));

                if (count < 1)
                    continue;

                if (! (readFrom (reader, from, count) == part (all, from, count)) && ++wrong == 1)
                    firstWrong = from;

                fallbacks += reader.isUsingFallback() ? 1 : 0;
            }
        }

        expectEquals (wrong, 0, what + ": reads that differ, the first at " + juce::String (firstWrong));
        expectEquals (fallbacks, 0, what + ": reads outside the index");
    }

    /** Before `goodFrames` seeks are indexed and exact; after it they are JUCE's own. */
    void expectFallbackAfter (const Bytes& bytes, int goodFrames, const juce::String& what)
    {
        auto juceReader = openJuceReader (bytes);
        expect (juceReader != nullptr, what);

        if (juceReader == nullptr)
            return;

        IndexedMp3Reader reader (*juceReader, opener (bytes));

        if (goodFrames > 0)
            expectExactSeeks (bytes, 1152, goodFrames, what);

        for (const int frame : { goodFrames, goodFrames + 9, goodFrames + 3 })
        {
            const auto start = static_cast<juce::int64> (frame) * 1152 + 100;
            expect (readFrom (reader, start, 3000) == readFrom (*juceReader, start, 3000), what);
            expect (reader.isUsingFallback(), what);
        }
    }

    void testFormats()
    {
        beginTest ("IndexedMp3: a seek gives the same samples as decoding in order, in every Layer III format");

        for (const auto& shape : std::initializer_list<Mp3Shape> {
                 { "MPEG-1 stereo CBR 320k", 3, 0, 0, 14, 14 },
                 { "MPEG-1 joint stereo CBR 128k", 3, 0, 1, 9, 9 },
                 { "MPEG-1 48 kHz joint stereo VBR", 3, 1, 1, 1, 14 },
                 { "MPEG-1 mono CBR 32k", 3, 0, 3, 1, 1 },
                 { "MPEG-1 48 kHz stereo 32k with checksums", 3, 1, 0, 1, 1, true },
                 { "MPEG-2 22 kHz joint stereo VBR", 2, 0, 1, 1, 14 },
                 { "MPEG-2 24 kHz mono 8k", 2, 1, 3, 1, 1 },
                 { "MPEG-2 16 kHz stereo CBR 64k with checksums", 2, 2, 0, 8, 8, true },
                 { "MPEG-2.5 11 kHz stereo CBR 32k", 0, 0, 0, 4, 4 },
                 { "MPEG-2.5 8 kHz mono 8k", 0, 2, 3, 1, 1 },
             })
            expectExactSeeks (join (makeMp3 (shape, 80)), shape.version == 3 ? 1152 : 576, 80, shape.name);
    }

    void testRealMusic()
    {
        const auto frames = fixtureFrames ("asking42much-excerpt.mp3");
        const auto count = static_cast<int> (frames.size()) - 1; // the first is the Xing/LAME tag
        expectEquals (count, 384);

        beginTest ("IndexedMp3: real music with a Xing/LAME tag, without one, and cut at both ends");
        expectExactSeeks (join (frames), 1152, count, "tagged");
        expectExactSeeks (join (slice (frames, 1, frames.size())), 1152, count, "untagged");

        // The first frame of a cut file has lost its reservoir, so nothing is heard of it.
        const auto cut = slice (frames, 50, frames.size());
        expect (cut.front()[4] != 0, "the cut frame uses the reservoir");
        expectExactSeeks (join (cut), 1152, static_cast<int> (cut.size()) - 1, "cut start");

        auto truncated = join (frames);
        truncated.resize (truncated.size() - 200);
        expectExactSeeks (truncated, 1152, count - 1, "truncated last frame");
    }

    void testWrappers()
    {
        beginTest ("IndexedMp3: tags around the audio do not move it");
        const auto audio = join (makeMp3 ({ "", 3, 0, 1, 1, 14 }, 60));
        expectExactSeeks (id3v2 (600000) + audio, 1152, 60, "ID3v2 with artwork");
        expectExactSeeks (audio + text ("TAG") + Bytes (125, ' '), 1152, 60, "ID3v1");
        expectExactSeeks (audio + text ("APETAGEX") + Bytes (40000, 1), 1152, 60, "APE");
    }

    void testFallback()
    {
        const Mp3Shape vbr { "", 3, 0, 1, 1, 14 };
        const auto frames = makeMp3 (vbr, 80);
        const auto audio = join (frames);
        const auto firstHalf = join (slice (frames, 0, 40));
        const auto secondHalf = join (slice (frames, 40, 80));

        beginTest ("IndexedMp3: audio that does not start where expected, or hardly at all, is left to JUCE");
        expectFallbackAfter (text ("junk before the audio") + audio, 0, "leading junk");
        expectFallbackAfter (id3v2 (500, true) + audio, 0, "ID3v2 footer");

        auto scrap = join (slice (fixtureFrames ("tone-stereo-44100.mp3"), 0, 2));
        scrap.resize (scrap.size() - 100);
        expectFallbackAfter (scrap, 0, "a tag and part of a frame");

        beginTest ("IndexedMp3: past anything unexplained, reads are JUCE's own");
        expectFallbackAfter (firstHalf + text ("junk between two frames") + secondHalf, 40, "junk between frames");
        expectFallbackAfter (firstHalf + join (makeMp3 ({ "", 3, 1, 1, 9, 9 }, 40)), 40, "another sample rate");
        expectFallbackAfter (firstHalf + join (makeMp3 ({ "", 2, 0, 1, 9, 9 }, 40)), 40, "another MPEG version");
        expectFallbackAfter (firstHalf + join (makeMp3 ({ "", 3, 0, 3, 9, 9 }, 40)), 40, "another channel count");

        beginTest ("IndexedMp3: a splice that lost the bit reservoir ends the index");
        const auto low = makeMp3 ({ "", 3, 0, 3, 1, 1 }, 120);
        size_t resume = 60;

        // The next frame needs more than a first frame offers, so the splice cannot be decoded.
        while (low[resume][4] < 100)
            ++resume;

        expectFallbackAfter (join (slice (low, 0, 1)) + join (slice (low, resume, 120)), 1, "splice");

        beginTest ("IndexedMp3: free format is left to JUCE");
        auto free = slice (frames, 40, 80);

        for (auto& frame : free)
            frame[2] = static_cast<std::uint8_t> (frame[2] & 0x0F);

        expectFallbackAfter (firstHalf + join (free), 40, "free format");
    }

    void testReading()
    {
        beginTest ("IndexedMp3: the file is scanned once, as far as a seek needs, in large reads");
        const auto bytes = join (makeMp3 ({ "", 3, 0, 0, 14, 14 }, 2000)); // about 2 MB
        ProbeStream::Log log;
        const auto open = [&] { return std::make_unique<ProbeStream> (bytes, log); };
        IndexedMp3Reader reader (*openJuceReader (bytes), open);
        const auto cost = [&] (int frame)
        {
            log = {};
            expect (readFrom (reader, static_cast<juce::int64> (frame) * 1152, 4096).ok);
            return log.bytes;
        };

        expect (cost (0) < 300 * 1024, "playing from the start does not scan the file");
        const auto halfway = cost (1000);
        expect (halfway > 700 * 1024 && halfway < 1100 * 1024, "half the file: " + juce::String (halfway));
        expect (log.reads < 16, juce::String (log.reads) + " reads");
        expect (cost (500) < 40 * 1024, "a seek back needs no scan");
        expect (cost (1900) < 1200 * 1024, "a seek on scans only the rest");

        beginTest ("IndexedMp3: a failed read is reported, and the next one lands in the right place");
        const auto all = decodeInOrder (bytes);
        IndexedMp3Reader flaky (*openJuceReader (bytes), open);

        // Fail while scanning, then while decoding in order.
        for (const int start : { 1000 * 1152, 1000 * 1152 + 5000 })
        {
            log.broken = true;

            int good = 0;

            // JUCE's reader holds up to 8 kB, which it can still decode.
            for (int i = 0; i < 20; ++i)
            {
                const auto read = readFrom (flaky, start + i * 5000, 5000);
                good += read.ok ? 1 : 0;
                expect (read == (read.ok ? part (all, start + i * 5000, 5000) : silence (5000)));
            }

            expect (good < 4, juce::String (good) + " good reads");

            log.broken = false;
            expect (readFrom (flaky, start, 5000) == part (all, start, 5000));
            expect (! flaky.isUsingFallback());
        }
    }

    void testUnreadableSpot()
    {
        // Variable bitrate: where the frames after the spot belong cannot be worked out from its size.
        const auto audio = join (makeMp3 ({ "", 3, 0, 1, 1, 14 }, 1000));
        constexpr int count = 1024;

        for (const bool indexed : { true, false })
        {
            beginTest (
                juce::String ("IndexedMp3: around bytes that stay unreadable, every read is exact or a failure, ")
                + (indexed ? "and audio after them plays" : "also in JUCE's own reader"));
            const auto bytes = indexed ? audio : text ("junk before the audio") + audio;
            const auto all = decodeInOrder (bytes);
            ProbeStream::Log log;
            IndexedMp3Reader reader (*openJuceReader (bytes),
                                     [&] { return std::make_unique<ProbeStream> (bytes, log); });
            readFrom (reader, 990 * 1152, count); // lists the frames up to here
            log = {};
            log.badStart = static_cast<juce::int64> (bytes.size()) / 2;
            log.badEnd = log.badStart + 4096;
            int failed = 0, wrong = 0;
            bool ok = true;

            for (juce::int64 start = 0; start + count <= 999 * 1152; start += count)
            {
                const auto read = readFrom (reader, start, count);
                ok = read.ok;
                failed += ok ? 0 : 1;
                wrong += read == (ok ? part (all, start, count) : silence (count)) ? 0 : 1;
            }

            expectEquals (wrong, 0);
            expect (indexed ? ok && failed > 0 && failed < 40 : failed > 0, juce::String (failed) + " failed reads");
            expect (reader.isUsingFallback() != indexed);

            // No failed read may set off a long search.
            if (indexed)
                expect (log.reads < 5000 && log.bytes < static_cast<juce::int64> (bytes.size()) * 2,
                        juce::String (log.reads) + " reads, " + juce::String (log.bytes) + " bytes");
        }
    }

    void testArtwork()
    {
        beginTest ("IndexedMp3: the LAME tag is found behind megabytes of artwork");
        ScopedTempDirectory temp;
        const auto audio = join (fixtureFrames ("tone-stereo-44100.mp3"));

        // Just below, just above and far above the 64 KiB read at a time.
        for (const int artwork : { 65000, 65536, 2000000 })
        {
            const auto file = temp.child (juce::String (artwork) + ".mp3");
            const auto bytes = id3v2 (artwork) + audio;
            expect (file.replaceWithData (bytes.data(), bytes.size()));
            const auto info = parseMp3 (file);
            expect (info.hasLameTag, juce::String (artwork));
            expectEquals (predictedLeadingSkip (info), 576 + standardDecoderDelay);
        }
    }

    void testAlignment()
    {
        beginTest ("IndexedMp3: a checked original stays aligned after every seek, also without a tag");
        const int frames = 500;
        const auto bytes = join (makeMp3 ({ "", 3, 0, 1, 9, 9 }, frames));
        const auto all = decodeInOrder (bytes);
        const std::int64_t songFrames = frames * 1152;

        ScopedTempDirectory temp;
        const auto file = temp.child ("untagged.mp3");
        expect (file.replaceWithData (bytes.data(), bytes.size()));

        // One stem holds the whole song as the worker decodes it: in order. The second half is louder,
        // so the check looks there and has to seek.
        SyntheticSource song (44100,
                              songFrames,
                              [&all, songFrames] (std::int64_t frame, int channel)
                              {
                                  const auto sample =
                                      (channel == 0 ? all.left : all.right)[static_cast<size_t> (frame)];
                                  return frame < songFrames / 2 ? 0.2f * sample : sample;
                              });
        SyntheticSource silence (44100, songFrames, [] (std::int64_t, int) { return 0.0f; });
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const auto plan =
            planOriginal (file, "mp3", formats, songFrames, 44100, { &song, &silence, &silence, &silence });
        expect (plan.usable, plan.reason);
        expectEquals (plan.measured.lagFrames, 0);
        expect (plan.measured.windowStart > songFrames / 4, "the check seeks");
        expect (plan.measured.correlation > 0.9, juce::String (plan.measured.correlation));

        if (plan.source == nullptr)
            return;

        // Once the check has passed, every later seek has to land in the same place.
        for (const std::int64_t start : { 0, 300 * 1152, 40 * 1152 + 7, 480 * 1152, 100 * 1152 - 1 })
        {
            Stereo played { std::vector<float> (3000), std::vector<float> (3000) };
            float* channels[2] = { played.left.data(), played.right.data() };
            expect (plan.source->read (start, channels, 3000));
            expect (played == part (all, start, 3000), "from " + juce::String (start));
        }
    }

    juce::Random random { 3 };
};

IndexedMp3Tests indexedMp3Tests;
} // namespace
} // namespace snds
