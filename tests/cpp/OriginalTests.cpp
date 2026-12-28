#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include "DspHeavy.h"
#include "PlaybackTestKit.h"
#include "TestHelpers.h"
#include "audio/FrameSource.h"
#include "audio/Mp3Gapless.h"
#include "audio/OriginalAlignment.h"
#include "audio/PlaybackEngine.h"

#include <cmath>
#include <functional>
#include <numbers>
#include <utility>
#include <vector>

#define NOMINMAX
#include <windows.h>

namespace snds
{
namespace
{
using namespace snds::audio;
using namespace snds::test;

constexpr int rate = 44100;
const int ramp = rampFrames (44100.0);

juce::File fixtureMp3()
{
    return juce::File (SNDS_TESTDATA_DIR).getChildFile ("tone-stereo-44100.mp3");
}

/** The signal testdata/generate_mp3_fixture.py encoded: 440 Hz left, 660 Hz right, 20 ms fades. */
float fixtureTone (std::int64_t frame, int channel)
{
    const auto frames = rate / 2;
    const double t = static_cast<double> (frame) / rate;
    const double last = static_cast<double> (frames - 1) / rate;
    const double fade = std::min (1.0, std::min (t / 0.02, (last - t) / 0.02));
    return static_cast<float> (0.4 * std::sin (2.0 * std::numbers::pi * (channel == 0 ? 440.0 : 660.0) * t) * fade);
}

/** Deterministic noise in [-0.5, 0.5): the same (seed, frame, channel) always gives the same value. */
float noise (int seed, std::int64_t frame, int channel)
{
    auto x = static_cast<std::uint64_t> (frame) * 0x9E3779B97F4A7C15ULL
           + static_cast<std::uint64_t> (seed) * 0xD1B54A32D192ED03ULL
           + static_cast<std::uint64_t> (channel) * 0x8CB92BA72F3D8DD7ULL;
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBULL;
    x ^= x >> 31;
    return static_cast<float> (static_cast<double> (x >> 11) / 9007199254740992.0) - 0.5f;
}

/** Four noise stems; their sum is the "mixture". */
float stemNoise (int stem, std::int64_t frame, int channel)
{
    return 0.2f * noise (stem + 1, frame, channel);
}

float mixtureNoise (std::int64_t frame, int channel)
{
    return ((stemNoise (0, frame, channel) + stemNoise (1, frame, channel)) + stemNoise (2, frame, channel))
         + stemNoise (3, frame, channel);
}

struct NoiseStems
{
    std::array<std::unique_ptr<SyntheticSource>, 4> sources;

    explicit NoiseStems (std::int64_t frames, float level = 1.0f)
    {
        for (int stem = 0; stem < 4; ++stem)
            sources[static_cast<size_t> (stem)] = std::make_unique<SyntheticSource> (
                rate,
                frames,
                [stem, level] (std::int64_t frame, int channel) { return level * stemNoise (stem, frame, channel); });
    }

    std::array<FrameSource*, 4> pointers()
    {
        return { sources[0].get(), sources[1].get(), sources[2].get(), sources[3].get() };
    }
};

std::unique_ptr<SyntheticSource> noiseOriginal (std::int64_t frames,
                                                std::int64_t shift,
                                                float level = 1.0f,
                                                int seedOffset = 0)
{
    // original(g) = mixture(g - shift): the original lags the stems by `shift` frames.
    return std::make_unique<SyntheticSource> (rate,
                                              frames,
                                              [=] (std::int64_t frame, int channel)
                                              {
                                                  const auto source = frame - shift;
                                                  return source < 0
                                                           ? 0.0f
                                                           : (seedOffset == 0
                                                                  ? level * mixtureNoise (source, channel)
                                                                  : level * noise (seedOffset, source, channel) * 0.4f);
                                              });
}

/** Writes a stereo or mono 24-bit WAV of a function. */
juce::File writeWav (const juce::File& file,
                     int sampleRate,
                     int channels,
                     std::int64_t frames,
                     const SyntheticSource::Generator& generator)
{
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
    auto writer = wav.createWriterFor (
        stream,
        juce::AudioFormatWriterOptions().withSampleRate (sampleRate).withNumChannels (channels).withBitsPerSample (24));
    juce::AudioBuffer<float> buffer (channels, static_cast<int> (frames));

    for (int channel = 0; channel < channels; ++channel)
        for (int i = 0; i < frames; ++i)
            buffer.setSample (channel, i, generator (i, channel));

    writer->writeFromAudioSampleBuffer (buffer, 0, static_cast<int> (frames));
    return file;
}

//==============================================================================
class OriginalAlignmentTests final : public juce::UnitTest
{
public:
    OriginalAlignmentTests()
        : juce::UnitTest ("OriginalAlignment", "snds")
    {
    }

    void runTest() override
    {
        testMp3Header();
        testMp3FixtureOffset();
        testMeasurement();
        testPlans();
        testMp3EndToEnd();
    }

private:
    void testMp3Header()
    {
        beginTest ("OriginalAlignment: the LAME tag of the MP3 fixture gives encoder delay and padding");
        const auto info = parseMp3 (fixtureMp3());
        expect (info.valid && info.hasInfoFrame && info.hasLameTag);
        expectEquals (info.encoderDelay, 576);
        expectEquals (info.encoderPadding, 1566);
        expectEquals (info.sampleRate, 44100);
        expectEquals (info.channels, 2);
        expectEquals (info.samplesPerFrame, 1152);
        expectEquals (predictedLeadingSkip (info), 576 + standardDecoderDelay);
        logMessage ("fixture: delay " + juce::String (info.encoderDelay) + ", padding "
                    + juce::String (info.encoderPadding) + ", header frames " + juce::String (info.headerFrames)
                    + ", predicted skip " + juce::String (predictedLeadingSkip (info)));

        beginTest ("OriginalAlignment: an ID3v2 prefix does not hide the tag; no tag means no skip; junk is invalid");
        juce::MemoryBlock bytes;
        expect (fixtureMp3().loadFileAsData (bytes));

        juce::MemoryBlock withId3;
        const unsigned char id3[10] = { 'I', 'D', '3', 4, 0, 0, 0, 0, 0, 100 };
        withId3.append (id3, 10);
        juce::MemoryBlock padding (100);
        padding.fillWith (0);
        withId3.append (padding.getData(), padding.getSize());
        withId3.append (bytes.getData(), bytes.getSize());
        const auto prefixed = parseMp3 (withId3.getData(), withId3.getSize());
        expect (prefixed.hasLameTag);
        expectEquals (prefixed.encoderDelay, 576);

        juce::MemoryBlock noTag (bytes);
        auto* raw = static_cast<char*> (noTag.getData());

        for (size_t i = 0; i + 4 < noTag.getSize() && i < 200; ++i)
            if (std::memcmp (raw + i, "Info", 4) == 0 || std::memcmp (raw + i, "Xing", 4) == 0)
                std::memcpy (raw + i, "Xxxx", 4);

        const auto untagged = parseMp3 (noTag.getData(), noTag.getSize());
        expect (untagged.valid && ! untagged.hasInfoFrame && ! untagged.hasLameTag);
        expectEquals (predictedLeadingSkip (untagged), 0);

        const char junk[] = "this is not an mp3 file at all, just text padding the buffer out";
        expect (! parseMp3 (junk, sizeof (junk)).valid);
        expect (! parseMp3 (juce::File ("C:\\does\\not\\exist.mp3")).valid);
    }

    void testMp3FixtureOffset()
    {
        beginTest (
            "OriginalAlignment: JUCE's MP3 decode lines up with the ideal signal at delay + 529, and only there");
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        juce::String error;
        const auto skip = predictedLeadingSkip (parseMp3 (fixtureMp3()));
        double errorAt[3] = {};

        for (int i = 0; i < 3; ++i)
        {
            auto source = openFrameSource (fixtureMp3(), formats, error, skip - 1 + i, rate / 2);
            expect (source != nullptr, error);

            if (source == nullptr)
                return;

            expectEquals (static_cast<juce::int64> (source->getLengthInFrames()), static_cast<juce::int64> (rate / 2));
            std::vector<float> left (rate / 2), right (rate / 2);
            float* channels[2] = { left.data(), right.data() };
            expect (source->read (0, channels, rate / 2));
            double sum = 0.0;

            for (int n = 0; n < rate / 2; ++n)
            {
                const double d = left[static_cast<size_t> (n)] - fixtureTone (n, 0);
                const double e = right[static_cast<size_t> (n)] - fixtureTone (n, 1);
                sum += d * d + e * e;
            }

            errorAt[i] = std::sqrt (sum / (rate / 2.0));
        }

        logMessage ("rms error vs the ideal tone at skip -1/0/+1: " + juce::String (errorAt[0], 5) + " / "
                    + juce::String (errorAt[1], 5) + " / " + juce::String (errorAt[2], 5));
        expect (errorAt[1] < 0.003, "aligned: only MP3 coding error remains");
        expect (errorAt[0] > 4 * errorAt[1] && errorAt[2] > 4 * errorAt[1], "one sample off is clearly worse");
    }

