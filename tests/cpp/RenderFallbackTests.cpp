#include <juce_gui_basics/juce_gui_basics.h>

#include "rendering/CpuRenderer.h"
#include "rendering/FramePacing.h"
#include "rendering/FrameRequests.h"
#include "rendering/VisualController.h"
#include "rendering/VisualHost.h"

#include <juce_opengl/juce_opengl.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <limits>
#include <memory>

namespace snds::rendering
{
namespace
{
struct Pump
{
    Pump() { juce::MessageManager::getInstance()->setCurrentThreadAsMessageThread(); }

    static void run (int ms)
    {
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + ms;

        do
        {
            MSG message;

            while (PeekMessageW (&message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage (&message);
                DispatchMessageW (&message);
            }

            juce::Thread::sleep (2);
        } while (juce::Time::getMillisecondCounterHiRes() < deadline);
    }

    template <typename Predicate>
    static bool until (Predicate&& done, int timeoutMs)
    {
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + timeoutMs;

        while (juce::Time::getMillisecondCounterHiRes() < deadline)
        {
            run (10);

            if (done())
                return true;
        }

        return done();
    }
};

// Black art with a white square in the middle, so zoom and drift show up as moved edges.
ArtworkInput makeSquareArt (int size = 100)
{
    ArtworkInput input;
    input.image = juce::Image (juce::Image::ARGB, size, size, true);
    juce::Graphics g (input.image);
    g.fillAll (juce::Colours::black);
    g.setColour (juce::Colours::white);
    g.fillRect (size / 4, size / 4, size / 2, size / 2);
    input.palette.accent = juce::Colour (0xffff2000);
    return input;
}

ArtworkInput makeGreyArt (int size = 100)
{
    ArtworkInput input;
    input.image = juce::Image (juce::Image::ARGB, size, size, true);
    juce::Graphics g (input.image);
    g.fillAll (juce::Colour (0xff606060));
    input.palette.accent = juce::Colour (0xffff2000);
    return input;
}

juce::Image drawFrame (const ArtworkInput& art, const EffectParams& effects, int size = 100)
{
    juce::Image canvas (juce::Image::ARGB, size, size, true);
    juce::Graphics g (canvas);
    CpuRenderer::drawFrame (g, canvas.getBounds().toFloat(), art, effects);
    return canvas;
}

float luma (juce::Colour c)
{
    return 0.2126f * c.getFloatRed() + 0.7152f * c.getFloatGreen() + 0.0722f * c.getFloatBlue();
}

// What a fake renderer saw and what it reports (shared, so it outlives the renderer).
struct Record
{
    int attaches = 0, detaches = 0;
    double heartbeatAgeMs = -1.0; // >= 0 means "has a render thread"
    bool attached = false;
    double tickHz = 2.0;
    VisualRenderer::FailureCallback callback;

    void fail (FallbackCause cause, const juce::String& detail)
    {
        if (callback)
            callback (cause, detail);
    }
};

class FakeRenderer final : public VisualRenderer
{
public:
    FakeRenderer (RenderTier t, std::shared_ptr<Record> r)
        : fakeTier (t),
          record (std::move (r))
    {
    }

    RenderTier tier() const noexcept override { return fakeTier; }
    AttachResult attach (juce::Component&) override
    {
        ++record->attaches;
        record->attached = true;
        return {};
    }
    void detach() override
    {
        ++record->detaches;
        record->attached = false;
    }
    void setArtwork (const ArtworkInput&) override {}
    void setEffects (const EffectParams&) override {}
    void paint (juce::Graphics&) override {}
    void tick() override {}
    RendererStatus status() const override
    {
        RendererStatus s;
        s.tier = fakeTier;
        s.attached = record->attached;
        s.msSinceHeartbeat = record->heartbeatAgeMs;
        return s;
    }
    void setFailureCallback (FailureCallback c) override { record->callback = std::move (c); }
    double preferredTickHz() const noexcept override { return record->tickHz; }

    RenderTier fakeTier;
    std::shared_ptr<Record> record;
};

struct Fakes
{
    Fakes()
    {
        for (auto& r : records)
            r = std::make_shared<Record>();
    }

    VisualHost::RendererFactory factory()
    {
        return [this] (RenderTier tier) -> std::unique_ptr<VisualRenderer>
        {
            auto& record = records[static_cast<std::size_t> (tier)];
            record = std::make_shared<Record>();
            record->tickHz = tier == RenderTier::gl
                               ? pacing::glHealthHz
                               : (tier == RenderTier::cpu ? pacing::cpuFullHz : pacing::staticHealthHz);
            return std::make_unique<FakeRenderer> (tier, record);
        };
    }

