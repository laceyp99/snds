#pragma once

#include <juce_core/juce_core.h>

#include <atomic>
#include <cstdint>

namespace snds::audio
{
/** The seeks of a loaded song.

    A generation (24 bits, wrapping) and a source-rate frame position (40 bits) live in a single
    atomic word, so the audio thread and the prefetch thread both see a coherent
    (generation, position) pair. Every stream reads this same word: a seek cannot reach some
    streams and miss others.

    A seek is requested first and goes out to the streams when nothing of the old position sounds any more.
    Requests are numbered in order, so an older one can never replace a newer one.
*/
class SeekTarget
{
public:
    struct Value
    {
        std::uint32_t generation = 0;
        std::int64_t frame = 0;

        bool operator== (const Value&) const = default;
    };

    static constexpr std::int64_t maxFrame = (std::int64_t { 1 } << 40) - 1;

    explicit SeekTarget (std::int64_t startFrame = 0) noexcept
    {
        requested.store (pack ({ 0, startFrame }));
        word.store (pack ({ 0, startFrame }));
    }

    /** The position the streams are to be at. */
    Value load() const noexcept { return unpack (word.load (std::memory_order_acquire)); }

    /** The last request, whether it went out or not. */
    Value loadRequested() const noexcept { return unpack (requested.load (std::memory_order_acquire)); }

    /** Asks for a new position. Safe from several threads: every request gets its own number. */
    void request (std::int64_t frame) noexcept
    {
        auto current = requested.load (std::memory_order_relaxed);

        // Sequentially consistent, like the load in publish(): see PlaybackEngine::process().
        while (! requested.compare_exchange_weak (current,
                                                  pack ({ unpack (current).generation + 1, frame }),
                                                  std::memory_order_seq_cst,
                                                  std::memory_order_relaxed))
        {
        }
    }

    /** Asks for a new position, unless there was another request after `generation`. */
    void requestAfter (std::uint32_t generation, std::int64_t frame) noexcept
    {
        auto current = requested.load (std::memory_order_relaxed);

        if (unpack (current).generation == generation)
            requested.compare_exchange_strong (
                current, pack ({ generation + 1, frame }), std::memory_order_release, std::memory_order_relaxed);
    }

    /** True while the last request has not gone out. */
    bool isWaiting() const noexcept { return isNewer (loadRequested(), load()); }

    /** Sends the last request to the streams, if it has not gone out. Safe from several threads (the control
        thread, or the audio thread once a seek's fade-out has finished). */
    void publish() noexcept
    {
        const auto next = unpack (requested.load (std::memory_order_seq_cst));
        auto current = word.load (std::memory_order_relaxed);

        while (isNewer (next, unpack (current)))
            if (word.compare_exchange_weak (current, pack (next), std::memory_order_release, std::memory_order_relaxed))
                return;
    }

private:
    static constexpr std::uint32_t generationMask = 0xFFFFFF;

    static bool isNewer (Value a, Value b) noexcept
    {
        const auto ahead = (a.generation - b.generation) & generationMask;
        return ahead != 0 && ahead <= generationMask / 2;
    }

    static std::uint64_t pack (Value value) noexcept
    {
        const auto frame = static_cast<std::uint64_t> (juce::jlimit<std::int64_t> (0, maxFrame, value.frame));
        return (static_cast<std::uint64_t> (value.generation & generationMask) << 40) | frame;
    }

    static Value unpack (std::uint64_t packed) noexcept
    {
        return { static_cast<std::uint32_t> (packed >> 40),
                 static_cast<std::int64_t> (packed & static_cast<std::uint64_t> (maxFrame)) };
    }

    std::atomic<std::uint64_t> requested { 0 };
    std::atomic<std::uint64_t> word { 0 };
};
} // namespace snds::audio
