#include "ui/ArtworkLoader.h"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace snds
{
ArtworkLoader::ArtworkLoader (Dispatcher dispatcherToUse)
    : dispatcher (std::move (dispatcherToUse))
{
}

void ArtworkLoader::load (Decode decode, Done done)
{
    waitingDecode = std::move (decode);
    wantedDone = std::move (done);

    if (task == nullptr)
        start (maxWaitMs);
}

void ArtworkLoader::cancel()
{
    waitingDecode = nullptr;
    wantedDone = nullptr;
}

void ArtworkLoader::start (int waitMs)
{
    // The delivery goes to the caller while it waits here, and through the dispatcher after that.
    struct Handover
    {
        std::mutex mutex;
        std::condition_variable arrived;
        std::function<void()> delivery;
        bool callerWaits = true;
    };

    auto handover = std::make_shared<Handover>();

    task = std::make_unique<AsyncTask<juce::Image>> (
        [handover, later = dispatcher] (std::function<void()> delivery)
        {
            {
                const std::lock_guard lock (handover->mutex);

                if (handover->callerWaits)
                {
                    handover->delivery = std::move (delivery);
                    handover->arrived.notify_one();
                    return;
                }
            }

            later (std::move (delivery));
        },
        std::exchange (waitingDecode, nullptr),
        [this] (juce::Image image) { finished (std::move (image)); });

    std::function<void()> delivery;
    {
        std::unique_lock lock (handover->mutex);
        handover->arrived.wait_for (
            lock, std::chrono::milliseconds (waitMs), [&] { return handover->delivery != nullptr; });
        handover->callerWaits = false;
        delivery = std::exchange (handover->delivery, nullptr);
    }

    if (delivery != nullptr)
        delivery();
}

void ArtworkLoader::finished (juce::Image image)
{
    task.reset(); // its thread has nothing left to do

    if (waitingDecode != nullptr)
    {
        image = {}; // superseded: free it before the next one is decoded
        start (0);
    }
    else if (const auto done = std::exchange (wantedDone, nullptr))
    {
        done (std::move (image));
    }
}
} // namespace snds