    void testMeasurement()
    {
        beginTest ("OriginalAlignment: cross-correlation recovers the lag, in either direction");

        // A small positive and a near-the-range-edge negative lag by default (zero lag is the usable-original
        // test below); SNDS_HEAVY_TESTS=1 adds zero, -213, 1 and 2257.
        std::vector<std::int64_t> shifts { 37, -4000 };

        if (heavyTests())
            shifts.insert (shifts.end(), { 0, -213, 1, 2257 });

        for (const auto shift : shifts)
        {
            const std::int64_t frames = rate * 6; // the window is 5 s at most
            NoiseStems stems (frames);
            auto original = noiseOriginal (frames, shift);
            const auto measured = measureAlignment (*original, stems.pointers(), frames, rate);
            expect (measured.measurable);
            expectEquals (measured.lagFrames, static_cast<int> (shift));
            expect (measured.correlation > 0.99, "correlation " + juce::String (measured.correlation));
        }

        beginTest ("OriginalAlignment: a mixture that is only roughly the stem sum still finds the lag");
        {
            const std::int64_t frames = rate * 6;
            NoiseStems stems (frames);
            // The original is the mixture plus an unrelated component at about -20 dB, as stems never sum exactly.
            SyntheticSource original (rate,
                                      frames,
                                      [] (std::int64_t frame, int channel)
                                      {
                                          const auto source = frame - 641;
                                          return source < 0
                                                   ? 0.0f
                                                   : mixtureNoise (source, channel) + 0.1f * noise (99, frame, channel);
                                      });
            const auto measured = measureAlignment (original, stems.pointers(), frames, rate);
            expectEquals (measured.lagFrames, 641);
            expect (measured.correlation > 0.85 && measured.correlation < 1.0);
        }

        beginTest ("OriginalAlignment: unrelated audio correlates poorly; silence is not measurable");
        {
            const std::int64_t frames = rate * 6;
            NoiseStems stems (frames);
            auto unrelated = noiseOriginal (frames, 0, 1.0f, 7);
            const auto measured = measureAlignment (*unrelated, stems.pointers(), frames, rate);
            expect (measured.measurable && measured.correlation < 0.3,
                    "correlation " + juce::String (measured.correlation));

            NoiseStems quiet (frames, 0.0f);
            const auto silent = measureAlignment (*unrelated, quiet.pointers(), frames, rate);
            expect (! silent.measurable);
        }

        beginTest ("OriginalAlignment: a short song and a cancelled check are handled");
        {
            NoiseStems stems (3000);
            auto original = noiseOriginal (3000, 5);
            expectEquals (measureAlignment (*original, stems.pointers(), 3000, rate).lagFrames, 5);
            expect (! measureAlignment (*original, stems.pointers(), 3000, rate, [] { return true; }).measurable);
        }
    }

    void testPlans()
    {
        ScopedTempDirectory temp;
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::int64_t frames = workload<std::int64_t> (rate * 3, rate * 6);

        beginTest ("OriginalAlignment: a WAV original equal to the stem sum is usable at skip 0");
        {
            const auto file = writeWav (temp.child ("original.wav"),
                                        rate,
                                        2,
                                        frames,
                                        [] (std::int64_t f, int c) { return mixtureNoise (f, c); });
            NoiseStems stems (frames);
            auto plan = planOriginal (file, "wav", formats, frames, rate, stems.pointers());
            expect (plan.usable, plan.reason);
            expectEquals (plan.leadingSkip, 0);
            expectEquals (plan.measured.lagFrames, 0);
            expect (plan.source != nullptr);
            logMessage (plan.summary);
        }

        beginTest ("OriginalAlignment: a mono WAV original is duplicated to both channels");
        {
            auto mono = writeWav (
                temp.child ("mono.wav"), rate, 1, frames, [] (std::int64_t f, int) { return mixtureNoise (f, 0); });
            SyntheticSource::Generator same = [] (std::int64_t f, int) { return stemNoise (0, f, 0); };
            std::array<std::unique_ptr<SyntheticSource>, 4> monoStems;

            for (int i = 0; i < 4; ++i)
                monoStems[static_cast<size_t> (i)] = std::make_unique<SyntheticSource> (
                    rate, frames, [i] (std::int64_t f, int) { return stemNoise (i, f, 0); });

            auto plan =
                planOriginal (mono,
                              "wav",
                              formats,
                              frames,
                              rate,
                              { monoStems[0].get(), monoStems[1].get(), monoStems[2].get(), monoStems[3].get() });
            expect (plan.usable, plan.reason);

            if (plan.source != nullptr)
            {
                std::vector<float> left (100), right (100);
                float* channels[2] = { left.data(), right.data() };
                plan.source->read (5000, channels, 100);
                expect (left == right && left[10] != 0.0f);
            }
        }

        beginTest ("OriginalAlignment: wrong length, wrong rate, unrelated audio, and unreadable files disable A/B "
                   "with a reason");
        {
            NoiseStems stems (frames);
            const auto shortFile = writeWav (temp.child ("short.wav"),
                                             rate,
                                             2,
                                             frames - 500,
                                             [] (std::int64_t f, int c) { return mixtureNoise (f, c); });
            auto plan = planOriginal (shortFile, "wav", formats, frames, rate, stems.pointers());
            expect (! plan.usable && plan.reason.contains ("frames"), plan.reason);

            const auto wrongRate = writeWav (
                temp.child ("rate.wav"), 48000, 2, frames, [] (std::int64_t f, int c) { return mixtureNoise (f, c); });
            plan = planOriginal (wrongRate, "wav", formats, frames, rate, stems.pointers());
            expect (! plan.usable && plan.reason.contains ("Hz"), plan.reason);

            const auto other = writeWav (temp.child ("other.wav"),
                                         rate,
                                         2,
                                         frames,
                                         [] (std::int64_t f, int c) { return 0.4f * noise (55, f, c); });
            plan = planOriginal (other, "wav", formats, frames, rate, stems.pointers());
            expect (! plan.usable && plan.reason.contains ("does not match"), plan.reason);

            plan = planOriginal (temp.child ("missing.wav"), "wav", formats, frames, rate, stems.pointers());
            expect (! plan.usable && plan.reason.contains ("cannot be read"), plan.reason);
        }

        beginTest ("OriginalAlignment: a WAV that is offset from the stems is refused, not played misaligned");
        {
            NoiseStems stems (frames);
            const auto shifted =
                writeWav (temp.child ("shifted.wav"),
                          rate,
                          2,
                          frames,
                          [] (std::int64_t f, int c) { return f < 300 ? 0.0f : mixtureNoise (f - 300, c); });
            const auto plan = planOriginal (shifted, "wav", formats, frames, rate, stems.pointers());
            expect (! plan.usable && plan.reason.contains ("300 samples"), plan.reason);
            expectEquals (plan.measured.lagFrames, 300);
        }
    }

    void testMp3EndToEnd()
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::int64_t frames = rate / 2;

        auto makeStems = [frames] (int delay)
        {
            std::array<std::unique_ptr<SyntheticSource>, 4> stems;

            for (int i = 0; i < 4; ++i)
                stems[static_cast<size_t> (i)] = std::make_unique<SyntheticSource> (
                    rate,
                    frames,
                    [i, delay] (std::int64_t f, int c)
                    { return i == 0 && f >= delay ? fixtureTone (f - delay, c) : 0.0f; });

            return stems;
        };

        beginTest ("OriginalAlignment: the MP3 fixture plans to skip 1105 and verifies sample-exactly");
        {
            auto stems = makeStems (0);
            const auto plan = planOriginal (fixtureMp3(),
                                            "mp3",
                                            formats,
                                            frames,
                                            rate,
                                            { stems[0].get(), stems[1].get(), stems[2].get(), stems[3].get() });
            logMessage (plan.summary);
            expect (plan.usable, plan.reason);
            expectEquals (plan.leadingSkip, 576 + 529);
            expectEquals (plan.measured.lagFrames, 0);
            expect (plan.measured.correlation > 0.95, "correlation " + juce::String (plan.measured.correlation));
        }

        beginTest ("OriginalAlignment: stems that do not line up with the MP3's gapless offset disable A/B");
        {
            auto stems = makeStems (100); // as if the worker's decode were 100 samples later than JUCE's
            const auto plan = planOriginal (fixtureMp3(),
                                            "mp3",
                                            formats,
                                            frames,
                                            rate,
                                            { stems[0].get(), stems[1].get(), stems[2].get(), stems[3].get() });
            logMessage (plan.summary);
            expect (! plan.usable && plan.reason.contains ("not explain"), plan.reason);
        }
    }
};

OriginalAlignmentTests originalAlignmentTests;

//==============================================================================
/** A float of the unity sum, scaled; used when the original is a known multiple of the stems. */
std::int64_t findScaledRun (const Rendered& rendered, std::int64_t firstSongFrame, int runLength, float scale)
{
    for (std::int64_t i = 0; i + runLength <= rendered.size(); ++i)
    {
        if (rendered.left[static_cast<size_t> (i)] != scale * expectedUnitySum (firstSongFrame, 0))
            continue;

        bool all = true;

        for (int k = 0; k < runLength && all; ++k)
            all = rendered.left[static_cast<size_t> (i + k)] == scale * expectedUnitySum (firstSongFrame + k, 0)
               && rendered.right[static_cast<size_t> (i + k)] == scale * expectedUnitySum (firstSongFrame + k, 1);

        if (all)
            return i;
    }

    return -1;
}

PlaybackSources markerSourcesWithOriginal (std::int64_t frames, float originalScale, std::int64_t originalLength = -1)
{
    auto sources = makeMarkerSources (rate, frames);
    sources.original = std::make_unique<SyntheticSource> (rate,
                                                          originalLength < 0 ? frames : originalLength,
                                                          [originalScale] (std::int64_t f, int c)
                                                          { return originalScale * expectedUnitySum (f, c); });
    return sources;
}

/** Makes reads of part of a real file fail, as Windows fails a read of what another handle has locked. */
class UnreadablePart
{
public:
    explicit UnreadablePart (const juce::File& file)
        : handle (CreateFileW (file.getFullPathName().toWideCharPointer(),
                               GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr,
                               OPEN_EXISTING,
                               0,
                               nullptr))
    {
    }

    ~UnreadablePart() { CloseHandle (handle); }

    bool begin (juce::int64 firstByte, juce::int64 bytes)
    {
        place = {};
        place.Offset = static_cast<DWORD> (firstByte);
        size = static_cast<DWORD> (bytes);
        return LockFileEx (handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, size, 0, &place) != 0;
    }

    bool end() { return UnlockFileEx (handle, 0, size, 0, &place) != 0; }

private:
    const HANDLE handle;
    OVERLAPPED place {};
    DWORD size = 0;
};

/** Holds back every read until opened, like an original on storage that has stopped answering. */
struct GatedSource final : FrameSource
{
    GatedSource (std::int64_t frames, float scaleToUse, std::shared_ptr<juce::WaitableEvent> gateToUse)
        : length (frames),
          scale (scaleToUse),
          gate (std::move (gateToUse))
    {
    }

