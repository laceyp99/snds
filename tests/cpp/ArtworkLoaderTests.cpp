#include "TestHelpers.h"
#include "ui/ArtworkLoader.h"

#include <atomic>
#include <memory>
#include <vector>

namespace snds
{
namespace
{
juce::Image picture (int width)
{
    return { juce::Image::RGB, width, 1, true };
}

// A decode that does not return until it is released.
struct HeldDecode
{
    ArtworkLoader::Decode giving (int width) const
    {
        return [event = released, width]
        {
            event->wait();
            return picture (width);
        };
    }

    std::shared_ptr<juce::WaitableEvent> released = std::make_shared<juce::WaitableEvent> (true);
};

class ArtworkLoaderTests final : public juce::UnitTest
{
public:
    ArtworkLoaderTests()
        : juce::UnitTest ("Artwork loader", "snds")
    {
    }

    void runTest() override
    {
        beginTest ("A slow picture does not hold up the caller and is delivered through the dispatcher");
        {
            test::DispatchQueue queue;
            ArtworkLoader loader (queue.dispatcher());
            const HeldDecode held;
            std::vector<int> shown;

            loader.load (held.giving (7), [&] (juce::Image image) { shown.push_back (image.getWidth()); });
            expect (loader.isLoading() && shown.empty()); // load() returned although the decode has not

            held.released->signal();
            expect (queue.pumpUntil ([&] { return ! loader.isLoading(); }));
            expect (shown == std::vector<int> { 7 });
        }

        beginTest ("Only the newest request is delivered, and the ones skipped on the way are never decoded");
        {
            test::DispatchQueue queue;
            ArtworkLoader loader (queue.dispatcher());
            const HeldDecode held;
            std::vector<int> shown;
            std::atomic<bool> skippedRan { false };
            const auto show = [&] (juce::Image image) { shown.push_back (image.getWidth()); };

            loader.load (held.giving (1), show);
            loader.load (
                [&]
                {
                    skippedRan = true;
                    return picture (2);
                },
                show);
            loader.load ([] { return picture (3); }, show);

            held.released->signal();
            expect (queue.pumpUntil ([&] { return ! loader.isLoading(); }));
            expect (shown == std::vector<int> { 3 });
            expect (! skippedRan);
        }

        beginTest ("A cancelled request is never delivered, and the loader can be used again");
        {
            test::DispatchQueue queue;
            ArtworkLoader loader (queue.dispatcher());
            const HeldDecode held;
            std::vector<int> shown;
            const auto show = [&] (juce::Image image) { shown.push_back (image.getWidth()); };

            loader.load (held.giving (1), show);
            loader.cancel();
            expect (! loader.isLoading());
            loader.load ([] { return picture (2); }, show);

            held.released->signal();
            expect (queue.pumpUntil ([&] { return ! loader.isLoading(); }));
            expect (shown == std::vector<int> { 2 });
        }

        beginTest ("Nothing is delivered after the loader is destroyed");
        {
            test::DispatchQueue queue;
            const HeldDecode held;
            int deliveries = 0;
            {
                ArtworkLoader loader (queue.dispatcher());
                loader.load (held.giving (1), [&] (const juce::Image&) { ++deliveries; });
                held.released->signal();
            }
            queue.runQueued();
            expectEquals (deliveries, 0);
        }
    }
};

ArtworkLoaderTests artworkLoaderTests;
} // namespace
} // namespace snds
