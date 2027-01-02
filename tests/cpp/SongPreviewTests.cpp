// "Listen": playing the dropped song itself while its stems are prepared. A fake output device stands in for
// the sound card; the test plays its audio thread between message-loop turns.

#include "FakeAudioDevice.h"
#include "TestHelpers.h"
#include "app/AudioService.h"
#include "app/SongPreview.h"
#include "dsp/MasterStage.h"
#include "ui/ImportPanel.h"
#include "ui/MainComponent.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <cmath>

namespace snds
{
namespace
{
using namespace snds::test;
using namespace snds::audio;

constexpr int block = 480; // 10 ms at the device's 48 kHz
constexpr float level = 0.4f;

/** A constant signal, whose file can hang or fail after some reads. */
struct Tape
{
    std::atomic<int> readsUntilHang { 1 << 30 }, readsUntilFailure { 1 << 30 }, readDelayMs { 0 };
    bool marked = false; // stemMarker(), which tells every frame apart, instead of the constant
    std::atomic<int> opened { 0 }, closed { 0 };
    juce::WaitableEvent released { true };
    std::int64_t frames = 48000 * 60;
};

class TapeSource final : public FrameSource
{
public:
    TapeSource (std::shared_ptr<Tape> tapeToPlay, std::function<void()> onFailureToUse)
        : tape (std::move (tapeToPlay)),
          onFailure (std::move (onFailureToUse))
    {
        ++tape->opened;
    }
    ~TapeSource() override { ++tape->closed; }

    int getSampleRate() const noexcept override { return 48000; }
    std::int64_t getLengthInFrames() const noexcept override { return tape->frames; }

