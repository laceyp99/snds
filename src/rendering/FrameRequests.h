#pragma once

#include "rendering/FramePacing.h"
#include "rendering/RenderTypes.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <utility>

namespace snds::rendering
{
/** Decides when the GPU tier draws, and knows whether its render thread still answers.

    The picture depends only on the artwork, the effects and the size of the surface, so a frame is
    asked for when one of them changes (JUCE itself asks when the surface is resized or its context
    is created). One frame is enough for that: every frame is drawn whole before it is swapped in, so
    an older buffer is never shown. When the surface itself was disturbed, a few more frames follow
    (pacing::glSettleMs), because its first one can be lost. A slow heartbeat (pacing::glHeartbeatMs) asks for one when
   nothing changes, so a driver that dies under a still picture is noticed too.

    An idle render thread draws nothing, so the age of the last frame says nothing about its
    health. What counts is a frame that was asked for and has not been finished: silentMs().

    Message thread, except beginFrame() and endFrame() (render thread) and silentMs() and
    isChanging() (any thread). Nothing here waits for the render thread. */
class FrameRequests
{
public:
    /** `trigger` wakes the render thread; it must not block. Tests inject the clock. */
    explicit FrameRequests (std::function<void()> triggerFrame, std::function<double()> msClock = renderClockMs)
        : trigger (std::move (triggerFrame)),
          clock (std::move (msClock))
    {
    }

    /** The picture could be different now: draw it. */
    void pictureChanged()
    {
        changed = true;
        lastChangeMs = clock();
        request();
    }

    /** Asks for a frame only when the values differ from the ones handed over last. Store them first. */
    void effectsChangedTo (const EffectParams& effects)
    {
        if (effects == handedOver)
            return;

        handedOver = effects;
        pictureChanged();
    }

    /** The surface moved, changed size or scale, or is a new one: draw now and until it has settled. */
    void surfaceDisturbed()
    {
        lastDisturbedMs = clock();
        request();
    }

    /** False while the window is hidden or minimised: nothing is asked for. Coming back draws at once. */
    void setDrawable (bool shouldDraw)
    {
        if (std::exchange (drawable, shouldDraw) != shouldDraw)
            surfaceDisturbed();
    }

    /** The context is gone, and the frames it owed with it. */
    void contextGone()
    {
        drawable = false;
        answered = requested.load();
    }

    /** Called from the health tick: the heartbeat, and the frames that let a disturbed surface settle. */
    void tick()
    {
        const auto now = clock();

        if (now - lastRequestMs >= pacing::glHeartbeatMs || now - lastDisturbedMs <= pacing::glSettleMs)
            request();
    }

    struct Frame
    {
        std::uint64_t request = 0; // the newest request this frame answers
        bool forChange = false;    // false for a heartbeat (or a frame JUCE asked for)
    };

    /** Before the artwork and effects are read, so that a change made during the frame gets its own. */
    Frame beginFrame()
    {
        lastHeardMs = clock();
        const auto newest = requested.load();
        return { newest, changed.exchange (false) };
    }

    void endFrame (const Frame& frame)
    {
        lastHeardMs = clock();
        answered = frame.request;
    }

    /** How long the render thread has owed a frame without a sign of life; 0 when it owes none. */
    double silentMs() const
    {
        if (answered.load() == requested.load())
            return 0.0;

        return std::max (0.0, clock() - std::max (owedSinceMs.load(), lastHeardMs.load()));
    }

    /** False once the picture has been still for a heartbeat: a frame rate would mean nothing. */
    bool isChanging() const { return clock() - lastChangeMs.load() < pacing::glHeartbeatMs; }

private:
    void request()
    {
        if (! drawable)
            return;

        const auto now = clock();
        lastRequestMs = now;

        if (answered.load() == requested.load())
            owedSinceMs = now;

        ++requested;
        trigger();
    }

    static constexpr double never = -1.0e12;

    std::function<void()> trigger;
    std::function<double()> clock;

    // Message thread.
    bool drawable = false;
    EffectParams handedOver;
    double lastRequestMs = never;
    double lastDisturbedMs = never;

    // Shared.
    std::atomic<std::uint64_t> requested { 0 }, answered { 0 };
    std::atomic<bool> changed { false };
    std::atomic<double> owedSinceMs { never }, lastHeardMs { never }, lastChangeMs { never };
};
} // namespace snds::rendering