    int getSampleRate() const noexcept override { return rate; }
    std::int64_t getLengthInFrames() const noexcept override { return length; }

    bool read (std::int64_t startFrame, float* const* destination, int numFrames) override
    {
        gate->wait (20000);
        framesRead += numFrames;

        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < numFrames; ++i)
                destination[c][i] = startFrame + i < length ? scale * expectedUnitySum (startFrame + i, c) : 0.0f;

        return true;
    }

    const std::int64_t length;
    const float scale;
    const std::shared_ptr<juce::WaitableEvent> gate; // manual reset: stays open
    static inline std::atomic<std::int64_t> framesRead { 0 };
};

/** Answers only as many reads as it is allowed to, then hangs. */
struct RationedSource final : FrameSource
{
    RationedSource (std::int64_t frames, std::shared_ptr<std::atomic<int>> allowedToUse)
        : length (frames),
          allowed (std::move (allowedToUse))
    {
    }

    int getSampleRate() const noexcept override { return rate; }
    std::int64_t getLengthInFrames() const noexcept override { return length; }

    bool read (std::int64_t startFrame, float* const* destination, int numFrames) override
    {
        while (*allowed <= 0)
            juce::Thread::sleep (1);

        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < numFrames; ++i)
                destination[c][i] = 0.5f * expectedUnitySum (startFrame + i, c);

        --*allowed;
        return true;
    }

    const std::int64_t length;
    const std::shared_ptr<std::atomic<int>> allowed;
};

class OriginalABTests final : public juce::UnitTest
{
public:
    OriginalABTests()
        : juce::UnitTest ("OriginalAB", "snds")
    {
    }

    void runTest() override
    {
        testUnavailable();
        testIdenticalSignals();
        testExclusiveAndNoDoubling();
        testSeeksKeepOriginalAligned();
        testClickFree();
        testLoopAndMemory();
        testMp3Playback();
        testAttachWhilePlaying();
        testAttachWhilePaused();
        testAttachRefusals();
        testStallDuringStemMix();
        testSeekDuringStall();
        testChoosingAStalledOriginal();
        testStandingInGoesOn();
        testStartOnAnOriginalThatIsBack();
        testJoiningNearTheLoopSeam();
        testStallWhileHeard();
        testUnloadDuringStall();
        testFailedReads();
        testShareDrops();
        testUnreadableFiles();
    }

private:
    static constexpr std::int64_t length = rate * 6 + 11;

    void testUnavailable()
    {
        beginTest ("OriginalAB: without an original A/B is unavailable and playback is unchanged");
        PlaybackEngine engine;
        engine.prepare (44100.0, 512);
        expect (engine.load (makeMarkerSources (rate, 30000)));
        expect (! engine.hasOriginal());
        expect (! engine.setOriginalSelected (true));
        expect (! engine.isOriginalSelected());
        engine.play();
        const auto rendered = renderOffline (engine, 5000, 512);
        expect (findScaledRun (rendered, ramp - 1, 3000, 1.0f) >= 0
                || findScaledRun (rendered, ramp - 1, 3000, 1.0f) >= 0);
    }

    void testIdenticalSignals()
    {
        beginTest ("OriginalAB: an original equal to the stem sum gives identical output in both modes, through "
                   "toggles and seeks");
        PlaybackEngine engine;
        engine.prepare (44100.0, 512);
        expect (engine.load (markerSourcesWithOriginal (length, 1.0f)));
        expect (engine.hasOriginal());
        engine.play();
        Rendered rendered;
        juce::Random random (21);
        std::int64_t song = 0; // song frame of the next audible output frame

        for (int round = 0; round < 30; ++round)
        {
            engine.setOriginalSelected (round % 2 == 1);
            const auto block = renderOffline (engine, 700 + random.nextInt (3000), 256 + random.nextInt (500));
            rendered.left.insert (rendered.left.end(), block.left.begin(), block.left.end());
            rendered.right.insert (rendered.right.end(), block.right.begin(), block.right.end());
        }

        bool intact = true;

        for (size_t i = 0; i < rendered.left.size() && intact; ++i)
        {
            if (rendered.left[i] == 0.0f)
                continue;

            intact = isFadedCopy (rendered.left[i], expectedUnitySum (song, 0), ramp)
                  && isFadedCopy (rendered.right[i], expectedUnitySum (song, 1), ramp);

            if (intact)
                ++song;
        }

        expect (intact, "frame " + juce::String (song) + " differs between A and B");
        expectEquals (engine.getUnderrunCount(), 0);
    }

    void testExclusiveAndNoDoubling()
    {
        beginTest ("OriginalAB: only one source sounds at a time; the crossfade never exceeds either side");
        PlaybackEngine engine;
        engine.prepare (44100.0, 512);
        // The original is half the stem sum, so any doubling or leakage shows in the level.
        expect (engine.load (markerSourcesWithOriginal (length, 0.5f)));
        engine.play();
        Rendered all = renderOffline (engine, 6000, 512);
        const auto stemsStart = all.size();
        expect (findScaledRun (all, ramp - 1, 4000, 1.0f) >= 0, "stem mix plays by default, exactly");

        engine.setOriginalSelected (true);
        expect (engine.isOriginalSelected());
        const auto toOriginal = renderOffline (engine, 6000, 512);
        engine.setOriginalSelected (false);
        const auto backToStems = renderOffline (engine, 6000, 512);
        (void) stemsStart;

        // Song position of output frame i is i - (no silence here): frames are consecutive.
        auto classify = [&] (const Rendered& block,
                             std::int64_t firstSongFrame,
                             int& stemFrames,
                             int& originalFrames,
                             int& blended,
                             bool& bounded)
        {
            stemFrames = originalFrames = blended = 0;
            bounded = true;

            for (std::int64_t i = 0; i < block.size(); ++i)
            {
                const auto e = expectedUnitySum (firstSongFrame + i, 0);
                const auto v = block.left[static_cast<size_t> (i)];

                if (v == e)
                    ++stemFrames;
                else if (v == 0.5f * e)
                    ++originalFrames;
                else
                    ++blended;

                bounded = bounded && v <= e + 1.0e-6f && v >= 0.5f * e - 1.0e-6f;
            }
        };

        int stemFrames, originalFrames, blended;
        bool bounded;
        classify (toOriginal, all.size(), stemFrames, originalFrames, blended, bounded);
        logMessage ("to original: " + juce::String (stemFrames) + " stem / " + juce::String (blended) + " blended / "
                    + juce::String (originalFrames) + " original frames");
        expect (bounded, "never above the stem mix or below the original");
        expect (std::abs (blended - 1323) <= 3, "crossfade lasts about 30 ms: " + juce::String (blended));
        expect (originalFrames > 4000 && stemFrames < 700);

        classify (backToStems, all.size() + toOriginal.size(), stemFrames, originalFrames, blended, bounded);
        expect (bounded && std::abs (blended - 1323) <= 3);
        expect (stemFrames > 4000 && originalFrames < 700);

        // For comparison: an equal-power law on these correlated signals peaks 3 dB high mid-fade.
        const auto equalPowerPeak = std::cos (std::numbers::pi / 4.0) + std::sin (std::numbers::pi / 4.0);
        logMessage ("equal-power crossfade of aligned identical signals would peak at x"
                    + juce::String (equalPowerPeak, 3) + "; the sum-to-one law used here stays at x1.000");
    }

    void testSeeksKeepOriginalAligned()
    {
        beginTest ("OriginalAB: after any seek the original is exactly the same song frame as the stems");
        PlaybackEngine engine;
        engine.prepare (44100.0, 512);
        expect (engine.load (markerSourcesWithOriginal (length, 0.5f)));
        engine.play();
        juce::Random random (4);

        for (int round = 0; round < 16; ++round)
        {
            const bool original = round % 2 == 0;
            engine.setOriginalSelected (original);
            renderOffline (engine, 2500, 400); // let any crossfade finish
            const auto target = static_cast<std::int64_t> (random.nextInt (static_cast<int> (length - 20000)));
            engine.seek (target);
            const auto rendered = renderOffline (engine, 9000, 300 + round * 11);
            const auto start = findScaledRun (rendered, target + ramp - 1, 2000, original ? 0.5f : 1.0f);
            expect (start >= 0, juce::String (original ? "original" : "stems") + " from " + juce::String (target));
        }

        expectEquals (engine.getUnderrunCount(), 0);
    }

    void testClickFree()
    {
        beginTest ("OriginalAB: switching a tone between mixes does not click");
        PlaybackEngine engine;
        engine.prepare (48000.0, 512);

        PlaybackSources sources;
        sources.sampleRate = rate;
        sources.lengthFrames = rate * 8;

        for (auto& stem : sources.stems)
            stem = std::make_unique<SyntheticSource> (
                rate,
                rate * 8,
                [] (std::int64_t f, int)
                {
                    return 0.2f
                         * static_cast<float> (
                               std::sin (2.0 * std::numbers::pi * 1000.0 * static_cast<double> (f) / rate));
                });

        // Aligned, but 6 dB quieter: the switch is a level change on the same waveform.
        sources.original = std::make_unique<SyntheticSource> (
            rate,
            rate * 8,
            [] (std::int64_t f, int)
            {
                return 0.4f
                     * static_cast<float> (std::sin (2.0 * std::numbers::pi * 1000.0 * static_cast<double> (f) / rate));
            });

        expect (engine.load (std::move (sources)));
        engine.play();
        Rendered rendered = renderOffline (engine, 4000, 480);

        for (int round = 0; round < 12; ++round)
        {
            engine.setOriginalSelected (round % 2 == 0);
            const auto block = renderOffline (engine, 3000, 333);
            rendered.left.insert (rendered.left.end(), block.left.begin(), block.left.end());
        }

        double step = 0.0;

        for (size_t i = 1; i < rendered.left.size(); ++i)
            step = std::max (step, std::abs (static_cast<double> (rendered.left[i]) - rendered.left[i - 1]));

        logMessage ("largest sample step over 12 A/B switches: " + juce::String (step, 4));
        expect (step < 0.12, "step " + juce::String (step)); // the 0.8 tone itself moves 0.105 per sample
    }

