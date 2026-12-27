#include <juce_core/juce_core.h>

#include "DspHeavy.h"
#include "PlaybackTestKit.h"
#include "audio/PlaybackEngine.h"

#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <numeric>
#include <thread>
#include <utility>
#include <vector>

namespace snds
{
namespace
{
using namespace snds::audio;
using namespace snds::test;

constexpr int rate = 44100;
constexpr int chunk = 256;          // PlaybackConfig::chunkFrames
constexpr int seam = 221;           // the 5 ms dip at each side of the loop seam
constexpr int fade = 1323;          // the 30 ms Original / Stem Mix crossfade
constexpr int safeReadAhead = 4410; // smallConfig()
constexpr int readAhead = 17640;    // likewise

/** What reaches a device that runs at the song's rate (the song's own samples) or at another (converted). The
    reference converter is computed in double precision straight from the filter's definition in Resampler.cpp:
    a Kaiser-windowed sinc, normalised for every phase. */
struct Output
{
    explicit Output (int rateToUse)
        : deviceRate (rateToUse),
          ramp (rampFrames (rateToUse))
    {
        const auto divisor = std::gcd (rate, deviceRate);
        up = deviceRate / divisor;
        down = rate / divisor;

        if (up == down)
            return;

        const double cutoff = 0.929 * std::min (1.0, static_cast<double> (up) / down);
        constexpr double beta = 9.0;
        halfWidth = static_cast<int> (std::ceil (40.0 / cutoff));

        for (int phase = 0; phase < up; ++phase)
        {
            double sum = 0.0;

            for (int tap = 1 - halfWidth; tap <= halfWidth; ++tap)
            {
                const auto x = std::abs ((static_cast<double> (phase) / up - tap) * cutoff);
                const auto angle = juce::MathConstants<double>::pi * x;
                const auto r = x / 40.0;
                weights.push_back (r >= 1.0 ? 0.0
                                            : (x == 0.0 ? 1.0 : std::sin (angle) / angle)
                                                  * std::cyl_bessel_i (0.0, beta * std::sqrt (1.0 - r * r)));
                sum += weights.back();
            }

            for (auto i = weights.size() - static_cast<size_t> (2 * halfWidth); i < weights.size(); ++i)
                weights[i] /= sum;
        }
    }

    /** The song frame, counted from the last seek, that output `n` lies in. */
    std::int64_t frameOf (std::int64_t n) const { return n * down / up; }

    /** The table in Resampler.cpp is linear between points 1/512 apart, which is off by at most
        (1/512)^2 / 8 * pi^2 / 3 = 1.6e-6 per tap. Over 88 taps of samples below 0.5 that is 7e-5 at worst. One
        frame out of place changes the markers by 7e-4 or more. */
    float tolerance() const { return up == down ? 1.0e-6f : 7.0e-5f; }

    int deviceRate, ramp;
    int up = 1, down = 1; // device frames per song frames
    int halfWidth = 0;    // how far ahead of the output the converter reads
    std::vector<double> weights;
};

PlaybackConfig smallConfig()
{
    PlaybackConfig config;
    config.ioChunkFrames = 1024;
    config.readAheadSeconds = 0.4; // short, so that a stall soon bites
    config.safeReadAheadSeconds = 0.1;
    return config;
}

/** How the storage behind some sources behaves; shared with sources the engine may outlive the song with. */
struct Storage
{
    std::atomic<bool> stalled { false };
    std::atomic<bool> slow { false };
    std::atomic<bool> failing { false };
};

struct StoredSource final : FrameSource
{
    StoredSource (std::shared_ptr<Storage> storageToUse, std::int64_t frames, SyntheticSource::Generator generator)
        : storage (std::move (storageToUse)),
          signal (rate, frames, std::move (generator))
    {
    }

    int getSampleRate() const noexcept override { return rate; }
    std::int64_t getLengthInFrames() const noexcept override { return signal.getLengthInFrames(); }

    bool read (std::int64_t startFrame, float* const* destination, int numFrames) override
    {
        if (storage->slow && ++reads % 8 == 0)
            juce::Thread::sleep (1);

        while (storage->stalled)
            juce::Thread::sleep (1);

        const bool failing = storage->failing;
        signal.read (failing ? -numFrames : startFrame, destination, numFrames); // zeros before the start
        return ! failing;
    }

