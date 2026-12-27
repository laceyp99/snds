#include <juce_core/juce_core.h>

#include "TestHelpers.h"
#include "app/Settings.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <winioctl.h>

#include <chrono>
#include <mutex>
#include <thread>

namespace snds
{
namespace
{
// The shape of the settings.json an earlier SNDS prototype left in %LOCALAPPDATA%\snds.
constexpr auto oldPrototypeSettings =
    R"({"schema": 1, "force_cpu": true, "recent": [{"path": "D:\\Music\\song.mp3", "fingerprint": "d1ed8ccf"}]})";

/** Keeps the file open so that nobody can replace it, as a virus scanner or a backup does. */
class LockedFile
{
public:
    explicit LockedFile (const juce::File& file)
        : handle (CreateFileW (file.getFullPathName().toWideCharPointer(),
                               GENERIC_READ,
                               FILE_SHARE_READ,
                               nullptr,
                               OPEN_EXISTING,
                               0,
                               nullptr))
    {
    }

    ~LockedFile() { CloseHandle (handle); }

    bool isLocked() const { return handle != INVALID_HANDLE_VALUE; }

private:
    const HANDLE handle;

    JUCE_DECLARE_NON_COPYABLE (LockedFile)
};

/** Makes the disk stop answering for one file: whoever replaces it waits until release(). It holds
    an oplock (Windows makes others wait while the holder has not let go of the file). */
class HungFile
{
public:
    explicit HungFile (const juce::File& file)
        : handle (CreateFileW (file.getFullPathName().toWideCharPointer(),
                               GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr,
                               OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED,
                               nullptr))
    {
        overlapped.hEvent = CreateEventW (nullptr, TRUE, FALSE, nullptr);
        hanging = ! DeviceIoControl (handle, FSCTL_REQUEST_BATCH_OPLOCK, nullptr, 0, nullptr, 0, nullptr, &overlapped)
               && GetLastError() == ERROR_IO_PENDING;
    }

    ~HungFile()
    {
        release();
        CloseHandle (overlapped.hEvent);
    }

    bool isHanging() const { return hanging; }

    /** True once somebody is waiting for the file. */
    bool waitForVictim() const { return WaitForSingleObject (overlapped.hEvent, 10000) == WAIT_OBJECT_0; }

    void release()
    {
        if (handle == INVALID_HANDLE_VALUE)
            return;

        CloseHandle (handle);
        handle = INVALID_HANDLE_VALUE;
        WaitForSingleObject (overlapped.hEvent, 10000);
    }

private:
    HANDLE handle;
    OVERLAPPED overlapped {};
    bool hanging = false;

    JUCE_DECLARE_NON_COPYABLE (HungFile)
};

/** Collects what is logged while it exists. */
class LogCapture final : public juce::Logger
{
public:
    LogCapture() { juce::Logger::setCurrentLogger (this); }
    ~LogCapture() override { juce::Logger::setCurrentLogger (nullptr); }

    juce::StringArray getLines() const
    {
        const std::lock_guard lock (mutex);
        return lines;
    }

private:
    void logMessage (const juce::String& message) override
    {
        const std::lock_guard lock (mutex);
        lines.add (message);
    }

    mutable std::mutex mutex;
    juce::StringArray lines;
};

template <typename Work>
double millisecondsFor (Work&& work)
{
    const auto start = juce::Time::getMillisecondCounterHiRes();
    work();
    return juce::Time::getMillisecondCounterHiRes() - start;
}

class SettingsTests final : public juce::UnitTest
{
public:
    SettingsTests()
        : juce::UnitTest ("Settings", "snds")
    {
    }