    Record& get (RenderTier tier) const { return *records[static_cast<std::size_t> (tier)]; }

    std::array<std::shared_ptr<Record>, 4> records;
};

class RenderFallbackTests final : public juce::UnitTest
{
public:
    RenderFallbackTests()
        : juce::UnitTest ("Render fallbacks", "snds")
    {
    }

    void runTest() override
    {
        const Pump pump;
        testPacing();
        testFrameRequests();
        testOverdueFrames();
        testRepaintOnChange();
        testCpuDrawing();
        testCircularFrame();
        testCpuBudget();
        testTimers();
        testHungRenderer();
        testOptInGl();
    }

private:
    void testPacing()
    {
        beginTest ("Frame pacing: the swap interval follows the display, the frame floor stops a spinning loop");

        using namespace pacing;
        expectEquals (swapIntervalFor (60.0), 1);
        expectEquals (swapIntervalFor (59.94), 1);
        expectEquals (swapIntervalFor (75.0), 1);
        expectEquals (swapIntervalFor (90.0), 1);
        expectEquals (swapIntervalFor (120.0), 2); // 60 fps
        expectEquals (swapIntervalFor (144.0), 2); // 72 fps
        expectEquals (swapIntervalFor (165.0), 2);
        expectEquals (swapIntervalFor (240.0), 4);
        expectEquals (swapIntervalFor (30.0), 1); // never below every refresh
        expectEquals (swapIntervalFor (0.0), 1);
        expectEquals (swapIntervalFor (-5.0), 1);
        expectEquals (swapIntervalFor (std::numeric_limits<double>::quiet_NaN()), 1);

        expectWithinAbsoluteError (minFrameIntervalMs(), 13.333, 0.01);
        expect (minFrameIntervalMs() < 1000.0 / targetFps); // a vsynced 60 Hz loop never has to sleep
        expect (minFrameIntervalMs (30.0) > minFrameIntervalMs (60.0));
        expect (targetFps == 60.0 && cpuFullHz == 60.0 && cpuReducedHz == 30.0);
    }

    // The GPU tier's frame bookkeeping with a hand-driven clock and a render thread that answers on demand.
    struct RequestRig
    {
        RequestRig() { requests.setDrawable (true); }

        void draw() // what the render thread does with a request
        {
            requests.endFrame (requests.beginFrame());
        }

        // Health ticks for `ms`, answering each request if the render thread is alive. Returns the requests made.
        int run (double ms, bool alive = true)
        {
            const auto before = count;

            for (double t = 0.0; t < ms; t += 100.0)
            {
                const auto seen = count;
                now += 100.0;
                requests.tick();

                if (alive && count > seen)
                    draw();
            }

            return count - before;
        }

        double now = 0.0;
        int count = 0;
        FrameRequests requests { [this] { ++count; }, [this] { return now; } };
    };