    const std::shared_ptr<Storage> storage;
    SyntheticSource signal;
    int reads = 0;
};

/** Always negative, so it cannot be mistaken for the stem mix, which is always positive. */
float originalMarker (std::int64_t frame, int channel)
{
    return -static_cast<float> ((frame * 11 + 29 * channel) % 8191 + 1) / 16384.0f;
}

struct Frame
{
    float left, right;
    bool operator== (const Frame&) const = default;
};

/** What the engine is told, and what surely has arrived from storage, during one block. */
struct Conditions
{
    std::int64_t length = 0;
    std::int64_t originalLength = 0;
    bool looping = false;
    bool originalWanted = false;
    bool stemsArrived = true;
    bool originalArrived = true;
    bool originalBack = true;     // enough of it to start on, if it was behind
    bool originalReadable = true; // and none of it is silence in place of what could not be read
    const Output* output = nullptr;
};

/** How far the engine's output was from a model's. Not part of its state. */
struct Error
{
    float largest = 0.0f;
    bool operator== (const Error&) const { return true; }
};

/** One possible state of a correct engine: the transport, one sample at a time. */
struct Model
{
    std::int64_t next = 0;    // song frame the next chunk starts at
    std::int64_t start = 0;   // song frame of the last seek
    std::int64_t emitted = 0; // device frames heard since then
    std::int64_t taken = 0;   // song frames taken since then
    std::int64_t waitingSeek = -1;
    std::int64_t position = 0;
    int gain = 0;                 // 0 silent .. Output::ramp
    int blend = 0;                // 0 stem mix .. fade original
    std::int64_t silentUntil = 0; // what was taken before a start on another mix is not heard
    int sinceWrap = seam;         // frames since the loop seam
    int underruns = 0;
    bool playing = false;
    bool adopted = false; // something was rendered since the last seek
    bool ready = false;
    bool ending = false;
    bool atEnd = false;
    bool standingIn = false; // the last chunk was stem mix because the chosen original was still behind
    Error error;
    bool saysEnded = false;    // hasReachedEnd(): a restart of the device leaves it standing
    std::vector<Frame> recent; // the last frames taken that may still be heard

    bool operator== (const Model&) const = default;

    void jumpTo (std::int64_t frame)
    {
        next = start = position = frame;
        emitted = taken = silentUntil = 0;
        gain = 0;
        sinceWrap = seam;
        adopted = ready = ending = atEnd = false;
        waitingSeek = -1;
        recent.clear();
    }

    void seek (std::int64_t frame)
    {
        saysEnded = false;

        if (gain == 0)
            return jumpTo (frame);

        waitingSeek = position = frame; // after the fade-out
    }

    void play (const Conditions& now)
    {
        if (saysEnded || (position >= now.length && ! now.looping))
            seek (0);

        playing = true;
    }

    void takeChunk (const Conditions& now, bool withOriginal, bool failed = false)
    {
        const auto count = static_cast<int> (std::min<std::int64_t> (chunk, now.length - next));

        for (int i = 0; i < count; ++i)
        {
            const auto song = next + i;
            Frame frame { expectedUnitySum (song, 0), expectedUnitySum (song, 1) };

            if (withOriginal)
            {
                blend += now.originalWanted ? (blend < fade ? 1 : 0) : (blend > 0 ? -1 : 0);
                const auto inside = song < now.originalLength && ! failed;
                const auto weight =
                    static_cast<float> (0.5 - 0.5 * std::cos (juce::MathConstants<double>::pi * blend / fade));
                frame.left += weight * ((inside ? originalMarker (song, 0) : 0.0f) - frame.left);
                frame.right += weight * ((inside ? originalMarker (song, 1) : 0.0f) - frame.right);
            }

            auto dip = 1.0f;

            if (now.looping && now.length - song < seam)
                dip = static_cast<float> (now.length - song) / seam;

            if (sinceWrap + 1 < seam)
                dip *= static_cast<float> (sinceWrap + 1) / seam;

            sinceWrap = std::min (seam, sinceWrap + 1);
            recent.push_back ({ frame.left * dip, frame.right * dip });
        }

        next += count;
        taken += count;
        standingIn = now.originalWanted && ! withOriginal;
    }

