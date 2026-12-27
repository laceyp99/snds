#include <juce_core/juce_core.h>

#include "TestHelpers.h"
#include "app/AsyncTask.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <objbase.h>

#include <atomic>
#include <memory>

namespace snds
{
namespace
{
/** Counts the threads that touched it: every one made, and those that have not ended. */
struct ThreadCounter
{
    ThreadCounter() { ++made, ++alive; }
    ~ThreadCounter() { --alive; }

    static void touch()
    {
        thread_local ThreadCounter counter;
        juce::ignoreUnused (counter);
    }

    static inline std::atomic<int> made { 0 }, alive { 0 };
};

/** What a job could leave behind on its thread. */
struct ThreadState
{
    bool hasCom = false, hasName = false, hasPriority = false;

    static ThreadState read()
    {
        ThreadState state;
        // Entering the other apartment type fails if the last job left one open.
        const auto entered = CoInitializeEx (nullptr, COINIT_MULTITHREADED);
        state.hasCom = entered != S_OK;

        if (SUCCEEDED (entered))
            CoUninitialize();

        PWSTR name = nullptr;
        GetThreadDescription (GetCurrentThread(), &name);
        state.hasName = name != nullptr && *name != 0;
        LocalFree (name);
        state.hasPriority = GetThreadPriority (GetCurrentThread()) != THREAD_PRIORITY_NORMAL;
        return state;
    }
};

class AsyncTaskTests final : public juce::UnitTest
{
public:
    AsyncTaskTests()
        : juce::UnitTest ("Async task", "snds")
    {
    }

    void runTest() override
    {
        beginTest ("Jobs that hang do not delay the next one, and their threads do not pile up afterwards");
        {
            const auto release = std::make_shared<juce::WaitableEvent> (true);
            const auto started = std::make_shared<std::atomic<int>> (0);
            std::vector<std::unique_ptr<AbandonableTask<int>>> hung;

            for (int i = 0; i < 20; ++i)
                hung.push_back (std::make_unique<AbandonableTask<int>> (
                    queue.dispatcher(),
                    [release, started]
                    {
                        ThreadCounter::touch();
                        ++*started;
                        return release->wait(), 1;
                    },
                    [] (int) {}));

            expect (eventually ([&] { return *started == 20; }), "all 20 run at the same time");

            juce::WaitableEvent ran;
            AsyncTask<int> next (queue.dispatcher(), [&] { return ran.signal(), 1; }, [] (int) {});
            expect (ran.wait (5000), "a job starts while 20 others hang");

            release->signal();
            expect (eventually ([] { return ThreadCounter::alive <= 8; }), "only a few threads are kept");
        }

        beginTest ("Threads are reused");
        {
            const int before = ThreadCounter::made;

            for (int i = 0; i < 200; ++i)
                run (ThreadCounter::touch);

            expect (ThreadCounter::made - before <= 8, juce::String (ThreadCounter::made - before) + " new threads");
        }

        beginTest ("What a job captured is gone when its AsyncTask is destroyed");
        {
            std::atomic<bool> gone { false };
            auto captured = slowToDestroy (gone);
            auto task = std::make_unique<AsyncTask<int>> (queue.dispatcher(), [captured] { return 1; }, [] (int) {});
            captured.reset();
            task.reset();
            expect (gone);
        }

        beginTest ("What an abandoned job captured goes when the job ends, without another job");
        {
            std::atomic<bool> gone { false };
            juce::WaitableEvent release (true);
            auto captured = slowToDestroy (gone);
            auto task = std::make_unique<AbandonableTask<int>> (
                queue.dispatcher(), [captured, &release] { return release.wait(), 1; }, [captured] (int) {});
            captured.reset();
            task.reset();
            expect (! gone, "still in use by the job");
            release.signal();
            expect (eventually ([&] { return gone.load(); }));
        }

        beginTest ("COM, thread name and priority do not reach the next job");
        {
            expectCleanAfter ([] { juce::ignoreUnused (CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED)); });
            expectCleanAfter ([] { SetThreadDescription (GetCurrentThread(), L"left behind"); });
            expectCleanAfter ([] { SetThreadPriority (GetCurrentThread(), THREAD_PRIORITY_LOWEST); });
        }

        beginTest ("The process exits cleanly with idle and hung threads");
        {
            // The jobs are in TestMain.cpp.
            expectEquals (runChild ("exit-with-idle-tasks"), juce::String ("done"));
            expectEquals (runChild ("exit-with-hung-tasks"), juce::String ("done"));
        }
    }

private:
    static std::shared_ptr<int> slowToDestroy (std::atomic<bool>& gone)
    {
        return { new int (0),
                 [&gone] (int* value)
                 {
                     juce::Thread::sleep (50);
                     delete value;
                     gone = true;
                 } };
    }

    template <typename Predicate>
    static bool eventually (Predicate&& holds)
    {
        for (int i = 0; i < 5000 && ! holds(); ++i)
            juce::Thread::sleep (1);

        return holds();
    }

    void run (std::function<void()> work)
    {
        AsyncTask<int> (queue.dispatcher(), [work = std::move (work)] { return work(), 1; }, [] (int) {});
    }

    void expectCleanAfter (std::function<void()> leaveBehind)
    {
        run (std::move (leaveBehind));

        for (int i = 0; i < 20; ++i)
        {
            juce::Thread::sleep (2); // the thread goes idle just after its job; the last one idle is used first
            ThreadState state;
            run ([&state] { state = ThreadState::read(); });
            expect (! state.hasCom && ! state.hasName && ! state.hasPriority);
        }
    }

    juce::String runChild (const juce::String& mode)
    {
        const auto executable = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
        juce::ChildProcess child;
        expect (child.start (juce::StringArray { executable.getFullPathName(), "-I", "-m", "snds_worker", mode }));
        expect (child.waitForProcessToFinish (10000), "the process ended");
        child.kill();
        expectEquals (static_cast<int> (child.getExitCode()), 0);
        return child.readAllProcessOutput().trim();
    }

    test::DispatchQueue queue;
};

AsyncTaskTests asyncTaskTests;
} // namespace
} // namespace snds