    void testFrameRequests()
    {
        beginTest ("The GPU tier asks for a frame when the picture could change, and otherwise only for a heartbeat");

        RequestRig rig;
        expectEquals (rig.count, 1); // the first frame after attach
        rig.draw();

        EffectParams effects;
        rig.requests.effectsChangedTo (effects); // still neutral
        expectEquals (rig.count, 1);
        expect (! rig.requests.beginFrame().forChange);

        effects.glow = 0.5f;
        rig.requests.effectsChangedTo (effects);
        expectEquals (rig.count, 2);
        expect (rig.requests.isChanging());
        const auto frame = rig.requests.beginFrame();
        expect (frame.forChange);
        rig.requests.endFrame (frame);

        for (int i = 0; i < 100; ++i)
            rig.requests.effectsChangedTo (effects); // the panel hands them over on every tick
        expectEquals (rig.count, 2);

        rig.requests.pictureChanged(); // new artwork or framing
        expectEquals (rig.count, 3);
        rig.draw();

        rig.run (1000.0); // the new surface settles
        const auto still = rig.run (10000.0);
        expect (still >= 15 && still <= 20, "heartbeats in 10 s: " + juce::String (still));
        expect (! rig.requests.isChanging());

        beginTest ("Hidden or minimised: no frames at all, then one at once with the newest values");

        rig.requests.setDrawable (false);
        const auto hidden = rig.count;
        effects.glow = 0.7f;
        rig.requests.effectsChangedTo (effects);
        rig.requests.pictureChanged();
        rig.run (5000.0);
        expectEquals (rig.count, hidden);
        expectEquals (rig.requests.silentMs(), 0.0); // idle is not hung
        rig.requests.setDrawable (true);
        expectEquals (rig.count, hidden + 1);
        rig.requests.setDrawable (true);
        expectEquals (rig.count, hidden + 1);

        beginTest ("A disturbed surface (moved, rescaled, shown again) is drawn until it has settled, then left alone");

        rig.draw();
        rig.run (2000.0);
        const auto undisturbed = rig.count;
        rig.requests.surfaceDisturbed();
        expectEquals (rig.count, undisturbed + 1);
        rig.draw();
        expectEquals (rig.run (300.0), 3);
        expectEquals (rig.run (400.0), 0);
        expect (rig.run (10000.0) <= 20);

        beginTest ("The easing tail is drawn to its very end: the last frame shows the settled values");

        RequestRig easing;
        easing.draw();
        VisualMapper mapper;
        VisualSettings settings;
        settings.intensity = 1.0f;
        dsp::VisualSnapshot loud;
        loud.drumsPulse = loud.bassDepth = loud.vocalGlow = loud.otherTexture = 1.0f;
        EffectParams handed, drawn;

        for (int tick = 0; tick < 600; ++tick)
        {
            const auto before = easing.count;
            handed = mapper.update (tick < 60 ? loud : dsp::VisualSnapshot(), settings, 1.0 / 30.0);
            easing.requests.effectsChangedTo (handed);

            if (easing.count > before)
            {
                drawn = handed;
                easing.draw();
            }

            expect (drawn == handed);
        }

        expect (drawn.isNeutral());
        expect (easing.count > 60 && easing.count < 500, "it stops once settled: " + juce::String (easing.count));
    }

    void testOverdueFrames()
    {
        beginTest ("A hang is seen while idle, and an idle or late-starting render thread is never taken for one");

        RequestRig rig;
        rig.draw();
        rig.run (60000.0);
        expectEquals (rig.requests.silentMs(), 0.0); // a minute of still picture

        // The driver dies right after a finished frame: the next heartbeat goes unanswered.
        const auto diedAt = rig.now;
        while (rig.requests.silentMs() <= 2000.0 && rig.now - diedAt < 10000.0)
            rig.run (100.0, false);
        expect (rig.now - diedAt <= 2000.0 + pacing::glHeartbeatMs + 200.0,
                "noticed after " + juce::String (rig.now - diedAt));

        // Music goes on: more requests to a dead thread do not make it look younger.
        EffectParams effects;
        effects.depth = 0.5f;
        const auto silent = rig.requests.silentMs();
        rig.now += 33.0;
        rig.requests.effectsChangedTo (effects);
        expect (rig.requests.silentMs() > silent);

        // It comes back, and nobody asks it for anything more (a retired renderer): it counts as alive.
        rig.draw();
        rig.now += 60000.0;
        expectEquals (rig.requests.silentMs(), 0.0);

        beginTest ("A hang inside a frame counts from the start of that frame");

        rig.requests.pictureChanged();
        rig.now += 20.0;
        const auto stuck = rig.requests.beginFrame();
        rig.now += 1500.0;
        expectEquals (rig.requests.silentMs(), 1500.0);
        rig.requests.pictureChanged(); // changed during the frame: that frame does not answer it
        rig.requests.endFrame (stuck);
        rig.now += 40.0;
        expectEquals (rig.requests.silentMs(), 40.0);
        rig.draw();
        expectEquals (rig.requests.silentMs(), 0.0);

        beginTest ("Slow but steady frames are not a hang, and a lost context owes nothing");

        for (int i = 0; i < 100; ++i) // every frame finishes after the next change was made
        {
            rig.requests.pictureChanged();
            const auto slow = rig.requests.beginFrame();
            rig.now += 100.0;
            rig.requests.pictureChanged();
            rig.requests.endFrame (slow);
            expect (rig.requests.silentMs() <= 100.0);
        }

        rig.requests.contextGone(); // the surface was hidden: JUCE took the context away
        rig.now += 60000.0;
        rig.requests.setDrawable (true); // shown again: JUCE made a new one
        expectEquals (rig.requests.silentMs(), 0.0);
    }