    /** The next output lies exactly on a song frame and needs one more only by its position, not its sound (that
        frame's weight is 0). The engine adds up its position in floating point, so it may go on or not. */
    bool isUndecided (const Output& output) const
    {
        return ! ending && output.halfWidth > 0 && emitted * output.down % output.up == 0
            && output.frameOf (emitted) + output.halfWidth == taken;
    }

    /** Whether the next output needs no further chunk. */
    bool canEmit (const Output& output) const
    {
        return ending ? emitted * output.down < taken * output.up : output.frameOf (emitted) + output.halfWidth < taken;
    }

    Frame emit (const Output& output)
    {
        const auto first = taken - static_cast<std::int64_t> (recent.size());
        const auto at = [&] (std::int64_t frame)
        { return frame < first || frame >= taken ? Frame {} : recent[static_cast<size_t> (frame - first)]; };
        const auto centre = output.frameOf (emitted);

        if (output.up == output.down)
        {
            ++emitted;
            return at (centre);
        }

        const auto* weight = output.weights.data() + (emitted * output.down % output.up) * 2 * output.halfWidth;
        double left = 0.0, right = 0.0;

        for (auto frame = centre - output.halfWidth + 1; frame <= centre + output.halfWidth; ++frame, ++weight)
        {
            const auto sample = at (frame);
            left += *weight * sample.left;
            right += *weight * sample.right;
        }

        ++emitted;
        return { static_cast<float> (left), static_cast<float> (right) };
    }

    void forget (const Output& output)
    {
        const auto first = taken - static_cast<std::int64_t> (recent.size());
        const auto heard = std::min (taken, output.frameOf (emitted) - output.halfWidth);

        if (heard > first)
            recent.erase (recent.begin(), recent.begin() + (heard - first));
    }

    void finishBlock (const Conditions& now)
    {
        if (! ready || atEnd)
            gain = 0;

        if (waitingSeek >= 0 && gain == 0)
            return jumpTo (waitingSeek);

        if (adopted && waitingSeek < 0)
        {
            const auto raw = start + std::min (taken, now.output->frameOf (emitted)); // no further than the song
            position = atEnd ? now.length : raw % now.length;

            if (position == 0 && raw > 0 && ! now.looping)
                position = now.length;

            saysEnded = atEnd;
        }

        if (atEnd)
            playing = false;
    }
};

/** Follows every state a correct engine could be in. There is more than one only where it depends on
    whether a read has just arrived; output that none of them explains is wrong. */
class Oracle
{
public:
    explicit Oracle (Model first) { models.push_back (std::move (first)); }

    template <typename Change>
    void apply (Change&& change)
    {
        for (auto& model : models)
            change (model);
    }

    /** True if some allowed behaviour gives exactly this block. */
    bool explains (const std::vector<float>& left,
                   const std::vector<float>& right,
                   int numFrames,
                   const Conditions& now,
                   const PlaybackEngine& engine)
    {
        std::vector<Model> after;

        for (auto& model : models)
            render (std::move (model), left, right, numFrames, now, after);

        models.clear();

        for (auto& model : after)
        {
            if (model.position != engine.getPositionFrames() || model.playing != engine.isPlaying()
                || model.saysEnded != engine.hasReachedEnd() || model.underruns != engine.getUnderrunCount()
                || (model.gain > 0) != engine.isAudible()
                || (model.gain > 0 && model.standingIn && now.originalWanted) != engine.isStemMixStandingIn())
                continue;

            if (const auto same = std::find (models.begin(), models.end(), model); same == models.end())
                models.push_back (std::move (model));
            else
                same->error.largest = std::min (same->error.largest, model.error.largest);
        }

        if (models.empty())
            return false;

        largestError = std::min_element (models.begin(),
                                         models.end(),
                                         [] (auto& a, auto& b) { return a.error.largest < b.error.largest; })
                           ->error.largest;
        return models.size() < 100;
    }

    // How often each situation really came up.
    float largestError = 0.0f;
    std::int64_t soundingFrames = 0, blendedFrames = 0, blocksWaiting = 0, mixKept = 0, startsStandingIn = 0,
                 chunksFailed = 0, startsBack = 0;

private:
    struct Branch
    {
        Model model;
        int produced = 0;
        bool goesOn = false; // where that is undecided
    };

