#pragma once

#include <juce_core/juce_core.h>

#include <functional>

namespace snds
{
/** Shows a file in Explorer without waiting for its disk: Windows looks the file up first, which takes about
    21 seconds on a network share that no longer answers. Does nothing while an earlier call still waits for the
    same disk or server, so clicking again does not pile up threads. `show` runs on a background thread. */
void revealWithoutWaiting (
    const juce::File& file,
    std::function<void (const juce::File&)> show = [] (const juce::File& found) { found.revealToUser(); });
} // namespace snds