    // Stands in for the picture of a component and counts what asks for all of it to be drawn.
    struct RepaintCounter final : juce::CachedComponentImage
    {
        explicit RepaintCounter (int& c)
            : count (c)
        {
        }
        void paint (juce::Graphics&) override {}
        bool invalidateAll() override
        {
            ++count;
            return false;
        }
        bool invalidate (const juce::Rectangle<int>&) override { return false; }
        void releaseResources() override {}

        int& count;
    };

    void testRepaintOnChange()
    {
        beginTest ("The CPU tier paints when the artwork or the effects change, once, and not in between");

        VisualHost cpu (RenderOverrides::parse ("no-opengl"));
        cpu.setSize (100, 100);
        cpu.setVisible (true);
        cpu.start();
        expect (cpu.tier() == RenderTier::cpu);
        int frames = 0;
        cpu.setCachedComponentImage (new RepaintCounter (frames));

        auto framesAfter = [&]
        {
            const auto before = frames;
            for (int i = 0; i < 10; ++i)
                cpu.tick();
            return frames - before;
        };

        framesAfter();
        expectEquals (framesAfter(), 0);
        EffectParams effects;
        effects.scale = 1.04f;
        cpu.setEffects (effects);
        expectEquals (framesAfter(), 1);
        cpu.setEffects (effects);
        expectEquals (framesAfter(), 0);
        cpu.setArtwork (makeSquareArt());
        expectEquals (framesAfter(), 1);
        cpu.setStaticMode (true); // the Original
        expectEquals (framesAfter(), 1);
        effects.scale = 1.02f;
        cpu.setEffects (effects); // not shown in static mode
        expectEquals (framesAfter(), 0);
        cpu.setStaticMode (false);
        expectEquals (framesAfter(), 1);
    }

    void testCpuDrawing()
    {
        beginTest ("CPU tier effects: zoom, push-in, glow, side brightness and drift change the picture as intended");

        const auto art = makeSquareArt();
        const auto plain = drawFrame (art, {});

        expect (plain.getPixelAt (50, 50) == juce::Colours::white);
        expect (plain.getPixelAt (10, 50) == juce::Colours::black);
        expect (plain.getPixelAt (24, 50) == juce::Colours::black); // just outside the white square (25..74)

        EffectParams zoom;
        zoom.scale = 1.1f;
        const auto zoomed = drawFrame (art, zoom);
        expect (zoomed.getPixelAt (24, 50) == juce::Colours::white); // the square grew
        expect (zoomed.getPixelAt (50, 50) == juce::Colours::white);
        expect (zoomed.getPixelAt (3, 3) == juce::Colours::black);

        EffectParams depth;
        depth.depth = 1.0f;
        const auto grey = makeGreyArt();
        const auto pushed = drawFrame (grey, depth);
        const auto flat = drawFrame (grey, {});
        expect (luma (pushed.getPixelAt (2, 2)) < luma (flat.getPixelAt (2, 2)) * 0.9f); // darker edges
        expectWithinAbsoluteError (luma (pushed.getPixelAt (50, 50)), luma (flat.getPixelAt (50, 50)), 0.02f);

        EffectParams glow;
        glow.glow = 1.0f;
        const auto glowing = drawFrame (grey, glow);
        expect (glowing.getPixelAt (50, 50).getFloatRed()
                > flat.getPixelAt (50, 50).getFloatRed() + 0.1f); // the red accent
        expect (glowing.getPixelAt (50, 50).getFloatBlue() <= flat.getPixelAt (50, 50).getFloatBlue() + 0.02f);

        EffectParams left;
        left.leftBrightness = 1.0f;
        const auto leftLit = drawFrame (grey, left);
        expect (luma (leftLit.getPixelAt (3, 50)) > luma (flat.getPixelAt (3, 50)) + 0.05f);
        expectWithinAbsoluteError (luma (leftLit.getPixelAt (96, 50)), luma (flat.getPixelAt (96, 50)), 0.01f);

        EffectParams right;
        right.rightBrightness = 1.0f;
        const auto rightLit = drawFrame (grey, right);
        expect (luma (rightLit.getPixelAt (96, 50)) > luma (flat.getPixelAt (96, 50)) + 0.05f);
        expectWithinAbsoluteError (luma (rightLit.getPixelAt (3, 50)), luma (flat.getPixelAt (3, 50)), 0.01f);

        EffectParams drift;
        drift.scale = 1.1f;
        drift.shift = 1.0f;
        const auto drifted = drawFrame (art, drift);
        expect (! (drifted.getPixelAt (24, 50) == zoomed.getPixelAt (24, 50))
                || ! (drifted.getPixelAt (76, 50) == zoomed.getPixelAt (76, 50)));

        // Everything stays inside the artwork's own frame: no art outside it, bars stay black.
        const auto wide = drawFrame (art, {}, 100);
        juce::Image stretched (juce::Image::ARGB, 200, 100, true);
        {
            juce::Graphics g (stretched);
            CpuRenderer::drawFrame (g, stretched.getBounds().toFloat(), art, zoom);
        }
        expect (stretched.getPixelAt (5, 50) == juce::Colours::black); // letterbox bar
        expect (stretched.getPixelAt (195, 50) == juce::Colours::black);
        expect (stretched.getPixelAt (100, 50) == juce::Colours::white);
        juce::ignoreUnused (wide);

        // No artwork: black, never a crash.
        expect (drawFrame ({}, glow).getPixelAt (50, 50) == juce::Colours::black);
    }