    void runTest() override
    {
        beginTest ("A missing file gives defaults and writes nothing");
        {
            const test::ScopedTempDirectory temp;
            Settings settings (temp.child ("settings.json"));
            const auto result = settings.load();

            expect (result.status == Settings::LoadStatus::missing);
            expect (result.warnings.isEmpty());
            expect (! settings.getForceCpu());
            expect (! settings.getFile().exists());
        }

        beginTest ("Saved settings are an SNDS file that loads back");
        {
            const test::ScopedTempDirectory temp;
            const auto file = temp.child ("settings.json");

            Settings settings (file);
            settings.load();
            settings.setForceCpu (true);
            expect (settings.save().wasOk());
            expect (settings.getLastBackup() == juce::File());

            const auto json = juce::JSON::parse (file);
            expectEquals (json["format"].toString(), juce::String (Settings::formatName));
            expectEquals (static_cast<int> (json["version"]), Settings::formatVersion);
            expect (static_cast<bool> (json["forceCpu"]));

            Settings reloaded (file);
            const auto result = reloaded.load();
            expect (result.status == Settings::LoadStatus::loaded);
            expect (result.warnings.isEmpty());
            expect (reloaded.getForceCpu());
        }

        beginTest ("Old prototype settings are foreign: defaults now, one backup on the first save");
        {
            const test::ScopedTempDirectory temp;
            const auto file = temp.child ("settings.json");
            file.replaceWithText (oldPrototypeSettings);

            Settings settings (file);
            const auto result = settings.load();
            expect (result.status == Settings::LoadStatus::foreign);
            expectEquals (result.warnings.size(), 1);
            expect (! settings.getForceCpu(), "foreign keys must not be adopted");

            expect (settings.save().wasOk());
            const auto backup = temp.child ("settings.json.bak");
            expect (settings.getLastBackup() == backup);
            expectEquals (backup.loadFileAsString(), juce::String (oldPrototypeSettings));
            expectEquals (juce::JSON::parse (file)["format"].toString(), juce::String (Settings::formatName));

            expect (settings.save().wasOk());
            expect (settings.getLastBackup() == juce::File());
            expectEquals (temp.get().getNumberOfChildFiles (juce::File::findFiles), 2);

            Settings reloaded (file);
            expect (reloaded.load().status == Settings::LoadStatus::loaded);
        }

        beginTest ("Unparseable settings are backed up before being replaced");
        {
            const test::ScopedTempDirectory temp;
            const auto file = temp.child ("settings.json");
            file.replaceWithText ("{not json");

            Settings settings (file);
            expect (settings.load().status == Settings::LoadStatus::invalid);
            expect (settings.save().wasOk());
            expectEquals (temp.child ("settings.json.bak").loadFileAsString(), juce::String ("{not json"));
        }

        beginTest ("An existing backup is never overwritten");
        {
            const test::ScopedTempDirectory temp;
            const auto file = temp.child ("settings.json");
            const auto olderBackup = temp.child ("settings.json.bak");
            olderBackup.replaceWithText ("older backup");
            file.replaceWithText ("[1, 2]");

            Settings settings (file);
            expect (settings.load().status == Settings::LoadStatus::invalid);
            expect (settings.save().wasOk());

            expectEquals (olderBackup.loadFileAsString(), juce::String ("older backup"));
            expect (settings.getLastBackup().existsAsFile() && settings.getLastBackup() != olderBackup);
            expectEquals (settings.getLastBackup().loadFileAsString(), juce::String ("[1, 2]"));
        }

        beginTest ("Settings from a newer SNDS are backed up, not silently replaced");
        {
            const test::ScopedTempDirectory temp;
            const auto file = temp.child ("settings.json");
            file.replaceWithText (R"({"format": "snds-settings", "version": 99, "forceCpu": true})");

            Settings settings (file);
            expect (settings.load().status == Settings::LoadStatus::newerVersion);
            expect (! settings.getForceCpu());
            expect (settings.save().wasOk());
            expect (settings.getLastBackup().existsAsFile());
        }

        beginTest ("Invalid values fall back to defaults and unknown keys survive a save");
        {
            const test::ScopedTempDirectory temp;
            const auto file = temp.child ("settings.json");
            file.replaceWithText (
                R"({"format": "snds-settings", "version": 1, "forceCpu": "yes", "future": {"a": 1}})");

            Settings settings (file);
            const auto result = settings.load();
            expect (result.status == Settings::LoadStatus::loaded);
            expectEquals (result.warnings.size(), 1);
            expect (! settings.getForceCpu());

            expect (settings.save().wasOk());
            expect (settings.getLastBackup() == juce::File());
            expectEquals (static_cast<int> (juce::JSON::parse (file)["future"]["a"]), 1);
        }

        beginTest ("Saving creates the data folder");
        {
            const test::ScopedTempDirectory temp;
            Settings settings (temp.child ("new\\home\\settings.json"));
            settings.load();
            expect (settings.save().wasOk());
            expect (settings.getFile().existsAsFile());
        }

        testBackgroundSaves();
    }

private:
    static juce::String savedDevice (const juce::File& file)
    {
        return juce::JSON::parse (file)["audioDevice"].toString();
    }

