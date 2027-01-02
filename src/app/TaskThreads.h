#pragma once

#include <functional>

namespace snds
{
/** Runs `job` at once on a background thread, which is kept for a later job when it ends: with NVIDIA's
    OpenGL driver loaded, every thread that ends leaks about 65 KB, and opening a song takes several.

    A job never waits for another one. It gets an idle thread or a new one, so a job that hangs only
    holds its own thread. `job` and everything it captured are destroyed on that thread as soon as it
    returns. The process can exit while threads are idle or hung.
*/
void runOnTaskThread (std::function<void()> job);
} // namespace snds