    void testCircularFrame()
    {
        beginTest ("Circular framing (the speaker's dust cap): the artwork inside the circle, the surround outside");

        auto art = makeGreyArt();
        art.circular = true;
        art.surround = juce::Colour (0xff0e0e10);

        const auto frame = drawFrame (art, {});
        expect (frame.getPixelAt (2, 2) == art.surround, "a corner shows the surround");
        expect (frame.getPixelAt (50, 50) == juce::Colour (0xff606060), "the middle shows the artwork");
        expect (frame.getPixelAt (50, 2) == juce::Colour (0xff606060), "the circle reaches the edge");

        art.circular = false;
        expect (drawFrame (art, {}).getPixelAt (2, 2) == juce::Colour (0xff606060), "square framing fills the corners");
    }

    void testCpuBudget()
    {
        beginTest ("CPU tier budget: fast paints are fine, slow ones drop to 30 Hz, hopeless ones report once");

        struct Case
        {
            double paintMs;
            bool expectReduced;
            bool expectFailure;
        };

        for (const auto& c : { Case { 1.0, false, false }, Case { 10.0, true, false }, Case { 20.0, true, true } })
        {
            double now = 0.0;
            const auto step = c.paintMs;
            CpuRenderer cpu ({},
                             [&now, step]
                             {
                                 const auto value = now;
                                 now += step;
                                 return value;
                             });

            juce::Component host;
            host.setSize (100, 100);
            std::vector<std::pair<FallbackCause, juce::String>> failures;
            cpu.setFailureCallback ([&failures] (FallbackCause cause, const juce::String& detail)
                                    { failures.emplace_back (cause, detail); });
            expect (cpu.attach (host).ok);
            cpu.setArtwork (makeSquareArt());
            expectEquals (cpu.preferredTickHz(), 60.0);

            juce::Image canvas (juce::Image::ARGB, 100, 100, true);

            for (int frame = 0; frame < 200; ++frame)
            {
                juce::Graphics g (canvas);
                cpu.paint (g);
                cpu.tick();
            }

            const auto label = "paint " + juce::String (c.paintMs) + " ms";
            expect (cpu.isReduced() == c.expectReduced, label);
            expectEquals (cpu.preferredTickHz(), c.expectReduced ? 30.0 : 60.0);
            expectEquals (static_cast<int> (failures.size()), c.expectFailure ? 1 : 0); // once, however long it goes on

            if (c.expectFailure)
            {
                expect (failures[0].first == FallbackCause::cpuOverBudget && failures[0].second.contains ("20."),
                        label);
                expect (cpu.status().lastFailure == FallbackCause::cpuOverBudget);
            }

            expect (cpu.status().frames == 200 && cpu.status().attached);
            cpu.detach();
            expect (! cpu.status().attached);
        }

        beginTest ("CPU tier: the forced failure switch fires after 30 frames, however fast they are");

        RenderOverrides forced;
        forced.forceCpuFailure = true;
        CpuRenderer cpu (forced);
        juce::Component host;
        host.setSize (50, 50);
        int failures = 0;
        cpu.setFailureCallback ([&failures] (FallbackCause cause, const juce::String&)
                                { failures += cause == FallbackCause::cpuOverBudget; });
        cpu.attach (host);
        juce::Image canvas (juce::Image::ARGB, 50, 50, true);

        for (int frame = 0; frame < 29; ++frame)
        {
            juce::Graphics g (canvas);
            cpu.paint (g);
            cpu.tick();
        }
        expectEquals (failures, 0);

        for (int frame = 0; frame < 5; ++frame)
        {
            juce::Graphics g (canvas);
            cpu.paint (g);
            cpu.tick();
        }
        expectEquals (failures, 1);

        // A renderer that is not attached paints nothing and costs nothing.
        CpuRenderer idle;
        juce::Graphics g (canvas);
        idle.paint (g);
        expectEquals (static_cast<int> (idle.status().frames), 0);
    }

