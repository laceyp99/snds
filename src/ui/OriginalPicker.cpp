#include "ui/OriginalPicker.h"

#include <utility>

namespace snds
{
namespace
{
constexpr int frameMs = 20;    // waited for on the spot: a normal disk has answered
constexpr int slowMs = 300;    // then the user is told
constexpr int giveUpMs = 2000; // then the dialog opens without the folder

juce::File fallbackFolder()
{
    return juce::File::getSpecialLocation (juce::File::userDesktopDirectory);
}
} // namespace

OriginalPicker::OriginalPicker()
    : OriginalPicker (Environment())
{
}

OriginalPicker::OriginalPicker (Environment environment)
    : env (std::move (environment))
{
}

OriginalPicker::~OriginalPicker()
{
    // First everything that could call back: closing the dialog runs messages that are waiting.
    stopTimer();
    folderCheck.reset();
    fileCheck.reset();
}

void OriginalPicker::pick (const juce::String& title, const juce::File& folder, Picked picked)
{
    dialogTitle = title;
    onPicked = std::move (picked);
    fileCheck.reset();

    if (isTimerRunning() && folder == askedFolder)
        return; // clicked again: the wait goes on, it does not start over

    askedFolder = folder;
    folderCheck = std::make_unique<AbandonableTask<juce::File>> (
        env.dispatcher,
        [folder, isFolder = env.isFolder]
        {
            // The dialog shows the parent of a folder that is gone; with neither it would search for them itself.
            return isFolder (folder) || isFolder (folder.getParentDirectory()) ? folder : fallbackFolder();
        },
        [this] (const juce::File& start) { open (start); });

    if (const auto start = folderCheck->waitBriefly (frameMs))
        open (*start);
    else
        startTimer (slow ? giveUpMs : slowMs);
}

void OriginalPicker::timerCallback()
{
    if (slow)
        return open (fallbackFolder());

    slow = true;
    startTimer (giveUpMs - slowMs);

    if (onSlowFolder)
        onSlowFolder (true);
}

void OriginalPicker::open (const juce::File& start)
{
    stopTimer();
    folderCheck.reset();

    if (std::exchange (slow, false) && onSlowFolder)
        onSlowFolder (false);

    if (env.show != nullptr)
        env.show (dialogTitle, start, [this] (const juce::File& file) { chosen (file); });
    else
        showDialog (start);
}

void OriginalPicker::showDialog (const juce::File& start)
{
    chooser = std::make_unique<juce::FileChooser> (dialogTitle, start, "*.wav;*.mp3");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc) { chosen (fc.getResult()); });
}

void OriginalPicker::chosen (const juce::File& file)
{
    if (file == juce::File())
        return;

    fileCheck = std::make_unique<AbandonableTask<bool>> (
        env.dispatcher,
        [file, isFile = env.isFile] { return isFile (file); },
        [this, file] (bool) { onPicked (file); });

    if (fileCheck->waitBriefly (frameMs))
        onPicked (file); // found or not: whoever uses it explains a missing file
}
} // namespace snds