    void testLoopAndMemory()
    {
        beginTest ("OriginalAB: looping works with the original selected, and memory is independent of length");
        PlaybackEngine engine;
        engine.prepare (44100.0, 512);
        expect (engine.load (markerSourcesWithOriginal (20037, 0.5f)));
        engine.setOriginalSelected (true);
        engine.setLooping (true);
        engine.play();
        const auto rendered = renderOffline (engine, 20037 * 3, 700);
        expect (! rendered.timedOut && engine.isPlaying());
        expectEquals (engine.getUnderrunCount(), 0);
        bool intact = true;

        for (std::int64_t i = 3000; i < rendered.size() && intact; ++i) // past the fades, away from the seams
        {
            const auto song = i % 20037;

            if (song > 400 && song < 20037 - 400)
                intact = rendered.left[static_cast<size_t> (i)] == 0.5f * expectedUnitySum (song, 0);
        }

        expect (intact);

        const auto shortBytes = engine.getReservedBytes();
        expect (engine.load (markerSourcesWithOriginal (std::int64_t { rate } * 3600 * 5, 0.5f)));
        expectEquals (static_cast<juce::int64> (engine.getReservedBytes()), static_cast<juce::int64> (shortBytes));
        expect (engine.getReservedBytes() < 10 * 1024 * 1024, "five streams stay under 10 MB");
        logMessage ("reserved memory with an original: "
                    + juce::String (static_cast<juce::int64> (engine.getReservedBytes())) + " bytes");

        beginTest ("OriginalAB: an original that is shorter than the song is padded with silence");
        expect (engine.load (markerSourcesWithOriginal (30000, 0.5f, 20000)));
        engine.setOriginalSelected (true);
        engine.play();
        const auto tail = renderOffline (engine, 29000, 512);
        expect (! tail.timedOut);
        expect (tail.left[27000] == 0.0f);
    }

    void testMp3Playback()
    {
        beginTest ("OriginalAB: the MP3 fixture plays aligned with ideal-tone stems (Original vs Stem Mix)");
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::int64_t frames = rate / 2;

        auto makeStem = [frames] (int index)
        {
            return std::make_unique<SyntheticSource> (
                rate, frames, [index] (std::int64_t f, int c) { return index == 0 ? fixtureTone (f, c) : 0.0f; });
        };

        std::array<std::unique_ptr<SyntheticSource>, 4> planningStems;

        for (int i = 0; i < 4; ++i)
            planningStems[static_cast<size_t> (i)] = makeStem (i);

        auto plan = planOriginal (
            fixtureMp3(),
            "mp3",
            formats,
            frames,
            rate,
            { planningStems[0].get(), planningStems[1].get(), planningStems[2].get(), planningStems[3].get() });
        expect (plan.usable, plan.reason);

        if (! plan.usable)
            return;

        // One engine per mode, so neither render carries a fade from the other.
        auto render = [&] (bool useOriginal)
        {
            auto again = planOriginal (
                fixtureMp3(),
                "mp3",
                formats,
                frames,
                rate,
                { planningStems[0].get(), planningStems[1].get(), planningStems[2].get(), planningStems[3].get() });
            PlaybackSources sources;
            sources.sampleRate = rate;
            sources.lengthFrames = frames;

            for (int i = 0; i < 4; ++i)
                sources.stems[static_cast<size_t> (i)] = makeStem (i);

            sources.original = std::move (again.source);
            PlaybackEngine engine;
            engine.prepare (44100.0, 512);
            expect (engine.load (std::move (sources)));
            expect (engine.setOriginalSelected (useOriginal));
            engine.play();
            return renderOffline (engine, rate / 2 - 100, 512);
        };

        const auto asOriginal = render (true);
        const auto asStems = render (false);

        double sum = 0.0;
        double peak = 0.0;
        int count = 0;

        for (std::int64_t i = 2000; i < asOriginal.size() - 2000; ++i)
        {
            const double d = asOriginal.left[static_cast<size_t> (i)] - asStems.left[static_cast<size_t> (i)];
            sum += d * d;
            peak = std::max (peak, std::abs (d));
            ++count;
        }

        const auto rms = std::sqrt (sum / count);
        logMessage ("Original vs Stem Mix on the MP3 fixture: rms difference " + juce::String (rms, 5) + ", peak "
                    + juce::String (peak, 4));
        expect (rms < 0.003 && peak < 0.02, "the two mixes are the same audio (only MP3 coding error differs)");
    }

    /** Renders at a pace the stems' prefetch keeps up with, without waiting for the original. */
    static void append (Rendered& all, PlaybackEngine& engine, int blocks)
    {
        for (int i = 0; i < blocks; ++i)
        {
            const auto block = renderOffline (engine, 512, 512, false);
            all.left.insert (all.left.end(), block.left.begin(), block.left.end());
            all.right.insert (all.right.end(), block.right.begin(), block.right.end());
            juce::Thread::sleep (2);
        }
    }

    static std::unique_ptr<GatedSource> gated (std::int64_t frames, const std::shared_ptr<juce::WaitableEvent>& gate)
    {
        return std::make_unique<GatedSource> (frames, 0.5f, gate);
    }

    void testAttachWhilePlaying()
    {
        beginTest ("OriginalAB: an original attached during looped playback, and slow to arrive, never disturbs the "
                   "stems, then fades in at the right frame");
        constexpr std::int64_t loopLength = 60013;
        const auto gate = std::make_shared<juce::WaitableEvent> (true);
        PlaybackEngine engine;
        engine.prepare (44100.0, 512);
        expect (engine.load (makeMarkerSources (rate, loopLength)));
        expect (engine.waitForReadAhead (512, 20000));
        engine.setLooping (true);
        engine.play();

        Rendered all;
        append (all, engine, 140); // into the second pass of the loop
        expect (engine.attachOriginal (gated (loopLength, gate)));
        expect (engine.hasOriginal() && engine.isPlaying() && ! engine.isOriginalSelected());
        append (all, engine, 40);
        expect (engine.setOriginalSelected (true)); // chosen before any of it has been read
        append (all, engine, 40);
        const auto opened = all.size();
        gate->signal();
        append (all, engine, 150);

        expectEquals (engine.getUnderrunCount(), 0);
        expect (engine.isPlaying() && engine.isLooping());

        // Every sample is the stem mix, then (once) a blend, then the original, always of the same song frame.
        std::int64_t firstBlend = -1, firstOriginal = -1;
        bool intact = true;

        for (std::int64_t i = ramp; i < all.size() && intact; ++i)
        {
            const auto song = i % loopLength;

            if (song < 400 || song > loopLength - 400)
                continue; // the dip around the loop seam

            const auto stems = expectedUnitySum (song, 0);
            const auto out = all.left[static_cast<size_t> (i)];

            if (firstOriginal < 0 && firstBlend < 0 && out == stems)
                continue;

            if (firstBlend < 0)
                firstBlend = i;

            if (firstOriginal < 0 && out == 0.5f * stems)
                firstOriginal = i;

            intact = firstOriginal >= 0 ? out == 0.5f * stems : (out <= stems && out >= 0.5f * stems);
        }

        expect (intact, "continuous and aligned");
        expect (firstBlend >= opened, "the stem mix plays until the original has arrived");
        expect (firstOriginal > firstBlend && firstOriginal - firstBlend < 1323 + 900, "then a 30 ms crossfade");
    }

    void testAttachWhilePaused()
    {
        beginTest ("OriginalAB: an original attached while paused keeps the playhead, and choosing it plays it from "
                   "the first sample");
        const auto gate = std::make_shared<juce::WaitableEvent> (true);
        PlaybackEngine engine;
        engine.prepare (44100.0, 512);
        expect (engine.load (makeMarkerSources (rate, length)));
        engine.setLooping (true);
        engine.play();
        renderOffline (engine, 30000, 512);
        engine.pause();
        renderOffline (engine, 1024, 512);
        const auto paused = engine.getPositionFrames();

        expect (engine.attachOriginal (gated (length, gate)));
        expect (! engine.isPlaying() && ! engine.isAudible() && engine.isLooping());
        expectEquals (static_cast<juce::int64> (engine.getPositionFrames()), static_cast<juce::int64> (paused));

        engine.setOriginalSelected (true);
        engine.play();
        Rendered early;
        append (early, engine, 10);
        expect (std::all_of (early.left.begin(), early.left.end(), [] (float v) { return v == 0.0f; }),
                "a start on the original waits for it instead of playing the other mix");

        gate->signal();
        const auto rendered = renderOffline (engine, 6000, 512);
        const auto held = 256 - paused % 256; // frames of the stem mix already taken for the output: not heard
        expect (findScaledRun (rendered, paused + held + ramp - 1, 3000, 0.5f) >= 0, "it resumes at the paused frame");
        expectEquals (engine.getUnderrunCount(), 0);

        beginTest ("OriginalAB: an attached original follows seeks like one that was loaded with the song");
        engine.setOriginalSelected (false);
        renderOffline (engine, 3000, 512);
        engine.seek (100000);
        expect (findScaledRun (renderOffline (engine, 6000, 512), 100000 + ramp - 1, 3000, 1.0f) >= 0);
        engine.setOriginalSelected (true);
        renderOffline (engine, 3000, 512);
        engine.seek (50000);
        expect (findScaledRun (renderOffline (engine, 6000, 512), 50000 + ramp - 1, 3000, 0.5f) >= 0);
    }

    void testAttachRefusals()
    {
        beginTest ("OriginalAB: attaching needs a loaded song without an original, at the same sample rate");
        const auto gate = std::make_shared<juce::WaitableEvent> (true);
        gate->signal();
        PlaybackEngine engine;
        engine.prepare (44100.0, 512);
        expect (! engine.attachOriginal (gated (30000, gate)));
        expect (engine.load (makeMarkerSources (rate, 30000)));
        expect (! engine.attachOriginal (nullptr));
        expect (! engine.attachOriginal (
            std::make_unique<SyntheticSource> (48000, 30000, [] (std::int64_t, int) { return 0.0f; })));
        expect (! engine.hasOriginal());
        const auto before = engine.getReservedBytes();
        expect (engine.attachOriginal (gated (30000, gate)));
        expect (engine.getReservedBytes() > before);
        expect (! engine.attachOriginal (gated (30000, gate)), "only one");
    }