    void testTimers()
    {
        beginTest ("The host timer runs at the rate the current tier wants, and stops when there is nothing to do");

        Fakes fakes;
        fakes.records.fill (nullptr);
        VisualHost host ({}, fakes.factory());
        expectEquals (host.tickHz(), 0.0);

        host.start();
        expect (host.tier() == RenderTier::gl);
        expectEquals (host.tickHz(), pacing::glHealthHz);

        fakes.get (RenderTier::gl).fail (FallbackCause::contextLost, "lost");
        expect (Pump::until ([&] { return host.tier() == RenderTier::cpu; }, 2000));
        expectEquals (host.tickHz(), pacing::cpuFullHz); // only the CPU tier is a 60 Hz frame timer

        // The CPU tier slows itself down: the host follows after its next tick.
        fakes.get (RenderTier::cpu).tickHz = pacing::cpuReducedHz;
        host.tick();
        expectEquals (host.tickHz(), pacing::cpuReducedHz);

        fakes.get (RenderTier::cpu).fail (FallbackCause::cpuOverBudget, "slow");
        expect (Pump::until ([&] { return host.tier() == RenderTier::staticImage; }, 2000));
        expectEquals (host.tickHz(), pacing::staticHealthHz); // a still picture needs no frame timer

        host.stop();
        expectEquals (host.tickHz(), 0.0);
    }

    void testHungRenderer()
    {
        beginTest ("A hung GL renderer is never detached on the message thread; the next tier shows at once");

        Fakes fakes;
        VisualHost host ({}, fakes.factory());
        host.setSize (100, 100);
        host.start();
        auto& gl = fakes.get (RenderTier::gl);
        expect (host.isGlSurfaceVisible());

        gl.heartbeatAgeMs = 50.0;   // alive
        gl.heartbeatAgeMs = 6000.0; // ... and then the driver hangs
        const auto before = juce::Time::getMillisecondCounterHiRes();
        gl.fail (FallbackCause::watchdogTimeout, "no frame for 2000 ms");
        expect (Pump::until ([&] { return host.tier() == RenderTier::cpu; }, 2000));
        const auto tookMs = juce::Time::getMillisecondCounterHiRes() - before;

        expect (tookMs < 500.0);       // the swap is not held up by the dead render thread
        expectEquals (gl.detaches, 0); // detach() would block: it is deferred
        expectEquals (host.retiredCount(), 1);
        expect (! host.isGlSurfaceVisible());         // hidden, so the CPU tier shows through
        expect (host.tickHz() >= pacing::glHealthHz); // still polling for the thread to come back

        host.tick();
        expectEquals (gl.detaches, 0); // still hung

        // The driver answers again: the next tick detaches it, quickly, and the polling can stop.
        gl.heartbeatAgeMs = 20.0;
        host.tick();
        expectEquals (gl.detaches, 1);
        expectEquals (host.retiredCount(), 0);
        expectEquals (host.tickHz(), pacing::cpuFullHz);

        beginTest ("A GL renderer that fails but is alive (lost context, bad shader) is detached straight away");

        Fakes alive;
        VisualHost other ({}, alive.factory());
        other.start();
        alive.get (RenderTier::gl).heartbeatAgeMs = 5.0;
        alive.get (RenderTier::gl).fail (FallbackCause::shaderCompileFailed, "bad");
        expect (Pump::until ([&] { return other.tier() == RenderTier::cpu; }, 2000));
        expectEquals (alive.get (RenderTier::gl).detaches, 1);
        expectEquals (other.retiredCount(), 0);
        expect (! other.isGlSurfaceVisible());

        beginTest ("Stopping and destroying the host never waits for a hung renderer");

        Fakes stuck;
        VisualHost::setLeakHungRenderersOnShutdown (false); // tests free the fake; real hosts leak a hung driver object
        {
            VisualHost doomed ({}, stuck.factory());
            doomed.start();
            stuck.get (RenderTier::gl).heartbeatAgeMs = 9000.0;
            doomed.stop(); // would block on a real hung context
            expectEquals (doomed.retiredCount(), 1);
            expectEquals (stuck.get (RenderTier::gl).detaches, 0);
        } // destroyed with the hung renderer still waiting
        expectEquals (stuck.get (RenderTier::gl).detaches, 0);
        VisualHost::setLeakHungRenderersOnShutdown (true);
    }

