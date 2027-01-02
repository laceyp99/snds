#pragma once

#include "app/TaskThreads.h"

#include <juce_events/juce_events.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <latch>
#include <memory>
#include <mutex>
#include <optional>

namespace snds
{
/** Hands a closure to the thread that owns the UI (by default the JUCE message thread). */
using Dispatcher = std::function<void (std::function<void()>)>;

inline Dispatcher messageThreadDispatcher()
{
    return [] (std::function<void()> work) { juce::MessageManager::callAsync (std::move (work)); };
}

/** Runs `work` on a background thread (see runOnTaskThread) and delivers its result through the
    dispatcher. Destroying the object waits for `work` to return and guarantees `done` is not called
    afterwards, so `done` may capture the owner. `work` should be bounded; it cannot be interrupted.
*/
template <typename Result>
class AsyncTask
{
public:
    AsyncTask (Dispatcher dispatcher, std::function<Result()> work, std::function<void (Result)> done)
        : alive (std::make_shared<std::atomic<bool>> (true))
    {
        auto job =
            [alive = alive, dispatcher = std::move (dispatcher), work = std::move (work), done = std::move (done)]
        {
            auto result = work();
            dispatcher (
                [alive, done, result = std::move (result)]() mutable
                {
                    if (*alive)
                        done (std::move (result));
                });
        };

        // Everything the job captured is gone before the destructor returns.
        runOnTaskThread (
            [job = std::optional (std::move (job)), ended = ended]() mutable
            {
                (*job)();
                job.reset();
                ended->count_down();
            });
    }

    ~AsyncTask()
    {
        *alive = false;
        ended->wait();
    }

    AsyncTask (const AsyncTask&) = delete;
    AsyncTask& operator= (const AsyncTask&) = delete;

private:
    std::shared_ptr<std::atomic<bool>> alive;
    std::shared_ptr<std::latch> ended = std::make_shared<std::latch> (1);
};

/** An AsyncTask for work that can hang, such as asking an unreachable network share about a file
    (Windows takes about 21 seconds to give up). Destroying the object returns at once: the job is
    left to finish alone and its result is dropped, so `work` must own everything it uses. `done` is
    never called after destruction and may capture the owner. The dispatcher must queue its closure,
    not run it on the spot.
*/
template <typename Result>
class AbandonableTask
{
public:
    AbandonableTask (Dispatcher dispatcher, std::function<Result()> work, std::function<void (Result)> done)
        : state (std::make_shared<State>())
    {
        runOnTaskThread (
            [state = state, dispatcher = std::move (dispatcher), work = std::move (work), done = std::move (done)]
            {
                auto result = work();

                // Posting under the lock: once the destructor has returned, the dispatcher is not used.
                const std::lock_guard<std::mutex> lock (state->mutex);

                if (state->abandoned)
                    return;

                state->result = std::move (result);
                state->finished.notify_all();
                dispatcher (
                    [state, done]
                    {
                        if (auto delivered = state->take())
                            done (std::move (*delivered));
                    });
            });
    }

    ~AbandonableTask()
    {
        const std::lock_guard<std::mutex> lock (state->mutex);
        state->abandoned = true;
    }

    /** Waits at most `milliseconds` for the result. If it is returned here, `done` is not called. */
    std::optional<Result> waitBriefly (int milliseconds)
    {
        {
            std::unique_lock<std::mutex> lock (state->mutex);
            state->finished.wait_for (
                lock, std::chrono::milliseconds (milliseconds), [this] { return state->result.has_value(); });
        }

        return state->take();
    }

    AbandonableTask (const AbandonableTask&) = delete;
    AbandonableTask& operator= (const AbandonableTask&) = delete;

private:
    struct State
    {
        std::optional<Result> take()
        {
            const std::lock_guard<std::mutex> lock (mutex);
            return abandoned ? std::nullopt : std::exchange (result, std::nullopt);
        }

        std::mutex mutex;
        std::condition_variable finished;
        std::optional<Result> result;
        bool abandoned = false;
    };

    std::shared_ptr<State> state;
};
} // namespace snds
