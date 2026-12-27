#include "app/RevealFile.h"

#include <atomic>
#include <memory>
#include <thread>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <objbase.h>

namespace snds
{
void revealWithoutWaiting (const juce::File& file)
{
    static const auto busy =
        std::make_shared<std::atomic<bool>> (false); // shared: the thread can outlive the app's end

    if (busy->exchange (true))
        return;

    std::thread (
        [file, busy = busy]
        {
            const auto com = CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            file.revealToUser();

            if (SUCCEEDED (com))
                CoUninitialize();

            *busy = false;
        })
        .detach();
}
} // namespace snds