    /** A looping song that plays Stem Mix with its original (half as loud) in step. */
    struct Playing
    {
        explicit Playing (std::int64_t songLength)
            : length (songLength)
        {
            gate->signal();
            engine.prepare (44100.0, 512);
            auto sources = makeMarkerSources (rate, length);
            sources.original = gated (length, gate);
            engine.setLooping (true);
            engine.load (std::move (sources));
            engine.waitForReadAhead (512, 20000);
            engine.play();
            append (all, engine, 20);
        }

        ~Playing() { gate->signal(); }

        void stall() { gate->reset(); }
        void recover() { gate->signal(); }
        void run (int blocks) { append (all, engine, blocks); }

        /** Whether [from, to) of the output is `scale` times the right song frames, bit for bit. */
        bool isExactly (float scale, std::int64_t from, std::int64_t to) const
        {
            for (auto i = from; i < to; ++i)
            {
                const auto song = i % length;

                if (song > 400 && song < length - 400 // away from the dip around the loop seam
                    && (all.left[static_cast<size_t> (i)] != scale * expectedUnitySum (song, 0)
                        || all.right[static_cast<size_t> (i)] != scale * expectedUnitySum (song, 1)))
                    return false;
            }

            return true;
        }

        const std::int64_t length;
        const std::shared_ptr<juce::WaitableEvent> gate = std::make_shared<juce::WaitableEvent> (true);
        PlaybackEngine engine;
        Rendered all;
    };

    static constexpr int stallBlocks = 400; // 4.6 s: more than the 2 s of read-ahead

    void testStallDuringStemMix()
    {
        beginTest (
            "OriginalAB: an original that stalls while Stem Mix plays costs no sound, through loop wraps, and is "
            "aligned when it is back");
        Playing song (60013);
        song.stall();
        song.run (stallBlocks);
        expectEquals (song.engine.getUnderrunCount(), 0);
        expect (song.isExactly (1.0f, ramp, song.all.size()), "the stem mix never stops or shifts");

        const auto before = GatedSource::framesRead.load();
        song.recover();
        song.run (60);
        const auto read = GatedSource::framesRead.load() - before;
        expect (read < 2 * rate + 60 * 512 + 8 * 4096, "what was missed is skipped, not read: " + juce::String (read));

        expect (song.engine.setOriginalSelected (true));
        const auto chosen = song.all.size();
        song.run (100);
        expect (song.isExactly (0.5f, chosen + 1323 + 512, song.all.size()), "sample-aligned");
        song.engine.setOriginalSelected (false);
        const auto back = song.all.size();
        song.run (100);
        expect (song.isExactly (1.0f, back + 1323 + 512, song.all.size()));
        expectEquals (song.engine.getUnderrunCount(), 0);
        expectEquals (static_cast<juce::int64> (song.engine.getPositionFrames()),
                      static_cast<juce::int64> (song.all.size() % song.length));

        beginTest ("OriginalAB: a song ends normally while its original stalls");
        Playing ending (length); // three times the read-ahead
        ending.engine.setLooping (false);
        ending.stall();
        ending.run (static_cast<int> (length / 512) + 20);
        expect (! ending.engine.isPlaying() && ending.engine.hasReachedEnd());
        expectEquals (ending.engine.getUnderrunCount(), 0);
    }

    void testSeekDuringStall()
    {
        beginTest ("OriginalAB: seeks are heard at once in Stem Mix while the original stalls, and it returns aligned");
        Playing song (length);
        song.stall();

        for (const std::int64_t target : { 150000, 20000, 90000 })
        {
            song.engine.seek (target);
            Rendered after;
            append (after, song.engine, 40);
            const auto start = findScaledRun (after, target + ramp - 1, 3000, 1.0f);
            expect (start >= 0 && start < 20 * 512, "audible after " + juce::String (start) + " frames");
        }

        song.recover();
        Rendered settle;
        append (settle, song.engine, 40);
        song.engine.setOriginalSelected (true);
        append (settle, song.engine, 20);
        const auto position = song.engine.getPositionFrames();
        Rendered original;
        append (original, song.engine, 20);
        expectEquals (static_cast<juce::int64> (findScaledRun (original, position, 5000, 0.5f)), (juce::int64) 0);
        expectEquals (song.engine.getUnderrunCount(), 0);
    }

    void testChoosingAStalledOriginal()
    {
        beginTest ("OriginalAB: choosing an original that has fallen behind keeps the stem mix until it has caught up");
        Playing song (60013);
        song.stall();
        song.run (stallBlocks);
        expect (! song.engine.isStemMixStandingIn(), "Stem Mix is what was chosen");
        song.engine.setOriginalSelected (true);
        song.run (50);
        const auto recovered = song.all.size();
        expect (song.isExactly (1.0f, ramp, recovered));
        expect (song.engine.isStemMixStandingIn(), "and the engine says that the stems play in its place");
        song.recover();
        song.run (150);
        expect (! song.engine.isStemMixStandingIn());
        expect (song.isExactly (0.5f, recovered + 80 * 512, song.all.size()), "then the original, aligned");
        bool bounded = true;

        for (auto i = recovered; i < song.all.size(); ++i)
            if (const auto frame = i % song.length; frame > 400 && frame < song.length - 400)
            {
                const auto stems = expectedUnitySum (frame, 0);
                const auto out = song.all.left[static_cast<size_t> (i)];
                bounded = bounded && out <= stems && out >= 0.5f * stems;
            }

        expect (bounded, "a crossfade, no gap");
        expectEquals (song.engine.getUnderrunCount(), 0);
    }

    void testStandingInGoesOn()
    {
        beginTest ("OriginalAB: stems that stand in for a stalled original go on through a seek, pause and play, a "
                   "device change and a replay, and the original joins when it is back");
        const std::pair<const char*, std::function<void (PlaybackEngine&)>> actions[] {
            { "seek", [] (PlaybackEngine& e) { e.seek (90000); } },
            { "pause and play",
              [] (PlaybackEngine& e)
              {
                  e.pause();
                  Rendered silence;
                  append (silence, e, 3);
                  e.play();
              } },
            { "device change",
              [] (PlaybackEngine& e)
              {
                  e.deviceStopped();
                  e.prepare (44100.0, 512);
                  e.play();
              } },
            { "replay after the end",
              [] (PlaybackEngine& e)
              {
                  e.setLooping (false);
                  e.seek (length);
                  Rendered silence;
                  append (silence, e, 10);
                  e.play();
              } }
        };

        for (const auto& [what, act] : actions)
        {
            Playing song (length);
            song.stall();
            song.run (stallBlocks);
            song.engine.setOriginalSelected (true);
            song.run (20);
            expect (song.engine.isStemMixStandingIn());
            act (song.engine);
            const auto position = song.engine.getPositionFrames();
            Rendered after;
            append (after, song.engine, 40);
            const auto start = findScaledRun (after, position + ramp - 1, 3000, 1.0f);
            expect (start >= 0 && start < 20 * 512, juce::String (what) + ": audible after " + juce::String (start));
            expect (song.engine.isStemMixStandingIn() && ! song.engine.isBuffering(), what);

            song.recover();
            append (after, song.engine, 150);
            const auto joined = song.engine.getPositionFrames();
            Rendered original;
            append (original, song.engine, 20);
            expectEquals (
                static_cast<juce::int64> (findScaledRun (original, joined, 5000, 0.5f)), (juce::int64) 0, what);
            expect (! song.engine.isStemMixStandingIn(), what);
            expectEquals (song.engine.getUnderrunCount(), 0, what);
        }

        beginTest ("OriginalAB: a seek while the original was heard waits for it, with no flash of the stems");
        Playing song (length);
        song.engine.setOriginalSelected (true);
        song.run (20);
        song.stall();
        song.engine.seek (90000);
        Rendered after;
        append (after, song.engine, 40);
        expect (std::all_of (after.left.begin() + 512, after.left.end(), [] (float v) { return v == 0.0f; }));
        expect (! song.engine.isStemMixStandingIn() && song.engine.isBuffering());
        song.recover();
        after = {};
        append (after, song.engine, 40);
        expect (findScaledRun (after, 90000 + ramp - 1, 3000, 0.5f) >= 0, "then it starts on the original");

        beginTest ("OriginalAB: a seek to the very end finishes the song though the chosen original never came");
        const auto gate = std::make_shared<juce::WaitableEvent> (true);
        PlaybackEngine engine;
        engine.prepare (44100.0, 512);
        engine.load (makeMarkerSources (rate, length));
        engine.attachOriginal (gated (length, gate));
        engine.setOriginalSelected (true);
        engine.play();
        append (after, engine, 20);
        expect (engine.isBuffering() && engine.isPlaying(), "the start waits for the original");
        engine.seek (length);
        append (after, engine, 5);
        expect (engine.hasReachedEnd() && ! engine.isPlaying());
        gate->signal();
    }

