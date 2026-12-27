#include "app/RevealFile.h"

#include "app/DiskLimit.h"

#include <thread>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <objbase.h>

namespace snds
{
void revealWithoutWaiting (const juce::File& file, std::function<void (const juce::File&)> show)
{
    static const DiskLimit limit (1);
    const auto place = limit.enter (file);

    if (place == nullptr)
        return;

    std::thread (
        [file, show = std::move (show), place]
        {
            const auto com = CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            show (file);

            if (SUCCEEDED (com))
                CoUninitialize();
        })
        .detach();
}
} // namespace snds