    bool read (std::int64_t start, float* const* destination, int numFrames) override
    {
        if (tape->readsUntilHang-- <= 0)
            tape->released.wait();

        juce::Thread::sleep (tape->readDelayMs);
        const bool ok = tape->readsUntilFailure-- > 0;

        for (int channel = 0; channel < 2; ++channel)
            for (int i = 0; i < numFrames; ++i)
                destination[channel][i] = ! ok ? 0.0f : tape->marked ? stemMarker (0, start + i, channel) : level;

        if (! ok)
            onFailure();

        return ok;
    }

private:
    const std::shared_ptr<Tape> tape;
    const std::function<void()> onFailure;
};

/** Runs the device in about real time (or `speed` blocks per turn) while the message loop turns. */
Rendered listenTo (FakeDeviceType& type, int blocks, const std::function<bool()>& until = {})
{
    Rendered rendered;
    std::vector<float> left, right;

    for (int i = 0; i < blocks && (until == nullptr || ! until()); ++i)
    {
        if (auto* device = type.current(); device != nullptr && device->runBlock (block, left, right))
        {
            rendered.left.insert (rendered.left.end(), left.begin(), left.end());
            rendered.right.insert (rendered.right.end(), right.begin(), right.end());
        }

        MessageLoop::pump (1);
    }

    return rendered;
}

float peakOf (const std::vector<float>& samples)
{
    float peak = 0.0f;

    for (const auto sample : samples)
        peak = std::max (peak, std::abs (sample));

    return peak;
}

float largestStep (const std::vector<float>& samples)
{
    float step = 0.0f;

    for (size_t i = 1; i < samples.size(); ++i)
        step = std::max (step, std::abs (samples[i] - samples[i - 1]));

    return step;
}

juce::File writeSong (const juce::File& file, int rate, int channels, double seconds, float amplitude)
{
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
    auto writer =
        format.createWriterFor (stream,
                                juce::AudioFormatWriterOptions()
                                    .withSampleRate (rate)
                                    .withNumChannels (channels)
                                    .withBitsPerSample (32)
                                    .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
    juce::AudioBuffer<float> buffer (channels, static_cast<int> (rate * seconds));

    for (int channel = 0; channel < channels; ++channel)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            buffer.setSample (
                channel, i, amplitude * std::sin (static_cast<float> (6.2831853 * (300 + 70 * channel) * i / rate)));

    writer->writeFromAudioSampleBuffer (buffer, 0, buffer.getNumSamples());
    return file;
}

class SongPreviewTests final : public juce::UnitTest
{
public:
    SongPreviewTests()
        : juce::UnitTest ("Song preview", "snds")
    {
    }

    void runTest() override
    {
        const MessageLoop loop; // not a member: test objects are made before main()
        startsOnlyOnRequest();
        soundsLikeTheOriginal();
        stopsForEveryReason();
        neverPlaysTwoSongs();
        neverWaitsForTheFile();
        callbackAllocatesNothing();
        button();
        wholeWindow();
    }

private:
    LazyTempDirectory scratch;

    /** A device, an open song (constant level, playable) and a preview of a Tape. */
    struct Bench
    {
        Bench()
        {
            rig.controller.initialise (xmlFor ("Speakers"));
            PlaybackSources sources;
            sources.sampleRate = 48000;
            sources.lengthFrames = 48000 * 60;

            for (size_t i = 0; i < sources.stems.size(); ++i)
                sources.stems[i] = std::make_unique<SyntheticSource> (
                    48000, sources.lengthFrames, [i] (std::int64_t, int) { return i == 0 ? level : 0.0f; });

            rig.engine.load (std::move (sources));
            preview =
                std::make_unique<SongPreview> (rig.manager,
                                               rig.engine,
                                               [tape = tape] (const juce::File&, std::function<void()> onFailure)
                                               { return std::make_unique<TapeSource> (tape, std::move (onFailure)); });
            preview->onChanged = [this] { ++changes; };
        }

        Rendered run (int blocks, const std::function<bool()>& until = {})
        {
            return listenTo (*rig.fake, blocks, until);
        }

        bool startAndHear()
        {
            preview->start ({});
            run (300, [this] { return preview->getPositionSeconds() > 0.05; });
            return preview->isListening() && preview->getPositionSeconds() > 0.05;
        }

        bool fileCloses()
        {
            return MessageLoop::pumpUntil ([this] { return tape->closed == tape->opened; });
        }

        Rig rig;
        std::shared_ptr<Tape> tape = std::make_shared<Tape>();
        std::unique_ptr<SongPreview> preview;
        int changes = 0;
    };

    void startsOnlyOnRequest()
    {
        beginTest ("Silent until asked, and the open song keeps its place and settings");
        Bench bench;
        bench.rig.engine.setLooping (true);
        bench.rig.engine.seek (12345);
        expectEquals (peakOf (bench.run (30).left), 0.0f);
        expectEquals (bench.tape->opened.load(), 0, "the file is not touched either");

        expect (bench.startAndHear());
        expect (peakOf (bench.run (20).left) > 0.99f * level);
        bench.preview->stop();
        bench.run (20);

        expectEquals (bench.rig.engine.getPositionFrames(), std::int64_t { 12345 });
        expect (bench.rig.engine.isLoaded() && bench.rig.engine.isLooping() && ! bench.rig.engine.isPlaying());
        expectEquals (bench.changes, 2, "one start, one stop");
    }

    /** What the player outputs for `file` as the Original of an open song. */
    Rendered renderAsOriginal (const juce::File& file, int frames)
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        juce::String error;
        PlaybackSources sources;
        sources.original = openFrameSource (file, formats, error);
        sources.sampleRate = sources.original->getSampleRate();
        sources.lengthFrames = sources.original->getLengthInFrames();

        for (auto& stem : sources.stems)
            stem = std::make_unique<SyntheticSource> (
                sources.sampleRate, sources.lengthFrames, [] (std::int64_t, int) { return 0.0f; });

        PlaybackEngine engine;
        engine.prepare (48000.0, block);
        engine.load (std::move (sources));
        engine.setOriginalSelected (true);
        engine.play();
        return renderOffline (engine, frames, block);
    }

    void soundsLikeTheOriginal()
    {
        beginTest ("WAV and MP3, mono and stereo, every rate: sample for sample the Original of the player");
        juce::Array<juce::File> songs {
            juce::File (juce::String (juce::CharPointer_UTF8 (SNDS_TESTDATA_DIR)).replace ("/", "\\"))
                .getChildFile ("tone-stereo-44100.mp3")
        };

        for (const int rate : { 8000, 22050, 44100, 48000, 96000, 192000 })
            for (const int channels : { 1, 2 })
                songs.add (
                    writeSong (scratch.child ("song-" + juce::String (rate) + "-" + juce::String (channels) + ".wav"),
                               rate,
                               channels,
                               1.5,
                               1.2f)); // above full scale, so the output ceiling has work to do

        for (const auto& song : songs)
        {
            Rig rig;
            rig.controller.initialise (xmlFor ("Speakers"));
            SongPreview preview (rig.manager, rig.engine);
            preview.start (song);
            Rendered heard; // from the first block that moves the position, so from the first frame of the song

            for (int i = 0; i < 340 && heard.size() < 40 * block; ++i)
                if (const auto part = listenTo (*rig.fake, 1); preview.getPositionSeconds() > 0.0)
                {
                    heard.left.insert (heard.left.end(), part.left.begin(), part.left.end());
                    heard.right.insert (heard.right.end(), part.right.begin(), part.right.end());
                }

            const auto original = renderAsOriginal (song, 40 * block);
            expect (preview.isListening() && peakOf (heard.left) > 0.05f, song.getFileName());
            expect (peakOf (heard.left) <= dsp::limiterCeiling && peakOf (heard.right) <= dsp::limiterCeiling);
            float difference = 0.0f;

            for (size_t i = 0; i < heard.left.size(); ++i)
                difference = std::max ({ difference,
                                         std::abs (heard.left[i] - original.left[i]),
                                         std::abs (heard.right[i] - original.right[i]) });

            expect (difference == 0.0f, song.getFileName() + " differs by " + juce::String (difference));
        }
    }

    void stopsForEveryReason()
    {
        const auto check =
            [this] (const juce::String& what, bool expectsProblem, const std::function<void (Bench&)>& act)
        {
            beginTest ("Stops and lets go of the file: " + what);
            Bench bench;
            expect (bench.startAndHear());
            act (bench);
            bench.run (300, [&] { return ! bench.preview->isListening(); });
            expect (! bench.preview->isListening());
            expect (bench.preview->getNote().isNotEmpty() == expectsProblem, bench.preview->getNote());
            bench.run (20);
            expect (bench.fileCloses());
            expectEquals (peakOf (bench.run (10).left), bench.rig.engine.isPlaying() ? level : 0.0f);
        };

        check ("Stop", false, [] (Bench& bench) { bench.preview->stop(); });
        check ("the open song is played", false, [] (Bench& bench) { bench.rig.engine.play(); });
        check ("the device is lost",
               false,
               [] (Bench& bench)
               {
                   bench.rig.fake->unplug ("Speakers");
                   bench.rig.fake->unplug ("Headphones");
               });
        check ("another device", false, [] (Bench& bench) { bench.rig.fake->unplug ("Speakers"); });
        check ("the file can no longer be read", true, [] (Bench& bench) { bench.tape->readsUntilFailure = 0; });

        beginTest ("Stops and lets go of the file: the end of the song");
        Bench bench;
        bench.tape->frames = 24000;
        expect (bench.startAndHear());
        bench.run (300, [&] { return ! bench.preview->isListening(); });
        expect (! bench.preview->isListening() && bench.preview->getNote().isEmpty() && bench.fileCloses());

        beginTest ("A disk or connection error while reading a real file is noticed, not played as silence");
        {
            // Both formats: JUCE's WAV reader reports silence as success, its MP3 reader would never return.
            const auto mp3 = scratch.child ("fails.mp3");
            const auto fixture =
                juce::File (juce::String (juce::CharPointer_UTF8 (SNDS_TESTDATA_DIR)).replace ("/", "\\"))
                    .getChildFile ("asking42much-excerpt.mp3");
            expect (fixture.copyFileTo (mp3));

            for (const auto& song : { writeSong (scratch.child ("fails.wav"), 44100, 2, 10.0, 0.5f), mp3 })
            {
                bool failed = false;
                const auto source = SongPreview::openSongFile (song, [&failed] { failed = true; });
                // Windows refuses reads of a range that another handle has locked.
                const auto handle = CreateFileW (song.getFullPathName().toWideCharPointer(),
                                                 GENERIC_READ | GENERIC_WRITE,
                                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                                 nullptr,
                                                 OPEN_EXISTING,
                                                 0,
                                                 nullptr);
                const auto half = static_cast<DWORD> (song.getSize() / 2);
                expect (handle != INVALID_HANDLE_VALUE && LockFile (handle, half, 0, half, 0));
                std::vector<float> left (4096), right (4096);
                float* channels[2] = { left.data(), right.data() };
                expect (source != nullptr && source->read (0, channels, 4096) && ! failed,
                        "before the bad range: " + song.getFileName());

                for (int frame = 4096; source != nullptr && ! failed && frame < 441000; frame += 4096)
                    source->read (frame, channels, 4096);

                expect (failed, "inside it: " + song.getFileName());
                CloseHandle (handle);
            }
        }

        beginTest ("A file that cannot be opened, or no device, says so");
        SongPreview broken (bench.rig.manager, bench.rig.engine);
        broken.start (scratch.child ("missing.wav"));
        expect (MessageLoop::pumpUntil ([&] { return ! broken.isListening(); }));
        expect (broken.getNote().isNotEmpty());

        bench.rig.fake->unplug ("Speakers");
        bench.rig.fake->unplug ("Headphones");
        bench.preview->start ({});
        expect (MessageLoop::pumpUntil ([&] { return ! bench.preview->isListening(); }));
        expect (bench.preview->getNote().isNotEmpty() && bench.fileCloses());
    }

    void neverPlaysTwoSongs()
    {
        beginTest ("Never two songs at once, and no step larger than a pause makes");
        Bench bench;
        bench.rig.engine.play();
        bench.run (100, [&] { return bench.rig.engine.getPositionSeconds() > 0.05; });

        // Both songs are the same constant: together they would reach twice the level.
        std::vector<float> all;
        const auto add = [&] (int blocks, const std::function<bool()>& until = {})
        {
            const auto part = bench.run (blocks, until).left;
            all.insert (all.end(), part.begin(), part.end());
        };

        add (3);
        bench.preview->start ({});
        expect (! bench.rig.engine.isPlaying(), "the open song pauses");
        add (300, [&] { return bench.preview->getPositionSeconds() > 0.1; });
        bench.preview->stop();
        bench.preview->start ({}); // at once again
        MessageLoop::pump (40);    // the file is open before the fade-out has been heard
        add (300, [&] { return bench.preview->isListening() && bench.preview->getPositionSeconds() > 0.05; });
        add (30);
        bench.rig.engine.play();
        add (30);
        expect (bench.rig.engine.isPlaying() && ! bench.preview->isListening());
        // The two fades overlap by one step of their ramp at most.
        expect (peakOf (all) <= level * (1.0001f + 1.0f / static_cast<float> (rampFrames (48000.0))),
                juce::String (peakOf (all)));
        expect (largestStep (all) <= 1.01f * level / static_cast<float> (rampFrames (48000.0)),
                juce::String (largestStep (all)));

        beginTest ("Playing the open song while the file is still opening wins");
        bench.preview->start ({});
        bench.rig.engine.play();
        bench.run (30);
        expect (! bench.preview->isListening() && bench.rig.engine.isPlaying());
    }

    void neverWaitsForTheFile()
    {
        const auto quickly = [this] (const juce::String& what, const std::function<void()>& call)
        {
            const auto began = juce::Time::getMillisecondCounterHiRes();
            call();
            const auto took = juce::Time::getMillisecondCounterHiRes() - began;
            expect (took < 250.0, what + " took " + juce::String (took, 1) + " ms");
        };

        beginTest ("A file that hangs while it is opened: start, stop and closing do not wait, a late open is dropped");
        {
            Bench bench;
            auto held = std::make_shared<juce::WaitableEvent> (true);
            auto preview = std::make_unique<SongPreview> (
                bench.rig.manager,
                bench.rig.engine,
                [held, tape = bench.tape] (const juce::File&, std::function<void()> onFailure)
                {
                    held->wait();
                    return std::make_unique<TapeSource> (tape, std::move (onFailure));
                });
            quickly ("start", [&] { preview->start ({}); });
            bench.run (20);
            expect (preview->isListening());
            quickly ("stop", [&] { preview->stop(); });
            quickly ("start", [&] { preview->start ({}); });
            quickly ("closing", [&] { preview.reset(); });
            held->signal();
            expect (MessageLoop::pumpUntil ([&] { return bench.tape->opened == 2; }) && bench.fileCloses());
            expectEquals (peakOf (bench.run (30).left), 0.0f);
        }

        beginTest (
            "Slow reads: it starts at the first frame, and after a silence plays on where it was, skipping none");
        {
            Bench bench;
            bench.tape->marked = true;
            bench.tape->readDelayMs = 120; // for 85 ms of audio
            bench.preview->start ({});
            std::int64_t frame = 0;
            bool inOrder = true;

            for (const auto sample : bench.run (800, [&] { return bench.preview->getUnderrunCount() > 2; }).left)
                if (sample != 0.0f)
                    inOrder = isFadedCopy (sample, stemMarker (0, frame++, 0), rampFrames (48000.0)) && inOrder;

            expect (bench.preview->getUnderrunCount() > 2 && frame > 24000, juce::String (frame));
            expect (inOrder);
        }

        beginTest ("A read that hangs: silence and a note, then it plays on; stop and closing do not wait");
        {
            Bench bench;
            bench.tape->readsUntilHang = 10;
            expect (bench.startAndHear());
            const auto before = bench.preview->getPositionSeconds();
            bench.run (200, [&] { return bench.preview->getUnderrunCount() > 0; });
            expect (bench.preview->isListening() && bench.preview->getUnderrunCount() == 1);
            expect (MessageLoop::pumpUntil ([&] { return bench.preview->getNote().isNotEmpty(); }), "it says it waits");
            bench.tape->readsUntilHang = 1 << 30;
            bench.tape->released.signal();
            bench.run (300, [&] { return bench.preview->getPositionSeconds() > before + 1.5; });
            expect (bench.preview->getPositionSeconds() > before + 1.5, "it recovers");
            expect (bench.preview->getNote().isEmpty());

            for (const bool closing : { false, true })
            {
                bench.tape->released.reset();
                bench.tape->readsUntilHang = 10;
                expect (bench.startAndHear());
                bench.run (200, [&] { return bench.tape->readsUntilHang < 0; });
                quickly (closing ? "closing" : "stop",
                         [&]
                         {
                             if (closing)
                                 bench.preview.reset();
                             else
                                 bench.preview->stop();

                             bench.run (5); // includes letting go of the engine's streams
                         });
                expect (bench.tape->closed < bench.tape->opened, "the read is still stuck");
                bench.tape->readsUntilHang = 1 << 30;
                bench.tape->released.signal();
                expect (bench.fileCloses());
            }
        }
    }

    void callbackAllocatesNothing()
    {
        beginTest ("The audio callback allocates and frees nothing, through start, play, stop and the end");
        Bench bench;
        bench.tape->frames = 48000;
        bench.run (5); // the device manager sizes its own buffer in its first callback
        std::vector<float> left (block), right (block);
        long long touched = 0;

        for (int i = 0; i < 400; ++i)
        {
            if (i == 5 || i == 120)
                bench.preview->start ({});
            else if (i == 80)
                bench.preview->stop();

            touched += countHeapUse ([&] { bench.rig.fake->current()->runBlock (block, left, right); });
            MessageLoop::pump (1);
        }

        expectEquals (touched, 0LL);
        expect (bench.tape->opened == 2 && ! bench.preview->isListening(), "it played twice, to the end");
    }

    static juce::TextButton* findButton (juce::Component& parent, const juce::String& text)
    {
        for (auto* child : parent.getChildren())
            if (auto* found = dynamic_cast<juce::TextButton*> (child);
                found != nullptr && found->isVisible() && found->getButtonText() == text)
                return found;

        return nullptr;
    }

    void button()
    {
        beginTest ("The Listen button shows only while a song is prepared, works from the keyboard and names itself");
        ImportPanel panel;
        panel.setSize (900, 500);
        int pressed = 0;
        panel.onListen = [&] { ++pressed; };

        SessionStatus status;

        for (const auto state : { SessionState::idle,
                                  SessionState::checking,
                                  SessionState::awaitingArtwork,
                                  SessionState::cancelling,
                                  SessionState::failed })
        {
            status.state = state;
            panel.setStatus (status);
            expect (findButton (panel, "Listen") == nullptr);
        }

        status.state = SessionState::preparing;
        panel.setStatus (status);
        auto* listen = findButton (panel, "Listen");
        expect (listen != nullptr && ! listen->isEnabled(), "there is no device yet");

        if (listen == nullptr)
            return;

        panel.setListenAllowed (true);
        expect (listen->isEnabled() && listen->getWantsKeyboardFocus());
        expect (listen->getTooltip().isNotEmpty());
        listen->triggerClick();
        MessageLoop::pump (40);
        expectEquals (pressed, 1);

        const auto bounds = listen->getBounds();
        panel.setListening (true, {});
        expect (findButton (panel, "Stop listening") == listen && listen->getBounds() == bounds);
        const auto height = panel.getPreferredHeight();
        panel.setListening (false, "It broke.");
        expect (panel.getPreferredHeight() > height, "the reason has a line of its own");
        panel.setStatus (status);
        expect (panel.getPreferredHeight() > height, "progress does not wipe it");
        panel.setStatus ({});
        panel.setStatus (status);
        expectEquals (panel.getPreferredHeight(), height, "a new preparation starts clean");
    }

    template <typename Component>
    static Component* findChild (juce::Component& parent)
    {
        for (auto* child : parent.getChildren())
            if (auto* found = dynamic_cast<Component*> (child))
                return found;

        return nullptr;
    }

    /** The real window with a scripted worker that takes 1.5 s and publishes the song as its own stems. */
    void wholeWindow()
    {
        const WorkerLocation worker { scratch.child ("worker"), "test" };
        worker.pythonExecutable().getParentDirectory().createDirectory();
        juce::File::getSpecialLocation (juce::File::currentExecutableFile).copyFileTo (worker.pythonExecutable());
        const auto wholeSong = writeSong (scratch.child ("dropped.wav"), 44100, 2, 10.0, 0.2f);
        const auto longSong = writeSong (scratch.child ("long.wav"), 44100, 2, 60.0, 0.2f);
        writeSong (scratch.child ("short.wav"), 44100, 2, 0.5, 0.2f);

        enum class Act
        {
            listen,
            listenPastTheEnd, // of the prepared song: JUCE counts some MP3s as longer than the worker does
            listenThenStop,
            listenThenCancel,
            nothing
        };

        for (const auto act :
             { Act::listen, Act::listenPastTheEnd, Act::listenThenStop, Act::listenThenCancel, Act::nothing })
        {
            beginTest (act == Act::listen ? "Window: the prepared song carries on from where listening was"
                       : act == Act::listenPastTheEnd
                           ? "Window: a prepared song that is over by then does not start again"
                       : act == Act::listenThenStop
                           ? "Window: a song that is not listened to at the end opens paused at its start"
                       : act == Act::listenThenCancel ? "Window: Cancel stops listening"
                                                      : "Window: nothing plays by itself");
            const bool pastTheEnd = act == Act::listenPastTheEnd;
            const auto song = pastTheEnd ? longSong : wholeSong;
            SetEnvironmentVariableW (L"SNDS_FAKE_WORKER", pastTheEnd ? L"publish-audio-short" : L"publish-audio");
            const DataPaths paths { scratch.child ("home" + juce::String (static_cast<int> (act))) };
            AudioService audio (nullptr);
            auto type = std::make_unique<FakeDeviceType>();
            auto* fake = type.get();
            fake->setInitialDevices ({ "Speakers" });
            audio.devices().getManager().addAudioDeviceType (std::move (type));
            audio.devices().initialise (xmlFor ("Speakers"));
            MainComponent window (worker, 20000, paths, nullptr, &audio);
            auto* panel = findChild<ImportPanel> (window);

            LibraryItem item;
            item.sourcePath = song.getFullPathName();
            item.state = LibraryItem::State::needsPreparing;
            panel->onOpenItem (item);
            juce::TextButton* listen = nullptr;
            expect (MessageLoop::pumpUntil (
                [&]
                {
                    panel->onArtworkChosen (makeFallbackChoice ("dropped.wav")); // ignored until it is asked
                    listen = findButton (*panel, "Listen");
                    return listen != nullptr;
                },
                20000));

            if (listen == nullptr)
                continue;

            expect (listen->isEnabled());

            if (act != Act::nothing)
            {
                panel->onListen();
                expect (peakOf (listenTo (*fake, 60).left) > 0.19f, "the song sounds while it is prepared");
                expectEquals (listen->getButtonText(), juce::String ("Stop listening"));
            }

            if (act == Act::listenThenStop)
                panel->onListen();
            else if (act == Act::listenThenCancel)
                panel->onCancel();

            auto& engine = audio.engine();
            const auto rendered = listenTo (*fake, 4000, [&] { return engine.isLoaded() || ! listen->isVisible(); });
            const auto after = listenTo (*fake, 60);
            expect (engine.isLoaded() == (act != Act::listenThenCancel));
            expect (engine.isPlaying() == (act == Act::listen));

            if (act == Act::listen)
            {
                const auto heard = 0.6 + static_cast<double> (rendered.size() + after.size()) / 48000.0;
                expect (engine.getPositionSeconds() > 0.5 && engine.getPositionSeconds() <= heard + 0.01,
                        juce::String (engine.getPositionSeconds()) + " s of " + juce::String (heard) + " s");
            }
            else
            {
                expectEquals (engine.getPositionFrames(), std::int64_t { 0 });
                expectEquals (peakOf (listenTo (*fake, 10).left), 0.0f, "nothing sounds any more");
            }

            if (act == Act::nothing)
            {
                expectEquals (peakOf (rendered.left), 0.0f);
                fake->unplug ("Speakers");
                expect (MessageLoop::pumpUntil ([&] { return ! listen->isEnabled(); }), "no device, no listening");
            }

            if (pastTheEnd)
                expect (rendered.size() > 48000, "it was still listened to after the prepared song's 0.5 s");
        }

        SetEnvironmentVariableW (L"SNDS_FAKE_WORKER", nullptr);
    }
};

SongPreviewTests songPreviewTests;
} // namespace
} // namespace snds
