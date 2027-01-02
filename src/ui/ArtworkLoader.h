#pragma once

#include <juce_graphics/juce_graphics.h>

#include "app/AsyncTask.h"

#include <functional>

namespace snds
{
/** Decodes a song's artwork away from the message thread, without a visible delay for ordinary covers.

    load() waits a moment (maxWaitMs) for the picture. A cover that decodes in that time is delivered
    before load() returns, so it appears together with its song; a slower one is delivered later.

    The newest request wins: an older one is never delivered. Decoding cannot be interrupted, so a new
    request waits for the one that is running. That keeps it to one decoded picture in memory at a time,
    however fast songs are switched. The destructor waits for a running decode.

    Message thread only (the thread the dispatcher delivers to). */
class ArtworkLoader
{
public:
    using Decode = std::function<juce::Image()>;
    using Done = std::function<void (juce::Image)>;

    explicit ArtworkLoader (Dispatcher dispatcherToUse = messageThreadDispatcher());

    /** Runs `decode` on another thread and hands the result (invalid if it could not be read) to `done`. */
    void load (Decode decode, Done done);

    /** Forgets the request: its `done` is not called. */
    void cancel();

    bool isLoading() const noexcept { return wantedDone != nullptr; }

    /** The longest load() may hold up the caller: about one frame of a 60 Hz screen. */
    static constexpr int maxWaitMs = 20;

private:
    void start (int waitMs);
    void finished (juce::Image image);

    Dispatcher dispatcher;
    Decode waitingDecode; // a newer request, started when the running decode returns
    Done wantedDone;      // of the newest request; null when there is none
    std::unique_ptr<AsyncTask<juce::Image>> task;
};
} // namespace snds
