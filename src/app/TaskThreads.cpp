#include "app/TaskThreads.h"

#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <new>
#include <system_error>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <objbase.h>
#include <process.h>

namespace snds
{
namespace
{
using Job = std::function<void()>;

// Opening a song runs up to about five tasks at once. Threads beyond this many (after a burst of hung
// jobs, say) end with their job. The kept ones have no time limit: ending them between two songs would
// bring the leak back.
constexpr int maxIdle = 8;

/** Lives on the stack of a thread that is waiting for its next job. */
struct IdleThread
{
    Job job;
    std::condition_variable wake;
    IdleThread* next = nullptr;
};

struct IdleThreads
{
    std::mutex mutex;
    IdleThread* first = nullptr;
    int count = 0;
};

/** Never destroyed, because threads still use it while the process exits. Not on the heap, where the
    debug runtime would report it as a leak. */
IdleThreads& idleThreads()
{
    alignas (IdleThreads) static std::byte storage[sizeof (IdleThreads)];
    static auto* threads = new (storage) IdleThreads();
    return *threads;
}

/** False if a job left something behind that the next one would notice. */
bool isLikeNew()
{
    APTTYPE apartment {};
    APTTYPEQUALIFIER qualifier {};

    // Without COM of its own a thread reports an error, or the "implicit" apartment another thread made.
    if (SUCCEEDED (CoGetApartmentType (&apartment, &qualifier)) && qualifier != APTTYPEQUALIFIER_IMPLICIT_MTA)
        return false;

    PWSTR name = nullptr;
    const bool named = SUCCEEDED (GetThreadDescription (GetCurrentThread(), &name)) && name != nullptr && *name != 0;
    LocalFree (name);

    return ! named && GetThreadPriority (GetCurrentThread()) == THREAD_PRIORITY_NORMAL;
}

/** Waits for the next job; nothing if enough threads are waiting already. */
Job nextJob()
{
    auto& idle = idleThreads();
    std::unique_lock<std::mutex> lock (idle.mutex);

    if (idle.count == maxIdle)
        return {};

    IdleThread self;
    self.next = std::exchange (idle.first, &self);
    ++idle.count;
    self.wake.wait (lock, [&self] { return self.job != nullptr; });
    return std::move (self.job);
}

/** Like a std::thread, noexcept: an exception from a job ends the process. */
unsigned __stdcall threadMain (void* firstJob) noexcept
{
    auto job = std::move (*std::unique_ptr<Job> (static_cast<Job*> (firstJob)));

    while (job != nullptr)
    {
        job();
        job = nullptr;

        if (isLikeNew())
            job = nextJob();
    }

    return 0;
}
} // namespace

void runOnTaskThread (std::function<void()> job)
{
    {
        auto& idle = idleThreads();
        const std::lock_guard<std::mutex> lock (idle.mutex);

        if (auto* thread = idle.first)
        {
            idle.first = thread->next;
            --idle.count;
            thread->job = std::move (job);
            thread->wake.notify_one();
            return;
        }
    }

    // Not a std::thread: that keeps a heap block until the thread ends, so the debug runtime would report
    // every idle thread as a leak at exit.
    auto firstJob = std::make_unique<Job> (std::move (job));
    const auto handle = _beginthreadex (nullptr, 0, threadMain, firstJob.get(), 0, nullptr);

    if (handle == 0)
        throw std::system_error (errno, std::generic_category(), "Cannot start a task thread");

    firstJob.release();
    CloseHandle (reinterpret_cast<HANDLE> (handle));
}
} // namespace snds
