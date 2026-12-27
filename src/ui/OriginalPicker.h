#pragma once

#include "app/AsyncTask.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

namespace snds
{
/** The file dialog of the Locate buttons. It starts in the folder where the original was last seen, which
    can be on a network share that no longer answers, so the disk is only asked in the background: if the
    folder has not answered after 2 seconds, the dialog opens on the Desktop instead. (Never without a folder:
    Windows would then go back to the one it remembers, which can be the same dead share.)

    Use from the message thread. Destroying it closes the dialog; `picked` is not called afterwards. */
class OriginalPicker final : private juce::Timer
{
public:
    using Picked = std::function<void (const juce::File&)>;

    struct Environment
    {
        Dispatcher dispatcher = messageThreadDispatcher();

        /** Run on background threads and may outlive the picker, so they must own what they use. */
        std::function<bool (const juce::File&)> isFolder = [] (const juce::File& file) { return file.isDirectory(); };
        std::function<bool (const juce::File&)> isFile = [] (const juce::File& file) { return file.existsAsFile(); };

        /** Shows the dialog and reports the choice, an empty File if cancelled. By default the Windows dialog. */
        std::function<void (const juce::String& title, const juce::File& start, Picked)> show;
    };

    OriginalPicker();
    explicit OriginalPicker (Environment environment);
    ~OriginalPicker() override;

    /** True when the folder takes long enough to say so, false when the dialog opens after that. */
    std::function<void (bool)> onSlowFolder;

    /** `picked` gets the chosen file once its disk has answered for it, so using it does not hang. */
    void pick (const juce::String& title, const juce::File& folder, Picked picked);

private:
    void timerCallback() override; // the folder takes long, then too long
    void open (const juce::File& start);
    void chosen (const juce::File& file);
    void showDialog (const juce::File& start);

    Environment env;
    juce::String dialogTitle;
    juce::File askedFolder;
    bool slow = false; // onSlowFolder was told
    Picked onPicked;
    std::unique_ptr<AbandonableTask<juce::File>> folderCheck;
    std::unique_ptr<AbandonableTask<bool>> fileCheck;
    std::unique_ptr<juce::FileChooser> chooser;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (OriginalPicker)
};
} // namespace snds