    void render (Model model,
                 const std::vector<float>& left,
                 const std::vector<float>& right,
                 int numFrames,
                 const Conditions& now,
                 std::vector<Model>& after)
    {
        const auto silentFrom = [&] (int from)
        {
            for (int i = from; i < numFrames; ++i)
                if (left[static_cast<size_t> (i)] != 0.0f || right[static_cast<size_t> (i)] != 0.0f)
                    return false;

            return true;
        };

        const auto finish = [&] (Model done, int produced)
        {
            if (! silentFrom (produced))
                return;

            done.finishBlock (now);
            after.push_back (std::move (done));
        };

        const auto& output = *now.output;
        const int target = model.playing && model.waitingSeek < 0 ? output.ramp : 0;

        if (model.gain == 0 && target == 0)
            return finish (std::move (model), 0);

        if (model.gain == 0)
        {
            if (! model.ready && model.sinceWrap == 0 && ! now.looping)
                model.next = now.length; // the lap that was about to begin is not wanted any more

            model.adopted = true;
        }

        const int limit = target == 0 ? std::min (numFrames, model.gain) : numFrames;
        std::vector<Branch> open;

        const auto start = [&] (Model started, int blend)
        {
            // Only the chosen mix is heard, from its first frame on.
            if (blend != started.blend)
                started.silentUntil = started.taken;

            started.blend = blend;

            // A start waits for its read-ahead: the stems, and the original only if it is to be heard.
            if (! now.stemsArrived || (blend > 0 && ! now.originalArrived))
            {
                auto waiting = started;
                waiting.ready = false;
                finish (std::move (waiting), 0);
                ++blocksWaiting;
            }

            started.ready = true;
            open.push_back ({ std::move (started) });
        };

        if (model.gain > 0)
            open.push_back ({ std::move (model) });
        else if (! now.originalWanted || ! model.standingIn)
            start (std::move (model), now.originalWanted ? fade : 0);
        else
        {
            // The stems stood in for the original. They go on only if it is not back, or if nothing is left of it.
            if (! now.originalBack || (model.next >= now.length && ! now.looping))
            {
                start (model, 0);
                ++startsStandingIn;
            }
            else
                ++startsBack;

            model.standingIn = false;
            start (std::move (model), fade);
        }

        while (! open.empty())
        {
            auto [state, produced, goesOn] = std::move (open.back());
            open.pop_back();

            // Play what the frames taken so far allow.
            bool matches = true;
            int count = 0;

            for (; produced < limit && matches && (state.canEmit (output) || std::exchange (goesOn, false));
                 ++count, ++produced)
            {
                const bool silent = state.emitted * output.down < state.silentUntil * output.up;

                if (state.gain < target && ! silent)
                    ++state.gain;

                const auto gain = silent ? 0.0f : static_cast<float> (state.gain) / static_cast<float> (output.ramp);

                if (state.gain > target)
                    --state.gain;

                const auto expected = state.emit (output);
                const auto at = static_cast<size_t> (produced);
                const auto error =
                    std::max (std::abs (left[at] - gain * expected.left), std::abs (right[at] - gain * expected.right));
                matches = error < output.tolerance();

                if (matches)
                    state.error.largest = std::max (state.error.largest, error);
            }

            if (! matches)
                continue;

            state.forget (output);
            soundingFrames += count;
            blendedFrames += state.blend > 0 && state.blend < fade ? count : 0;

            if (produced == limit)
            {
                if (const auto raw = state.start + std::min (state.taken, output.frameOf (state.emitted));
                    target == 0 && ! now.looping && raw > 0 && raw % now.length == 0)
                    state.atEnd = true; // the fade-out used up the song

                finish (std::move (state), produced);
                continue;
            }

            if (state.isUndecided (output))
                open.push_back ({ state, produced, true });

            if (state.next >= now.length)
            {
                if (! now.looping)
                    state.ending = true;
                else if (! state.ending)
                    state.next = state.sinceWrap = 0;
            }

            if (state.ending)
            {
                if (state.canEmit (output))
                {
                    open.push_back ({ std::move (state), produced }); // what the converter still holds
                    continue;
                }

                state.atEnd = true;
                finish (std::move (state), produced);
                continue;
            }

            // The next chunk. Only what is heard may be missing, and only if it may not have arrived.
            const bool originalHeard = state.blend > 0;

            if (! now.stemsArrived || (originalHeard && ! now.originalArrived))
            {
                auto starved = state;
                starved.ready = false;
                ++starved.underruns;
                finish (std::move (starved), produced);
            }

            const bool originalInvolved = originalHeard || now.originalWanted;

            if (! originalHeard && now.originalWanted && ! (now.originalArrived && now.originalReadable))
            {
                auto held = state; // chosen, but still behind or unreadable: the stem mix goes on
                held.takeChunk (now, false);
                open.push_back ({ std::move (held), produced });
                ++mixKept;
            }

            if (originalHeard && ! now.originalReadable && state.next < now.originalLength)
            {
                auto silent = state; // only what is heard already may turn out to be silence
                silent.takeChunk (now, true, true);
                open.push_back ({ std::move (silent), produced });
                ++chunksFailed;
            }

            state.takeChunk (now, originalInvolved);
            open.push_back ({ std::move (state), produced });
        }
    }