    //==========================================================================
    // Real OpenGL (opt-in, like RenderHostTests): pacing and a driver that hangs mid-run.
    struct GapWatcher final : private juce::Timer
    {
        GapWatcher() { startTimer (10); }
        ~GapWatcher() override { stopTimer(); }

        void timerCallback() override
        {
            const auto now = juce::Time::getMillisecondCounterHiRes();

            if (last > 0.0 && armed)
                worstGapMs = std::max (worstGapMs, now - last);

            last = now;
        }

        double last = 0.0, worstGapMs = 0.0;
        bool armed = false;
    };

    // The middle pixel of what the window shows now (the front buffer), not of a frame drawn for the test.
    static juce::Colour displayedCentre (VisualHost& host)
    {
        juce::Colour colour;

        if (auto* context = juce::OpenGLContext::getContextAttachedTo (*host.getChildComponent (0)))
            context->executeOnGLThread (
                [&colour] (juce::OpenGLContext&)
                {
                    using namespace juce::gl;
                    GLint viewport[4] = {};
                    juce::uint8 rgba[4] = {};
                    glGetIntegerv (GL_VIEWPORT, viewport);
                    glReadBuffer (GL_FRONT);
                    glReadPixels (viewport[2] / 2, viewport[3] / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
                    glReadBuffer (GL_BACK);
                    colour = juce::Colour (rgba[0], rgba[1], rgba[2]);
                },
                true);

        return colour;
    }

    void testOptInGl()
    {
        beginTest ("Real OpenGL: frames on change only, no spinning, and a hung driver never freezes the message "
                   "thread (opt-in)");

        if (juce::SystemStats::getEnvironmentVariable ("SNDS_RENDER_GL_TESTS", {}) != "1")
        {
            logMessage ("skipped: set SNDS_RENDER_GL_TESTS=1 to run the real OpenGL scenarios");
            return;
        }

        auto makeHost = [] (const char* switches)
        {
            auto host = std::make_unique<VisualHost> (RenderOverrides::parse (switches));
            host->setBounds (60, 60, 256, 256);
            ArtworkInput art = makeSquareArt (128);
            host->setArtwork (art);
            host->addToDesktop (juce::ComponentPeer::windowHasTitleBar);
            host->setVisible (true);
            Pump::run (100);
            host->start();
            return host;
        };

        {
            auto host = makeHost ("");
            expect (Pump::until ([&] { return host->status().ready && host->status().frames > 0; }, 8000));

            // Effects that change far more often than 60 times a second are drawn at the paced rate.
            auto move = [&] (double ms)
            {
                const auto until = juce::Time::getMillisecondCounterHiRes() + ms;
                while (juce::Time::getMillisecondCounterHiRes() < until)
                {
                    EffectParams effects;
                    effects.glow = juce::Random::getSystemRandom().nextFloat();
                    host->setEffects (effects);
                    Pump::run (1);
                }
            };
            const auto first = host->status().frames;
            move (2000.0);
            const auto second = host->status();
            const auto fps = static_cast<double> (second.frames - first) / 2.0;
            logMessage ("gl frame rate over 2 s: " + juce::String (fps, 1) + " fps, average frame "
                        + juce::String (second.averageFrameMs, 1) + " ms, max gap "
                        + juce::String (second.maxFrameGapMs, 1) + " ms, heartbeat age "
                        + juce::String (second.msSinceHeartbeat, 1) + " ms");
            expect (host->tier() == RenderTier::gl);
            expect (fps >= 25.0 && fps <= 80.0, "fps " + juce::String (fps));
            expect (second.averageFrameMs >= 12.0); // paced, not free-running
            expect (second.msSinceHeartbeat >= 0.0 && second.msSinceHeartbeat < 200.0);

            // A still picture: the heartbeat only, no frame rate to report, and nothing looks hung.
            Pump::run (700);
            const auto still = host->status().frames;
            Pump::run (3000);
            const auto beats = static_cast<int> (host->status().frames - still);
            logMessage ("still picture: " + juce::String (beats) + " frames in 3 s");
            expect (beats >= 4 && beats <= 7, "frames " + juce::String (beats));
            expectEquals (host->status().averageFrameMs, 0.0);
            expect (host->status().msSinceHeartbeat < 200.0);

            // Each thing that changes the picture shows at once. The window is read once and only after the
            // wait, because the reading itself makes JUCE draw a frame.
            auto shows = [&] (juce::Colour expected, const char* what, int withinMs = 100)
            {
                Pump::run (withinMs);
                const auto seen = displayedCentre (*host);
                expect (std::abs (seen.getRed() - expected.getRed()) < 4
                            && std::abs (seen.getGreen() - expected.getGreen()) < 4
                            && std::abs (seen.getBlue() - expected.getBlue()) < 4,
                        juce::String (what) + " shows " + seen.toString());
            };
            auto solid = [] (juce::Colour colour)
            {
                ArtworkInput art;
                art.image = juce::Image (juce::Image::ARGB, 64, 64, true);
                juce::Graphics (art.image).fillAll (colour);
                return art;
            };

            host->setEffects ({});
            host->setArtwork (solid (juce::Colour (0xff204080)));
            shows (juce::Colour (0xff204080), "new artwork");

            EffectParams dimmed;
            dimmed.brightness = 0.5f;
            host->setEffects (dimmed);
            shows (juce::Colour (0xff102040), "an effect");
            host->setStaticMode (true);
            shows (juce::Colour (0xff204080), "the Original");
            host->setStaticMode (false);
            shows (juce::Colour (0xff102040), "back to the mix");

            for (int i = 0; i < 5; ++i)
            {
                const auto before = host->status().frames;
                host->setSize (300 + 10 * i, 280);
                Pump::run (60);
                expect (host->status().frames > before, "a new size");
            }

            // Moving the window redraws it although its size is the same, and a few frames follow the first.
            Pump::run (1000);
            const auto beforeMove = host->status().frames;
            host->setTopLeftPosition (host->getX() + 40, host->getY() + 30);
            Pump::run (500);
            const auto afterMove = static_cast<int> (host->status().frames - beforeMove);
            expect (afterMove >= 3 && afterMove <= 8, "moved: " + juce::String (afterMove) + " frames");

            for (int i = 0; i < 5; ++i) // too soon and too often for the heartbeat to be what drew it
            {
                host->setOccluded (true);
                Pump::run (50);
                const auto before = host->status().frames;
                host->setOccluded (false);
                Pump::run (60);
                expect (host->status().frames > before, "uncovered");
            }

            host->getPeer()->setMinimised (true);
            Pump::run (400);
            const auto minimised = host->status().frames;
            move (1000.0);
            expectEquals (static_cast<int> (host->status().frames - minimised), 0);
            host->setEffects ({});
            host->getPeer()->setMinimised (false);
            shows (juce::Colour (0xff204080), "restored", 300);
            expect (host->tier() == RenderTier::gl && host->events().empty());
            host->stop();
        }

        {
            // The render thread blocks for 3.5 s after 1.5 s of rendering.
            auto host = makeHost ("gl-hang=3500");
            expect (Pump::until ([&] { return host->status().frames > 0; }, 8000));
            GapWatcher watcher;
            watcher.armed = true;

            const auto start = juce::Time::getMillisecondCounterHiRes();
            expect (Pump::until ([&] { return host->tier() == RenderTier::cpu; }, 12000));
            const auto fellBackAfter = juce::Time::getMillisecondCounterHiRes() - start;
            logMessage ("fell back after " + juce::String (fellBackAfter, 0) + " ms; retired "
                        + juce::String (host->retiredCount()) + "; worst message-thread gap "
                        + juce::String (watcher.worstGapMs, 0) + " ms");

            expect (! host->events().empty() && host->events()[0].cause == FallbackCause::watchdogTimeout);
            expect (watcher.worstGapMs < 400.0,
                    "gap " + juce::String (watcher.worstGapMs)); // the UI kept ticking through the hang

            // Once the driver comes back (the hang ends), the old renderer is detached for good.
            expect (Pump::until ([&] { return host->retiredCount() == 0; }, 15000));
            logMessage ("retired renderer released; worst gap overall " + juce::String (watcher.worstGapMs, 0) + " ms");
            expect (watcher.worstGapMs < 400.0);
            expect (host->tier() == RenderTier::cpu);
            host->stop();
        }
    }
};

RenderFallbackTests renderFallbackTests;
} // namespace
} // namespace snds::rendering