    void testStartOnAnOriginalThatIsBack()
    {
        beginTest ("OriginalAB: after the stems stood in, Play starts on an original that came back while nothing "
                   "sounded, with nothing of the stems");

        for (const double deviceRate : { 44100.0, 48000.0 })
            for (const int block : { 64, 512 })
                for (const bool stops : { false, true })
                {
                    const auto down = std::make_shared<std::atomic<Share>> (Share::up);
                    PlaybackEngine engine;
                    engine.prepare (deviceRate, 512);
                    PlaybackSources sources;
                    sources.sampleRate = rate;
                    sources.lengthFrames = length;

                    for (auto& stem : sources.stems)
                        stem =
                            std::make_unique<SyntheticSource> (rate, length, [] (std::int64_t, int) { return 0.1f; });

                    auto original = std::make_unique<SharedSource> (length, down);
                    original->level = -0.2f;
                    sources.original = std::move (original);
                    engine.load (std::move (sources));
                    engine.play();
                    renderOffline (engine, 4096);
                    *down = Share::hanging;
                    Rendered before;
                    append (before, engine, 250); // more than the 2 s of read-ahead
                    engine.setOriginalSelected (true);
                    append (before, engine, 20);
                    expect (engine.isStemMixStandingIn());

                    if (stops)
                        engine.stop();
                    else
                        engine.pause();

                    append (before, engine, 5);
                    *down = Share::up;
                    expect (engine.waitForReadAhead (8192, 20000));
                    engine.play();
                    const auto after = renderOffline (engine, 4096, block);
                    const auto what = juce::String (deviceRate) + " Hz, blocks of " + juce::String (block)
                                    + (stops ? ", Stop" : ", Pause");
                    const auto [lowest, highest] = std::minmax_element (after.left.begin(), after.left.end());
                    expect (*highest < 0.001f, what + ": stems at " + juce::String (*highest, 4));
                    expect (*lowest < -0.19f && *lowest > -0.21f, what + ": the original at " + juce::String (*lowest));
                    const auto step = largestStep (after.left);
                    expect (step < 2.0 * 0.2 / ramp, what + ": a step of " + juce::String (step, 4));
                    const auto silent = std::find_if (
                        after.left.begin(), after.left.end(), [] (float v) { return std::abs (v) > 0.0001f; });
                    expect (silent - after.left.begin() < 512, what + ": it starts at once");
                }
    }

    void testJoiningNearTheLoopSeam()
    {
        beginTest ("OriginalAB: an original that has only the last frames before the loop seam does not join, and a "
                   "hang after them costs no sound");
        constexpr std::int64_t lap = 2 * rate;
        const auto allowed = std::make_shared<std::atomic<int>> (0);
        {
            PlaybackEngine engine;
            engine.prepare (44100.0, 256);
            engine.setLooping (true);
            engine.load (makeMarkerSources (rate, lap));
            engine.play();
            Rendered output;

            append (output, engine, 10);
            engine.attachOriginal (std::make_unique<RationedSource> (lap, allowed));
            engine.setOriginalSelected (true);

            while (output.size() < lap - 3000)
                append (output, engine, 1);

            *allowed = 2; // the read in progress, of frames missed by now, and the rest of the lap

            for (int i = 0; i < 5000 && *allowed > 0; ++i)
                juce::Thread::sleep (1);

            expectEquals (allowed->load(), 0);
            juce::Thread::sleep (20);
            append (output, engine, 100);
            expectEquals (engine.getUnderrunCount(), 0);
            expect (engine.isStemMixStandingIn());
            *allowed = 1 << 20;
        }

        beginTest ("OriginalAB: in a loop shorter than the safe read-ahead the original still joins");
        Playing song (5003);
        song.stall();
        song.run (stallBlocks);
        song.recover();
        song.engine.setOriginalSelected (true);
        song.run (150);
        const auto joined = song.all.size();
        song.run (50);
        expect (song.isExactly (0.5f, joined, song.all.size()));
        expect (! song.engine.isStemMixStandingIn());
    }

    void testStallWhileHeard()
    {
        beginTest ("OriginalAB: an original that stalls while it is heard waits, never swapping the mix in, unless "
                   "Stem Mix is chosen");
        Playing song (length);
        song.engine.setOriginalSelected (true);
        song.run (20);
        song.stall();
        song.run (stallBlocks);
        expectEquals (song.engine.getUnderrunCount(), 1);
        expect (song.engine.isBuffering() && song.engine.isPlaying());
        const auto held = song.engine.getPositionFrames();
        expect (std::all_of (song.all.left.end() - 5000, song.all.left.end(), [] (float v) { return v == 0.0f; }));

        song.engine.setOriginalSelected (false);
        Rendered mix;
        append (mix, song.engine, 20);
        expect (findScaledRun (mix, held + ramp - 1, 3000, 1.0f) >= 0, "Stem Mix goes on from there at once");
        expectEquals (song.engine.getUnderrunCount(), 1);
    }

    /** Counts itself out, to show that a stem's file would be closed. */
    struct CountedSource final : FrameSource
    {
        explicit CountedSource (std::unique_ptr<FrameSource> innerToUse)
            : inner (std::move (innerToUse))
        {
            ++alive;
        }

        ~CountedSource() override { --alive; }
        int getSampleRate() const noexcept override { return inner->getSampleRate(); }
        std::int64_t getLengthInFrames() const noexcept override { return inner->getLengthInFrames(); }

        bool read (std::int64_t startFrame, float* const* destination, int numFrames) override
        {
            return inner->read (startFrame, destination, numFrames);
        }

        std::unique_ptr<FrameSource> inner;
        static inline std::atomic<int> alive { 0 };
    };

    void testUnloadDuringStall()
    {
        beginTest ("OriginalAB: unloading or replacing a song while its original stalls returns at once with the stems "
                   "closed");
        const auto gate = std::make_shared<juce::WaitableEvent> (true);

        for (const bool replace : { false, true })
        {
            PlaybackEngine engine;
            engine.prepare (44100.0, 512);
            auto sources = makeMarkerSources (rate, length);

            for (auto& stem : sources.stems)
                stem = std::make_unique<CountedSource> (std::move (stem));

            sources.original = std::make_unique<CountedSource> (gated (length, gate));
            expect (engine.load (std::move (sources)));
            juce::Thread::sleep (50); // the original's thread is in its first read
            const auto start = juce::Time::getMillisecondCounterHiRes();

            if (replace)
                expect (engine.load (makeMarkerSources (rate, length)));
            else
                engine.unload();

            const auto elapsed = juce::Time::getMillisecondCounterHiRes() - start;
            expect (elapsed < 1000.0, juce::String (elapsed) + " ms");
            expectEquals (CountedSource::alive.load(), 1, "only the original is left, to its own thread");
            gate->signal();

            for (int i = 0; i < 400 && CountedSource::alive > 0; ++i)
                juce::Thread::sleep (5);

            expectEquals (CountedSource::alive.load(), 0, "and it is closed when the read returns");
            gate->reset();
        }
    }

    /** What a network share does: answers, hangs, or fails every read. */
    enum class Share
    {
        up,
        hanging,
        failing
    };

    struct SharedSource final : FrameSource
    {
        SharedSource (std::int64_t frames, std::shared_ptr<std::atomic<Share>> shareToUse)
            : length (frames),
              share (std::move (shareToUse))
        {
        }

        int getSampleRate() const noexcept override { return rate; }
        std::int64_t getLengthInFrames() const noexcept override { return length; }

        bool read (std::int64_t startFrame, float* const* destination, int numFrames) override
        {
            while (*share == Share::hanging)
                juce::Thread::sleep (1);

            const bool inSpot = badSpot >= startFrame && badSpot < startFrame + numFrames;
            const auto scale = *share == Share::failing || inSpot ? 0.0f : 0.5f;

            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < numFrames; ++i)
                    destination[c][i] =
                        level != 0.0f && scale > 0.0f ? level : scale * expectedUnitySum (startFrame + i, c);

            return scale > 0.0f;
        }