    std::vector<Model> models;
};

class EngineModelTests final : public juce::UnitTest
{
public:
    EngineModelTests()
        : juce::UnitTest ("EngineModel", "snds")
    {
    }

    void runTest() override
    {
        beginTest (
            "EngineModel: under random control, stalls, failing and slow reads, at 22.05 to 96 kHz, every sample "
            "and position is one a correct engine could give");

        // SNDS_MODEL_SEEDS=<first>-<last> runs other seeds, for example to repeat one that failed.
        const auto chosen = juce::SystemStats::getEnvironmentVariable ("SNDS_MODEL_SEEDS", {});
        const auto first = chosen.isEmpty() ? 1 : chosen.getIntValue();
        const auto last =
            chosen.isEmpty() ? workload (12, 200) : chosen.fromLastOccurrenceOf ("-", false, false).getIntValue();
        int failed = 0;

        for (int seed = first; seed <= last && failed < 5; ++seed)
            if (const auto problem = runSeed (seed); problem.isNotEmpty())
            {
                ++failed;
                expect (false, "seed " + juce::String (seed) + ": " + problem);
            }

        logMessage (juce::String (last - first + 1) + " seeds: " + juce::String (sounding / rate) + " s of sound, "
                    + juce::String (blended) + " crossfaded frames, " + juce::String (waits) + " waiting blocks, "
                    + juce::String (kept) + " chunks of stem mix while the original was behind, "
                    + juce::String (stoodIn) + " starts with the stems still standing in, " + juce::String (startedBack)
                    + " with the original back, " + juce::String (unread) + " chunks heard that may be failed reads, "
                    + juce::String (underruns) + " underruns; largest difference "
                    + juce::String (largestError * 1.0e6f, 1) + "e-6");

        if (chosen.isEmpty())
            expect (blended > 0 && waits > 0 && kept > 0 && stoodIn > 0 && startedBack > 0 && unread > 0
                        && underruns > 0,
                    "the run covered what it is for");

        testRacingCallback();
    }

private:
    /** The same controls against a callback on its own thread. What sounds when is then a matter of timing, so
        this checks that the engine survives it and is exact again afterwards. */
    void testRacingCallback()
    {
        beginTest ("EngineModel: control calls, new songs and a stalling original racing the callback leave a correct "
                   "engine");
        constexpr std::int64_t length = 50021;
        const auto stems = std::make_shared<Storage>();
        std::vector<std::shared_ptr<Storage>> originals;
        PlaybackEngine engine (smallConfig());
        engine.prepare (rate, 512);

        const auto makeOriginal = [&]
        {
            originals.push_back (std::make_shared<Storage>());
            return std::make_unique<StoredSource> (originals.back(), length, originalMarker);
        };

        const auto load = [&] (bool withOriginal)
        {
            PlaybackSources sources;
            sources.sampleRate = rate;
            sources.lengthFrames = length;

            for (int stem = 0; stem < stemCount; ++stem)
                sources.stems[static_cast<size_t> (stem)] = std::make_unique<StoredSource> (
                    stems, length, [stem] (std::int64_t f, int c) { return stemMarker (stem, f, c); });

            if (withOriginal)
                sources.original = makeOriginal();

            engine.load (std::move (sources));
        };

        load (true);
        std::atomic<bool> stop { false };
        std::atomic<bool> bounded { true };
        std::thread audio (
            [&]
            {
                std::vector<float> left (512), right (512);
                float* channels[2] = { left.data(), right.data() };

                for (int block = 0; ! stop; ++block)
                {
                    engine.process (channels, 2, 1 + block * 37 % 512);

                    for (const auto sample : left)
                        if (! (std::abs (sample) <= 0.5f))
                            bounded = false;

                    if (block % 8 == 0)
                        juce::Thread::sleep (1);
                }
            });

        juce::Random random (40);
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + workload (1000.0, 60000.0);

        while (juce::Time::getMillisecondCounterHiRes() < deadline)
        {
            switch (random.nextInt (13))
            {
                case 0:
                case 1:
                    engine.seek (random.nextInt (static_cast<int> (length) + 1));
                    break;
                case 2:
                    engine.pause();
                    break;
                case 3:
                    engine.setLooping (random.nextBool());
                    break;
                case 4:
                case 5:
                    engine.setOriginalSelected (random.nextBool());
                    break;
                case 6:
                    engine.attachOriginal (makeOriginal());
                    break;
                case 7:
                    if (random.nextInt (8) == 0)
                        load (random.nextBool());
                    break;
                case 8:
                    if (! originals.empty())
                        originals.back()->stalled = random.nextBool();
                    break;
                case 9:
                    engine.deviceStopped();
                    engine.prepare (rate, 512);
                    break;
                case 10:
                    if (! originals.empty())
                        originals.back()->failing = random.nextBool();
                    break;
                default:
                    engine.play();
                    break;
            }

            if (random.nextInt (3) == 0)
                juce::Thread::sleep (random.nextInt (4));
        }

        stop = true;
        audio.join();

        for (auto& storage : originals)
            storage->stalled = false;

        expect (bounded, "every sample is finite and no louder than either mix");
        engine.setLooping (false);
        load (true);

        for (const bool original : { false, true })
        {
            engine.stop();
            renderOffline (engine, 2048, 512);
            engine.setOriginalSelected (original);
            engine.seek (20000);
            engine.play();
            const auto rendered = renderOffline (engine, 8000, 480);
            bool exact = ! rendered.timedOut;

            for (int i = rampFrames (rate); i < 8000 && exact; ++i)
                exact = rendered.left[static_cast<size_t> (i)]
                     == (original ? originalMarker (20000 + i, 0) : expectedUnitySum (20000 + i, 0));

            expect (exact, original ? "the original" : "the stem mix");
        }
    }

