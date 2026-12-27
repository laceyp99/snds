#pragma once

#include <juce_core/juce_core.h>

#include <map>
#include <memory>
#include <mutex>

namespace snds
{
/** What fails together: the server of a network path, or the drive ("c:"). */
inline juce::String diskOf (const juce::File& file)
{
    const auto path = file.getFullPathName().toLowerCase();
    return path.startsWith ("\\\\") ? path.substring (2).upToFirstOccurrenceOf ("\\", false, false)
                                    : path.substring (0, 2);
}

/** How many background threads may wait for the same disk at once. A server that does not answer holds each
    for about 21 seconds, so clicking again must not pile them up, nor hold up files on other disks. */
class DiskLimit
{
public:
    explicit DiskLimit (int threadsPerDisk)
        : most (threadsPerDisk)
    {
    }

    /** A place at the file's disk, or null if all are taken. It is free again once every copy is gone, and may
        outlive this object. */
    std::shared_ptr<void> enter (const juce::File& file) const
    {
        const auto disk = diskOf (file);
        const std::lock_guard<std::mutex> lock (state->mutex);

        if (state->used[disk] >= most)
            return nullptr;

        ++state->used[disk];
        return { state.get(),
                 [state = state, disk] (void*)
                 {
                     const std::lock_guard<std::mutex> leaving (state->mutex);
                     --state->used[disk];
                 } };
    }

private:
    struct State
    {
        std::mutex mutex;
        std::map<juce::String, int> used;
    };

    const int most;
    const std::shared_ptr<State> state = std::make_shared<State>();
};
} // namespace snds
