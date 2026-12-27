#pragma once

#include <juce_core/juce_core.h>

namespace snds
{
/** Shows a file in Explorer without waiting for its disk: Windows looks the file up first, which takes about
    21 seconds on a network share that no longer answers. Does nothing while an earlier call is still waiting,
    so clicking again does not pile up threads. */
void revealWithoutWaiting (const juce::File& file);
} // namespace snds