        const std::int64_t length;
        const std::shared_ptr<std::atomic<Share>> share;
        std::int64_t badSpot = -1; // a read of this frame always fails
        float level = 0.0f;        // other than 0: every sample is this
    };

    /** A song whose original (half as loud) is on a share. Blocks of 512, 0.4 s of read-ahead. */
    struct OnShare
    {
        explicit OnShare (std::int64_t badSpot = -1)
            : engine (config())
        {
            engine.prepare (44100.0, 512);
            auto sources = makeMarkerSources (rate, rate * 60);
            auto original = std::make_unique<SharedSource> (rate * 60, share);
            original->badSpot = badSpot;
            sources.original = std::move (original);
            engine.load (std::move (sources));
            engine.play();
        }

        ~OnShare() { *share = Share::up; }

        static PlaybackConfig config()
        {
            PlaybackConfig config;
            config.ioChunkFrames = 1024;
            config.readAheadSeconds = 0.4;
            config.safeReadAheadSeconds = 0.1;
            return config;
        }

        /** Waits for all reads, which fail at once or arrive. */
        void run (int blocks)
        {
            const auto more = renderOffline (engine, blocks * 512, 512);
            all.left.insert (all.left.end(), more.left.begin(), more.left.end());
        }

        /** How many frames of [from, to) are `scale` times the right song frame. */
        std::int64_t count (float scale, std::int64_t from, std::int64_t to) const
        {
            std::int64_t frames = 0;

            for (auto i = from; i < to; ++i)
                frames += all.left[static_cast<size_t> (i)] == scale * expectedUnitySum (i, 0) ? 1 : 0;

            return frames;
        }

        const std::shared_ptr<std::atomic<Share>> share = std::make_shared<std::atomic<Share>> (Share::up);
        PlaybackEngine engine;
        Rendered all;
    };

    void testFailedReads()
    {
        beginTest ("OriginalAB: an original that is not heard never joins on frames that could not be read");

        for (const bool chosenBefore : { false, true })
        {
            OnShare song;
            song.run (20);

            if (chosenBefore) // while it hangs, as a share does before it gives errors
            {
                *song.share = Share::hanging;
                append (song.all, song.engine, 60);
                song.engine.setOriginalSelected (true);
                append (song.all, song.engine, 20);
                expect (song.engine.isStemMixStandingIn());
            }

            *song.share = Share::failing;
            song.run (60);
            song.engine.setOriginalSelected (true);
            song.run (400);
            const auto recovered = static_cast<std::int64_t> (song.all.left.size());
            expectEquals (static_cast<juce::int64> (song.count (1.0f, ramp, recovered)),
                          static_cast<juce::int64> (recovered - ramp),
                          "the stems play on");
            expect (song.engine.isStemMixStandingIn(), "and the engine says so");

            *song.share = Share::up;
            song.run (60);
            const auto joined = static_cast<std::int64_t> (song.all.left.size());
            song.run (60);
            expectEquals (static_cast<juce::int64> (song.count (0.5f, joined, joined + 60 * 512)),
                          static_cast<juce::int64> (60 * 512),
                          "then the original, on the right frame");
            expect (! song.engine.isStemMixStandingIn());
            expectEquals (song.engine.getUnderrunCount(), 0);
        }

        beginTest ("OriginalAB: one unreadable spot keeps an original that is not heard out only until it is past");
        {
            constexpr std::int64_t spot = 40000;
            OnShare song (spot);
            song.run (static_cast<int> (spot / 512) - 20); // the spot has been read ahead
            song.engine.setOriginalSelected (true);
            song.run (10);
            expect (song.engine.isStemMixStandingIn());
            song.run (30);
            expect (! song.engine.isStemMixStandingIn());
            expectEquals (static_cast<juce::int64> (song.count (1.0f, ramp, spot)),
                          static_cast<juce::int64> (spot - ramp),
                          "the stems play up to the spot");
            expectEquals (static_cast<juce::int64> (song.count (0.0f, ramp, spot + 5000)), (juce::int64) 0, "no gap");
            const auto from = static_cast<std::int64_t> (song.all.left.size());
            song.run (20);
            expectEquals (static_cast<juce::int64> (song.count (0.5f, from, from + 20 * 512)), (juce::int64) 20 * 512);
        }

        beginTest ("OriginalAB: an original that is heard is silent where it could not be read, and goes on");
        {
            constexpr std::int64_t spot = 40000;
            OnShare song (spot);
            song.engine.setOriginalSelected (true);
            song.run (100);
            const auto chunk = spot / 1024 * 1024;
            expectEquals (static_cast<juce::int64> (song.count (0.5f, 5000, chunk)),
                          static_cast<juce::int64> (chunk - 5000));
            expect (std::all_of (song.all.left.begin() + chunk,
                                 song.all.left.begin() + chunk + 1024,
                                 [] (float v) { return v == 0.0f; }));
            expectEquals (static_cast<juce::int64> (song.count (0.5f, chunk + 1024, 100 * 512)),
                          static_cast<juce::int64> (100 * 512 - chunk - 1024));

            *song.share = Share::failing;
            song.run (300);
            expect (song.all.left.back() == 0.0f && ! song.engine.isStemMixStandingIn());
            *song.share = Share::up;
            song.run (60);
            const auto from = static_cast<std::int64_t> (song.all.left.size());
            song.run (20);
            expectEquals (static_cast<juce::int64> (song.count (0.5f, from, from + 20 * 512)), (juce::int64) 20 * 512);
            expectEquals (song.engine.getUnderrunCount(), 0);
        }
    }

    void testUnreadableFiles()
    {
        constexpr int chunk = 1024;
        const auto testdata = juce::File (SNDS_TESTDATA_DIR);
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        ScopedTempDirectory temp;

        for (const juce::String container : { "wav", "mp3" })
        {
            beginTest ("OriginalAB: " + container + " data that cannot be read is a failed read, not silence");
            const auto file = temp.child ("original." + container);
            expect (testdata.getChildFile ("asking42much-excerpt." + container).copyFileTo (file));
            juce::String error;
            auto stem = openFrameSource (testdata.getChildFile ("asking42much-excerpt.wav"), formats, error);
            expect (stem != nullptr, error);

            if (stem == nullptr)
                return;

            const auto frames = stem->getLengthInFrames();
            const auto silence = [] (std::int64_t, int) { return 0.0f; };
            SyntheticSource silent (rate, frames, silence);
            auto plan =
                planOriginal (file, container, formats, frames, rate, { stem.get(), &silent, &silent, &silent });
            expect (plan.usable, plan.reason);

            if (! plan.usable)
                return;

            const auto chunks = static_cast<int> (frames / chunk);
            std::vector<float> left (chunk), right (chunk);
            float* channels[2] = { left.data(), right.data() };
            std::vector<std::vector<float>> whole;
            bool ok = true;

            for (int i = 0; i <= chunks; ++i)
            {
                ok = plan.source->read (static_cast<std::int64_t> (i) * chunk, channels, chunk) && ok;
                whole.push_back (left);
            }

            expect (ok, "a healthy file has no failed reads, up to and past its end");

            int failed = 0;
            juce::String wrong;
            bool startsUp = true; // an MP3 decoder does, for a moment, wherever it begins

            // Reads one chunk: either exactly what the healthy file gives, or a failure.
            const auto readChunk = [&] (int i)
            {
                const bool read = plan.source->read (static_cast<std::int64_t> (i) * chunk, channels, chunk);
                failed += read ? 0 : 1;

                if (read && left != whole[static_cast<size_t> (i)] && ! (startsUp && container == "mp3"))
                    wrong << i << " is not what the file holds, ";

                startsUp = ! read;
                return read;
            };

            UnreadablePart part (file);

            for (int i = 0; i <= chunks; ++i)
            {
                if (i == 100)
                    expect (part.begin (0, file.getSize()));

                if (i == 200)
                    expect (part.end());

                if (! readChunk (i) && i >= 200)
                    wrong << i << " still fails, ";
            }

            expect (failed > 60, juce::String (failed) + " failed reads");

            // A bad spot, for good, in a file that was not read before: JUCE's MP3 decoder does not know its frames.
            const auto open = [file]
            {
                juce::AudioFormatManager basicFormats;
                basicFormats.registerBasicFormats();
                return openCheckedReader (file, basicFormats);
            };
            plan.source = std::make_unique<ReaderFrameSource> (open(), plan.leadingSkip, frames, open);
            failed = 0;
            startsUp = true;
            bool recovered = false;
            expect (part.begin (file.getSize() / 2, 4096));

            for (int i = 0; i <= chunks; ++i)
                recovered = readChunk (i);

            // That decoder does not find its way after a gap. It must not say it did.
            expect (container == "wav" ? recovered && failed > 0 && failed < 5 : failed > 0,
                    juce::String (failed) + " failed reads");
            startsUp = true;

            for (int i = 20; i < 40; ++i)
                if (! readChunk (i))
                    wrong << i << " fails after seeking back, ";

            expect (part.end());
            expect (wrong.isEmpty(), wrong);
            logMessage (container + ": " + juce::String (failed) + " failed reads around 4 kB that cannot be read");
        }

        beginTest ("OriginalAB: an MP3 that comes back after failed reads is in its place, or still counts as failed");
        {
            const auto file = temp.child ("again.mp3");
            expect (testdata.getChildFile ("asking42much-excerpt.mp3").copyFileTo (file));
            const auto open = [file]
            {
                juce::AudioFormatManager basicFormats;
                basicFormats.registerBasicFormats();
                return openCheckedReader (file, basicFormats);
            };
            constexpr int mp3Frame = 1152;
            constexpr int chunks = 200;
            std::vector<float> left (mp3Frame), right (mp3Frame);
            float* channels[2] = { left.data(), right.data() };
            std::vector<float> whole;
            ReaderFrameSource healthy (open());

            for (int i = 0; i <= chunks; ++i)
            {
                expect (healthy.read (static_cast<std::int64_t> (i) * mp3Frame, channels, mp3Frame));
                whole.insert (whole.end(), left.begin(), left.end());
            }

            UnreadablePart part (file);

            // After an outage at chunk 100 all of the file is back, or all but a part that a new reader must pass.
            // A new JUCE reader that is sent to a multiple of 1152 samples comes in one MP3 frame late.
            for (const int shift : { 0, 1, 2 })
                for (const bool allBack : { true, false })
                {
                    ReaderFrameSource source (open(), 0, -1, open);
                    int good = 0, misplaced = 0;

                    for (int i = 0; i < chunks; ++i)
                    {
                        if (i == 100)
                            expect (part.begin (0, file.getSize()));

                        if (i == 120)
                            expect (part.end() && (allBack || part.begin (file.getSize() / 8, 4096)));

                        const auto start = static_cast<std::int64_t> (i) * mp3Frame + shift;
                        const bool read = source.read (start, channels, mp3Frame);

                        if (i > 121 && read) // the decoder starts up in the first chunk after an outage
                        {
                            ++good;
                            misplaced += std::equal (left.begin(), left.end(), whole.begin() + start) ? 0 : 1;
                        }
                    }

                    expectEquals (misplaced, 0, "shift " + juce::String (shift));
                    expect (allBack ? good == chunks - 122 : true, juce::String (good) + " good reads");

                    if (! allBack)
                        expect (part.end());
                }

            // Two damaged frame headers. JUCE's decoder loses a few frames at each, but must not be seconds away.
            juce::MemoryBlock bytes;
            expect (file.loadFileAsData (bytes));
            auto* const data = static_cast<juce::uint8*> (bytes.getData());
            const auto damageAfter = [&] (size_t position)
            {
                constexpr int kbps[] = { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0 };

                for (; position + 2000 < bytes.getSize(); ++position)
                {
                    const auto* const header = data + position;
                    const auto next =
                        static_cast<size_t> (144000 * kbps[header[2] >> 4] / 44100 + ((header[2] >> 1) & 1));

                    if (header[0] == 0xff && header[1] == 0xfb && next > 4 && header[next] == 0xff
                        && header[next + 1] == 0xfb)
                    {
                        data[position + 2] &= 0x0f; // no bit rate
                        return true;
                    }
                }

                return false;
            };
            expect (damageAfter (bytes.getSize() / 8) && damageAfter (bytes.getSize() / 4));
            expect (file.replaceWithData (bytes.getData(), bytes.getSize()));

            for (const bool outage : { false, true })
            {
                ReaderFrameSource source (open(), 0, -1, open);
                int good = 0, farAway = 0;

                for (int i = 0; i < chunks; ++i)
                {
                    if (outage && i == 140)
                        expect (part.begin (0, file.getSize()));

                    if (outage && i == 145)
                        expect (part.end());

                    const bool read = source.read (static_cast<std::int64_t> (i) * mp3Frame, channels, mp3Frame);

                    if (i < 150 || i % 10 != 0 || ! read)
                        continue;

                    constexpr int reach = 8 * mp3Frame;
                    const auto expected = whole.begin() + i * mp3Frame;
                    const auto from = expected - reach;
                    const auto to = expected + std::min<std::int64_t> (reach, whole.end() - expected - 256);
                    float closest = 1.0e9f;

                    for (auto at = from; at < to; ++at)
                    {
                        float difference = 0.0f;

                        for (int n = 0; n < 256 && difference < closest; ++n)
                            difference += std::abs (at[n] - left[static_cast<size_t> (n)]);

                        closest = std::min (closest, difference);
                    }

                    ++good;
                    farAway += closest < 256 * 0.001f ? 0 : 1;
                }

                expect (good > 0, "it plays on after the damage");
                expectEquals (farAway, 0, outage ? "damage, then an outage" : "damage only");
            }
        }

        beginTest ("OriginalAB: an MP3 with a large blank gap costs little per retry, and stays failed after it");
        {
            struct Counting final : juce::InputStream
            {
                Counting (const juce::MemoryBlock& block, juce::int64& counter)
                    : stream (block, false),
                      total (counter)
                {
                }

                juce::int64 getTotalLength() override { return stream.getTotalLength(); }
                bool isExhausted() override { return stream.isExhausted(); }
                juce::int64 getPosition() override { return stream.getPosition(); }
                bool setPosition (juce::int64 position) override { return stream.setPosition (position); }

                int read (void* destination, int count) override
                {
                    const auto done = stream.read (destination, count);
                    total += done;
                    return done;
                }

                juce::MemoryInputStream stream;
                juce::int64& total;
            };

            juce::MemoryBlock bytes;
            expect (testdata.getChildFile ("asking42much-excerpt.mp3").loadFileAsData (bytes));
            const juce::MemoryBlock gap (64 * 1024, true); // more than JUCE looks ahead for the next frame
            bytes.insert (gap.getData(), gap.getSize(), bytes.getSize() / 4);
            juce::int64 total = 0;
            const auto open = [&]
            {
                juce::MP3AudioFormat mp3;
                auto stream = std::make_unique<CheckedInputStream> (std::make_unique<Counting> (bytes, total));
                return std::unique_ptr<juce::AudioFormatReader> (mp3.createReaderFor (stream.release(), true));
            };
            ReaderFrameSource source (open(), 0, -1, open);
            const auto last = source.getLengthInFrames() - 40000;
            std::vector<float> left (4096), right (4096);
            float* channels[2] = { left.data(), right.data() };
            total = 0;
            expect (! source.read (last - 4096, channels, 4096), "past the gap");
            bool heard = false;

            for (int i = 0; i < 5; ++i) // each opens the file again
                heard = heard || source.read (last + i * 37, channels, 37);

            expect (! heard, "still past the gap");
            logMessage ("blank gap: " + juce::String (total) + " bytes read, of a file of "
                        + juce::String (bytes.getSize()));
            expect (total < 20 * static_cast<juce::int64> (bytes.getSize()), "work for 5 retries past the gap");
            expect (source.read (0, channels, 37), "before the gap");
        }

        beginTest ("OriginalAB: a reader that opens its file by itself is kept after a failed read");
        {
            struct SelfOpening final : juce::AudioFormatReader
            {
                SelfOpening()
                    : AudioFormatReader (nullptr, "test")
                {
                    sampleRate = rate;
                    bitsPerSample = 32;
                    lengthInSamples = 1000;
                    numChannels = 2;
                    usesFloatingPointData = true;
                }

                bool readSamples (int* const*, int, int, juce::int64, int) override { return ++reads > 1; }

                int reads = 0;
            };

            int reopened = 0;
            ReaderFrameSource source (std::make_unique<SelfOpening>(),
                                      0,
                                      -1,
                                      [&]
                                      {
                                          ++reopened;
                                          return std::make_unique<SelfOpening>();
                                      });
            std::vector<float> left (10), right (10);
            float* channels[2] = { left.data(), right.data() };
            expect (! source.read (0, channels, 10));
            expect (source.read (10, channels, 10));
            expectEquals (reopened, 0);
        }

        beginTest ("OriginalAB: an original that cannot be read while it is checked is not blamed on the stems");
        auto stems = makeMarkerSources (rate, rate);
        SharedSource away (rate, std::make_shared<std::atomic<Share>> (Share::failing));
        const auto measured = measureAlignment (
            away,
            { stems.stems[0].get(), stems.stems[1].get(), stems.stems[2].get(), stems.stems[3].get() },
            rate,
            rate);
        expect (measured.readFailed && ! measured.measurable);
    }

    void testShareDrops()
    {
        beginTest ("OriginalAB: the original's share dropping out at any time, and coming back, never leaves a wrong "
                   "sample, a stuck transport or a slow close");
        constexpr std::int64_t songLength = rate * 60;
        constexpr int block = 512;
        PlaybackConfig config;
        config.ioChunkFrames = 1024;
        config.readAheadSeconds = 0.4;
        config.safeReadAheadSeconds = 0.1;
        PlaybackEngine engine (config);
        engine.prepare (44100.0, block);
        std::shared_ptr<std::atomic<Share>> share;
        std::vector<std::shared_ptr<std::atomic<Share>>> shares;
        double slowestClose = 0.0;

        const auto load = [&]
        {
            share = std::make_shared<std::atomic<Share>> (Share::up);
            shares.push_back (share);
            auto sources = makeMarkerSources (rate, songLength);
            sources.original = std::make_unique<SharedSource> (songLength, share);
            const auto start = juce::Time::getMillisecondCounterHiRes();
            expect (engine.load (std::move (sources)));
            slowestClose = std::max (slowestClose, juce::Time::getMillisecondCounterHiRes() - start);
        };

        load();
        juce::Random random (41);
        juce::String problem;
        int stoodIn = 0, silenced = 0, waited = 0;
        bool mayBeUnread = false; // the original may be heard as silence: failed reads
        std::vector<float> scratch (block);
        float* scratchChannels[2] = { scratch.data(), scratch.data() };

        for (int round = 0; round < workload (40, 1500) && problem.isEmpty(); ++round)
        {
            bool wantsOriginal = random.nextBool();
            int rampLeft = 0;  // frames in which the sound may fade in
            int blendLeft = 0; // frames in which it may be the other mix, or between the two

            const auto run = [&] (int blocks)
            {
                for (int i = 0; i < blocks && problem.isEmpty(); ++i)
                {
                    const auto deadline = juce::Time::getMillisecondCounter() + 20000;

                    while (! engine.waitForReadAhead (block, -1, *share == Share::up))
                    {
                        if (juce::Time::getMillisecondCounter() > deadline)
                        {
                            problem = "the streams stopped being read";
                            return;
                        }

                        juce::Thread::yield();
                    }

                    const auto from = engine.getPositionFrames();
                    std::vector<float> left (block), right (block);
                    float* channels[2] = { left.data(), right.data() };
                    engine.process (channels, 2, block);
                    const auto played = static_cast<int> (engine.getPositionFrames() - from);

                    if (engine.isStemMixStandingIn())
                    {
                        ++stoodIn;
                        mayBeUnread = false; // the stems never give way to silence
                        blendLeft = 1323 + 2 * block;
                    }

                    for (int k = 0; k < block && problem.isEmpty(); ++k)
                    {
                        const auto sample = left[static_cast<size_t> (k)];
                        const auto stems = expectedUnitySum (from + k, 0);
                        const auto exact = wantsOriginal ? 0.5f * stems : stems;
                        const bool mayBeSilent = rampLeft > 0 || (mayBeUnread && (wantsOriginal || blendLeft > 0));
                        const auto lowest = mayBeSilent ? 0.0f : blendLeft > 0 ? 0.5f * stems : exact;
                        const auto highest = blendLeft > 0 ? stems : exact;

                        if (k >= played ? sample != 0.0f : (sample < lowest || sample > highest))
                            problem = "round " + juce::String (round) + ", song frame " + juce::String (from + k) + ": "
                                    + juce::String (sample, 6) + " instead of " + juce::String (exact, 6);

                        if (k < played)
                        {
                            rampLeft = std::max (0, rampLeft - 1);
                            blendLeft = std::max (0, blendLeft - 1);
                            silenced += sample == 0.0f ? 1 : 0;
                        }
                    }

                    if (played < block)
                    {
                        rampLeft = ramp;
                        ++waited;

                        if (! wantsOriginal && blendLeft == 0) // a crossfade still needs the original
                            problem = "the stem mix was held up";
                    }
                }
            };

            mayBeUnread = false;
            engine.setOriginalSelected (wantsOriginal);
            engine.pause();
            engine.process (scratchChannels, 2, block);
            engine.seek (random.nextInt (static_cast<int> (songLength / 2)));
            engine.play();
            rampLeft = ramp;
            run (random.nextInt (40));

            *share = random.nextBool() ? Share::hanging : Share::failing;
            mayBeUnread = *share == Share::failing;
            const int outage = random.nextInt (120);
            run (outage);

            if (random.nextInt (3) == 0)
            {
                wantsOriginal = ! wantsOriginal; // the listener tries the other one

                if (wantsOriginal && outage > 40)
                    mayBeUnread = false; // all that was read ahead is used up, so the stems have to stand in

                engine.setOriginalSelected (wantsOriginal);
                blendLeft = 1323 + 2 * block;
                run (random.nextInt (40));
            }

            if (*share == Share::hanging && random.nextBool()) // storage that hung gives up
            {
                mayBeUnread = ! engine.isStemMixStandingIn();
                *share = Share::failing;
                run (random.nextInt (80));
            }

            if (round % 8 == 7)
            {
                load(); // another song is opened while the share is away
                continue;
            }

            // What failed to be read may still be in the 0.4 s of read-ahead. After that every sample is right.
            *share = Share::up;
            run (40);
            mayBeUnread = false;
            blendLeft = 0;
            run (10);

            if (problem.isEmpty() && (! engine.isPlaying() || engine.isBuffering() || engine.isStemMixStandingIn()))
                problem = "round " + juce::String (round) + ": the transport is stuck";
        }

        for (auto& each : shares)
            *each = Share::up;

        expect (problem.isEmpty(), problem);
        expect (stoodIn > 0 && waited > 0 && silenced > 0, "the run covered what it is for");
        expect (slowestClose < 1000.0, juce::String (slowestClose) + " ms");
        logMessage (juce::String (stoodIn) + " blocks of stems in place of the original, " + juce::String (waited)
                    + " blocks of waiting, slowest close " + juce::String (slowestClose, 1) + " ms");
    }
};

OriginalABTests originalABTests;
} // namespace
} // namespace snds