    /** Like waitForReadAhead(), without its sleeps: they would be most of the run. */
    static bool arrives (PlaybackEngine& engine, int frames, bool includingOriginal, bool patient)
    {
        const auto deadline = juce::Time::getMillisecondCounter() + 20000;

        while (! engine.waitForReadAhead (frames, -1, includingOriginal))
        {
            if (! patient || juce::Time::getMillisecondCounter() > deadline)
                return false;

            juce::Thread::yield();
        }

        return true;
    }

    /** Returns what went wrong, or nothing. */
    juce::String runSeed (int seed)
    {
        juce::Random random (seed);
        const auto stems = std::make_shared<Storage>();
        auto original = std::make_shared<Storage>();
        PlaybackEngine engine (smallConfig());
        const auto& output = outputs[static_cast<size_t> (seed) % outputs.size()];
        const auto toDevice = [&] (int songFrames) { return songFrames * output.up / output.down + 1; };
        engine.prepare (output.deviceRate, 1024);
        Conditions now;
        now.output = &output;
        bool attached = false;
        std::vector<std::shared_ptr<Storage>> abandoned;

        const auto makeOriginal = [&]
        {
            const std::int64_t lengths[] { now.length, now.length, now.length / 3, 10, now.length + 5000 };
            now.originalLength = lengths[random.nextInt (5)];
            attached = true;
            return std::make_unique<StoredSource> (original, now.originalLength, originalMarker);
        };

        const auto load = [&]
        {
            const std::int64_t lengths[] { 500 + random.nextInt (3000),
                                           10000 + random.nextInt (20000),
                                           60000 + random.nextInt (60000) };
            now.length = lengths[random.nextInt (3)];
            now.originalWanted = attached = false;
            PlaybackSources sources;
            sources.sampleRate = rate;
            sources.lengthFrames = now.length;

            for (int stem = 0; stem < stemCount; ++stem)
                sources.stems[static_cast<size_t> (stem)] = std::make_unique<StoredSource> (
                    stems, now.length, [stem] (std::int64_t f, int c) { return stemMarker (stem, f, c); });

            if (random.nextInt (4) > 0)
                sources.original = makeOriginal();

            engine.load (std::move (sources));
            Model fresh;
            return fresh;
        };

        Oracle oracle (load());
        std::vector<float> left (1024), right (1024);
        juce::String history;
        juce::String problem;
        bool waitForOriginal = false;
        bool originalCurrent = false;
        bool originalJoinable = false;
        std::int64_t playedSinceFailure = readAhead + chunk; // all read-ahead of the time of failures is gone

        const auto note = [&] (const juce::String& what) { history = (history + " " + what).getLastCharacters (400); };

        const auto run = [&] (int blocks, int numFrames)
        {
            for (int block = 0; block < blocks && problem.isEmpty(); ++block)
            {
                // Beyond this much, anything the engine needs in the block has certainly arrived.
                const auto needed = toDevice (safeReadAhead + 2 * chunk + output.halfWidth) + numFrames;
                now.stemsArrived = arrives (engine, needed, false, ! stems->stalled);

                if (! now.stemsArrived && ! stems->stalled)
                    problem = "the stems stopped being read";

                const bool wait = waitForOriginal && ! stems->stalled && ! original->stalled;
                const bool arrived = arrives (engine, needed, true, wait);

                if (! arrived && wait)
                    problem = "the original stopped being read";

                // An original that was behind is moved up to the playhead by a block, so only read-ahead that
                // is still there after one is known to be of the right frames.
                const bool catchesUp = numFrames >= toDevice (2 * chunk) && now.stemsArrived && engine.isPlaying();
                now.originalArrived = arrived && originalCurrent;
                originalCurrent = arrived && (originalCurrent || catchesUp);
                const bool readable = ! original->failing && playedSinceFailure >= readAhead + chunk;
                now.originalBack = arrived && readable;
                now.originalReadable = readable && originalJoinable;
                originalJoinable = readable && arrived && (originalJoinable || catchesUp);

                const auto before = engine.getPositionFrames();
                float* channels[2] = { left.data(), right.data() };
                engine.process (channels, 2, numFrames);

                if (const auto after = engine.getPositionFrames(); after > before)
                    playedSinceFailure += after - before;

                if (problem.isEmpty() && ! oracle.explains (left, right, numFrames, now, engine))
                    problem = "a block of " + juce::String (numFrames) + " after position " + juce::String (before)
                            + " is wrong; now " + juce::String (engine.getPositionFrames()) + " of "
                            + juce::String (now.length);

                if (! wait && now.originalWanted)
                    juce::Thread::sleep (random.nextInt (50) == 0 ? 1 : 0); // let some reads arrive, not all
            }
        };

        const auto choose = [&] (bool wantsOriginal)
        {
            now.originalWanted = wantsOriginal;
            note (wantsOriginal ? "original" : "mix");
            engine.setOriginalSelected (wantsOriginal);
        };

        const auto play = [&]
        {
            note ("play");
            engine.play();
            oracle.apply ([&] (Model& model) { model.play (now); });
        };

        for (int step = 0; step < 150 && problem.isEmpty(); ++step)
        {
            switch (random.nextInt (24))
            {
                case 0:
                case 1:
                case 2:
                case 3:
                {
                    const std::int64_t targets[] { random.nextInt (static_cast<int> (now.length)),
                                                   random.nextInt (static_cast<int> (now.length)),
                                                   now.length - random.nextInt (400),
                                                   random.nextInt (4) == 0 ? now.length : 0 };
                    const auto target = targets[random.nextInt (4)];
                    note ("seek " + juce::String (target));
                    engine.seek (target);
                    oracle.apply ([&] (Model& model) { model.seek (target); });
                    break;
                }
                case 4:
                case 5:
                    now.looping = ! now.looping;
                    note (now.looping ? "loop" : "loop-off");
                    engine.setLooping (now.looping);
                    break;
                case 6:
                case 7:
                case 8:
                    if (attached)
                        choose (! now.originalWanted);
                    break;
                case 9:
                    note ("pause");
                    engine.pause();
                    oracle.apply ([] (Model& model) { model.playing = false; });
                    break;
                case 10:
                    note ("stop");
                    engine.stop();
                    oracle.apply (
                        [] (Model& model)
                        {
                            model.playing = false;
                            model.seek (0);
                        });
                    break;
                case 11:
                case 12:
                    note ("original-stalls");
                    original->stalled = true;
                    break;
                case 13:
                case 14:
                    note ("original-back");
                    original->stalled = false;
                    waitForOriginal = random.nextBool();
                    break;
                case 21:
                case 22:
                    if (original->failing.exchange (random.nextInt (3) == 0) || original->failing)
                        playedSinceFailure = 0;

                    note (original->failing ? "original-fails" : "original-reads");
                    break;
                case 23:
                    if (attached && ! stems->stalled)
                    {
                        note ("original-back-in-a-pause");
                        choose (false);
                        play();
                        original->stalled = true;
                        run (50, 512); // more than the read-ahead
                        choose (true);
                        run (1, 512);
                        engine.pause();
                        oracle.apply ([] (Model& model) { model.playing = false; });
                        run (2, 512);
                        original->stalled = false;
                        waitForOriginal = true;
                    }
                    break;
                case 15:
                    original->slow = random.nextBool();
                    note (original->slow ? "original-slow" : "original-fast");
                    break;
                case 16:
                    stems->slow = random.nextBool();
                    break;
                case 17:
                    stems->stalled = ! stems->stalled;
                    note (stems->stalled ? "stems-stall" : "stems-back");
                    break;
                case 18:
                    if (! attached)
                    {
                        note ("attach");
                        engine.attachOriginal (makeOriginal());
                    }
                    break;
                case 19:
                    note ("device-restart");
                    engine.deviceStopped();
                    engine.prepare (output.deviceRate, 1024);
                    oracle.apply (
                        [] (Model& model)
                        {
                            model.playing = false;
                            model.jumpTo (model.position);
                        });
                    break;
                case 20:
                    if (random.nextInt (6) == 0)
                    {
                        note ("load");
                        stems->stalled = false;
                        abandoned.push_back (std::exchange (original, std::make_shared<Storage>())); // may be stalled
                        oracle.apply ([fresh = load()] (Model& model) { model = fresh; });
                    }
                    break;
                default:
                    break;
            }

            if (! engine.isPlaying() && random.nextInt (3) > 0)
                play();

            const int sizes[] { 64, 441, 512, 1024, 1 + random.nextInt (1024) };
            run (1 + random.nextInt (16), sizes[random.nextInt (5)]);

            if (stems->stalled && random.nextInt (3) == 0)
                stems->stalled = false;
        }

        // Whatever happened: with the storage well again, the chosen mix plays from the start.
        stems->stalled = original->stalled = original->failing = false;
        stems->slow = original->slow = false;
        waitForOriginal = true;
        engine.stop();
        oracle.apply (
            [] (Model& model)
            {
                model.playing = false;
                model.seek (0);
            });
        run (3, 512);
        engine.play();
        oracle.apply ([&] (Model& model) { model.play (now); });
        run (60, 512);

        for (auto& storage : abandoned)
            storage->stalled = false;

        largestError = std::max (largestError, oracle.largestError);
        sounding += oracle.soundingFrames * output.down / output.up;
        blended += oracle.blendedFrames;
        waits += oracle.blocksWaiting;
        kept += oracle.mixKept;
        stoodIn += oracle.startsStandingIn;
        unread += oracle.chunksFailed;
        startedBack += oracle.startsBack;
        underruns += engine.getUnderrunCount();
        return problem.isEmpty() ? problem : problem + "; last:" + history;
    }

    const std::array<Output, 5> outputs {
        Output (rate), Output (48000), Output (96000), Output (22050), Output (32000)
    }; // taken in turn
    float largestError = 0.0f;
    std::int64_t sounding = 0, blended = 0, waits = 0, kept = 0, stoodIn = 0, unread = 0, startedBack = 0,
                 underruns = 0;
};

EngineModelTests engineModelTests;
} // namespace
} // namespace snds