    void testBackgroundSaves()
    {
        beginTest ("A locked file does not hold up the caller; the failure is logged and a later save works");
        {
            const test::ScopedTempDirectory temp;
            const auto file = temp.child ("settings.json");
            Settings settings (file);
            settings.setAudioDeviceState ("old");
            expect (settings.save().wasOk());
            const LogCapture log;

            {
                const LockedFile locked (file);
                expect (locked.isLocked());
                settings.setAudioDeviceState ("new");
                // Five attempts 100 ms apart would take 500 ms here.
                expectLessThan (millisecondsFor ([&] { settings.saveInBackground ("Could not save it: "); }), 250.0);
                settings.load(); // waits for the save
                expectEquals (settings.getAudioDeviceState(), juce::String ("old"), "never half written");
            }

            expectEquals (log.getLines().joinIntoString ("|"),
                          "WARNING Could not save it: Could not replace " + file.getFullPathName() + ".");

            settings.setForceCpu (true);
            settings.saveInBackground ("Could not save it: ");
            settings.load();
            expect (settings.getForceCpu(), "loading right after saving gives the new values");
            expectEquals (log.getLines().size(), 1);
        }

        beginTest ("A burst of background saves is written as the first and the newest");
        {
            const test::ScopedTempDirectory temp;
            const auto file = temp.child ("settings.json");
            Settings settings (file);
            expect (settings.save().wasOk());
            const LogCapture log;

            {
                const LockedFile locked (file);

                for (int i = 0; i < 10; ++i)
                {
                    settings.setAudioDeviceState (juce::String (i));
                    settings.saveInBackground (juce::String (i) + ": ");
                }

                settings.load();
            }

            // Every write fails here, so the log shows which ones were tried.
            const auto lines = log.getLines();
            expect (lines.size() == 1 || lines.size() == 2, juce::String (lines.size()) + " writes");
            expect (lines[lines.size() - 1].startsWith ("WARNING 9: "), "the newest settings are written last");
        }

        beginTest ("Closing finishes the newest save, also on a disk that answers late");
        {
            const test::ScopedTempDirectory temp;
            const auto file = temp.child ("settings.json");
            auto settings = std::make_unique<Settings> (file);
            expect (settings->save().wasOk());

            HungFile hung (file);
            expect (hung.isHanging());
            std::thread disk (
                [&]
                {
                    hung.waitForVictim();
                    std::this_thread::sleep_for (std::chrono::milliseconds (300));
                    hung.release();
                });

            expectLessThan (millisecondsFor (
                                [&]
                                {
                                    for (const auto* device : { "first", "second", "newest" })
                                    {
                                        settings->setAudioDeviceState (device);
                                        settings->saveInBackground ("");
                                    }
                                }),
                            250.0);
            settings.reset();
            disk.join();
            expectEquals (savedDevice (file), juce::String ("newest"));
        }

        beginTest ("Closing gives up on a disk that never answers, and says so");
        {
            const test::ScopedTempDirectory temp;
            const auto file = temp.child ("settings.json");
            auto settings = std::make_unique<Settings> (file, 200);
            expect (settings->save().wasOk());
            const LogCapture log;

            HungFile hung (file);
            // Ends the test (as a failure) if closing waits for the disk after all.
            std::thread rescue (
                [&]
                {
                    hung.waitForVictim();
                    std::this_thread::sleep_for (std::chrono::seconds (3));
                    hung.release();
                });

            settings->setAudioDeviceState ("in flight");
            settings->saveInBackground ("");
            expect (hung.waitForVictim());
            settings->setAudioDeviceState ("never started");
            settings->saveInBackground ("");
            expectLessThan (millisecondsFor ([&] { settings.reset(); }), 2000.0);
            expect (log.getLines().joinIntoString ("|").startsWith ("WARNING Gave up saving settings"));

            rescue.join();

            // The write that was under way may still finish; nothing newer starts and nothing is logged.
            for (int i = 0; i < 500 && temp.get().getNumberOfChildFiles (juce::File::findFiles) > 1; ++i)
                juce::Thread::sleep (10);

            expectEquals (juce::JSON::parse (file)["format"].toString(), juce::String (Settings::formatName));
            expect (savedDevice (file) != "never started");
            expectEquals (log.getLines().size(), 1);
        }

        beginTest ("A background save backs up an unusable file once");
        {
            const test::ScopedTempDirectory temp;
            const auto file = temp.child ("settings.json");
            file.replaceWithText (R"({"format": "snds-settings", "version": 99})");

            {
                Settings settings (file);
                expect (settings.load().status == Settings::LoadStatus::newerVersion);
                settings.saveInBackground ("");
                expect (settings.load().status == Settings::LoadStatus::loaded);
                settings.saveInBackground ("");
            }

            expect (temp.child ("settings.json.bak").loadFileAsString().contains ("99"));
            expectEquals (temp.get().getNumberOfChildFiles (juce::File::findFiles), 2);
        }
    }
};

SettingsTests settingsTests;
} // namespace
} // namespace snds
