#include <juce_core/juce_core.h>

#include <atomic>
#include <memory>
#include <vector>

#include "FakeAudioDevice.h"
#include "TestHelpers.h"
#include "app/RevealFile.h"
#include "ui/OriginalPicker.h"

namespace snds
{
namespace
{
using namespace snds::test;

class OriginalPickerTests final : public juce::UnitTest
{
public:
    OriginalPickerTests()
        : juce::UnitTest ("OriginalPicker", "snds")
    {
    }

    void runTest() override
    {
        const MessageLoop loop; // before any background thread posts to it
        testLocalFolder();
        testDeadFolder();
        testSlowFolder();
        testDeadFile();
        testClosing();
        testReveal();
    }

private:
    /** A picker whose dialog is only recorded. Everything on \\dead hangs until lookup.release(). */
    struct Rig
    {
        explicit Rig (bool foundInTheEnd = false)
        {
            const auto exists = [held = lookup.function(), foundInTheEnd] (const juce::File& file)
            {
                if (! file.getFullPathName().startsWith ("\\\\dead"))
                    return file.exists();

                held ({});
                return foundInTheEnd;
            };
            OriginalPicker::Environment environment;
            environment.isFolder = exists;
            environment.isFile = exists;
            environment.show = [this] (const juce::String&, const juce::File& start, OriginalPicker::Picked choice)
            {
                starts.push_back (start);
                choose = std::move (choice);
            };
            picker = std::make_unique<OriginalPicker> (std::move (environment));
        }

        void pick (const juce::File& folder)
        {
            picker->pick ("Locate", folder, [this] (const juce::File& file) { picked.push_back (file); });
        }

        HeldLookup lookup;
        std::vector<juce::File> starts, picked;
        OriginalPicker::Picked choose;
        std::unique_ptr<OriginalPicker> picker;
    };

    static juce::File desktop() { return juce::File::getSpecialLocation (juce::File::userDesktopDirectory); }

    void testLocalFolder()
    {
        beginTest ("OriginalPicker: a folder that answers is where the dialog opens, and its file is used");
        const ScopedTempDirectory temp;
        const auto file = temp.child ("song.wav");
        file.replaceWithText ("x");
        Rig rig;
        rig.pick (temp.get());
        expect (MessageLoop::pumpUntil ([&] { return ! rig.starts.empty(); }));
        rig.pick (temp.child ("moved")); // gone, but its parent is there: Windows shows that
        expect (MessageLoop::pumpUntil ([&] { return rig.starts.size() == 2; }));
        rig.pick (temp.child ("gone/too"));
        expect (MessageLoop::pumpUntil ([&] { return rig.starts.size() == 3; }));

        if (rig.starts.size() != 3)
            return;

        expect (rig.starts[0] == temp.get() && rig.starts[1] == temp.child ("moved") && rig.starts[2] == desktop());

        rig.choose ({});
        MessageLoop::pump (30);
        expect (rig.picked.empty(), "cancelled");
        rig.choose (file);
        expect (MessageLoop::pumpUntil ([&] { return rig.picked.size() == 1; }));
        expect (rig.picked.size() == 1 && rig.picked[0] == file);
    }

    void testDeadFolder()
    {
        beginTest ("OriginalPicker: with a folder that does not answer the dialog opens anyway, once, on the Desktop");
        Rig rig;
        std::vector<bool> slow;
        rig.picker->onSlowFolder = [&] (bool isSlow) { slow.push_back (isSlow); };
        const auto start = juce::Time::getMillisecondCounterHiRes();
        rig.pick (juce::File ("\\\\dead\\x"));
        expect (rig.starts.empty(), "the caller is not kept waiting for the grace time");
        expect (MessageLoop::pumpUntil ([&] { return ! slow.empty(); }));
        expect (rig.starts.empty() && slow == std::vector<bool> { true }, "the user is told first");

        while (rig.starts.empty() && juce::Time::getMillisecondCounterHiRes() - start < 6000.0)
        {
            rig.pick (juce::File ("\\\\dead\\x")); // impatient clicks do not start the wait over
            MessageLoop::pump (100);
        }

        expect (slow == std::vector<bool> { true, false });
        rig.lookup.release();
        MessageLoop::pump (400);
        expectEquals (static_cast<int> (rig.starts.size()), 1, "a late answer does not open a second one");
        expect (! rig.starts.empty() && rig.starts[0] == desktop());
    }

    void testSlowFolder()
    {
        beginTest ("OriginalPicker: a folder that answers late, but in time, is still where the dialog opens");
        const juce::File folder ("\\\\dead\\x");
        Rig rig { true };
        rig.pick (folder);
        MessageLoop::pump (600);
        expect (rig.starts.empty());
        rig.lookup.release();
        expect (MessageLoop::pumpUntil ([&] { return ! rig.starts.empty(); }, 1000));
        expect (rig.starts.size() == 1 && rig.starts[0] == folder);
    }

    void testReveal()
    {
        beginTest ("Show in folder: a server that hangs takes one thread, and does not hold up other disks");
        const HeldLookup held;
        const auto shown = std::make_shared<std::atomic<int>> (0);
        const auto hang = [lookup = held.function(), shown] (const juce::File& file)
        {
            ++*shown;
            lookup (file);
        };

        for (int i = 0; i < 5; ++i)
            revealWithoutWaiting (juce::File ("\\\\hung\\x\\song.wav"), hang);

        const auto healthy = std::make_shared<std::atomic<bool>> (false);
        revealWithoutWaiting (juce::File ("\\\\fine\\x\\song.wav"), [healthy] (const juce::File&) { *healthy = true; });
        expect (MessageLoop::pumpUntil ([&] { return healthy->load() && *shown > 0; }));
        expectEquals (shown->load(), 1);
    }

    void testDeadFile()
    {
        beginTest ("OriginalPicker: a chosen file whose share stops answering is handed over only when it has");
        const juce::File file ("\\\\dead\\x\\song.wav");
        Rig rig;
        rig.pick (desktop());
        expect (MessageLoop::pumpUntil ([&] { return ! rig.starts.empty(); }));

        if (rig.starts.empty())
            return;

        rig.choose (file);
        MessageLoop::pump (50);
        expect (rig.picked.empty());
        rig.lookup.release();
        expect (MessageLoop::pumpUntil ([&] { return ! rig.picked.empty(); }));
        MessageLoop::pump (50);
        expect (rig.picked.size() == 1 && rig.picked[0] == file);
    }

    void testClosing()
    {
        beginTest ("OriginalPicker: closing the app while a share hangs is immediate and opens nothing");
        Rig rig;
        rig.pick (juce::File ("\\\\dead\\x"));
        const auto start = juce::Time::getMillisecondCounterHiRes();
        rig.picker.reset();
        expect (juce::Time::getMillisecondCounterHiRes() - start < 200.0);
        rig.lookup.release();
        MessageLoop::pump (400);
        expect (rig.starts.empty());
    }
};

OriginalPickerTests originalPickerTests;
} // namespace
} // namespace snds
