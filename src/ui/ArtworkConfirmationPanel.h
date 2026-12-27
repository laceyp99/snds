#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "app/AsyncTask.h"
#include "model/Artwork.h"
#include "ui/ArtworkLoader.h"

#include <functional>
#include <memory>
#include <optional>

namespace snds
{
/** The artwork step of importing a song: shows the detected cover (or the default one when the
    file has none) and asks for a decision with "Use this", "Choose image...", and "Use default
    artwork". onChosen fires once per decision, on the message thread.

    Pictures are read and decoded in the background. The detected cover is shown when it is decoded (at once
    for an ordinary one), and "Use this" can be pressed from then on. A chosen file may be on a network share
    that does not answer: the other choices stay usable meanwhile. Making any decision, asking about another
    song or hiding the panel drops whatever is still being read.
*/
class ArtworkConfirmationPanel final : public juce::Component
{
public:
    explicit ArtworkConfirmationPanel (Dispatcher dispatcher = messageThreadDispatcher());

    /** `seed` (normally the song's file name) makes the default artwork specific to the song. */
    void show (const juce::String& songName, const juce::String& seed, std::optional<ImageData> detected);

    /** Uses the picture in `file` once it has been read (what "Choose image..." does with its file). */
    void chooseFile (const juce::File& file);

    /** Whether there is detected art that "Use this" would decide for. */
    bool hasDetectedArtwork() const noexcept { return detected != nullptr; }

    /** True while the detected cover is being decoded or a chosen file is being read. */
    bool isLoading() const noexcept { return previewLoader.isLoading() || chosenFile != nullptr; }

    juce::Button& useThisControl() noexcept { return useThisButton; }
    juce::Button& useDefaultControl() noexcept { return defaultButton; }
    juce::String getMessage() const { return message.getText(); }

    /** Reads a chosen picture, on a background thread. Tests replace it. */
    std::function<std::optional<ArtworkChoice> (const juce::File&, juce::String& error)> readArtwork = loadArtworkFile;

    std::function<void (ArtworkChoice)> onChosen;

    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;

private:
    struct ChosenFile
    {
        std::optional<ArtworkChoice> choice;
        juce::String error;
    };

    void previewDecoded (const juce::Image& image);
    void chosenFileRead (ChosenFile result);
    void dropPending();
    void useDetected();
    void useDefault();
    void chooseImage();
    void showMessage (const juce::String& text);
    void decide (ArtworkChoice choice);

    juce::String nameText, seedText;
    std::shared_ptr<const ImageData> detected; // shared with the thread that decodes it
    juce::Image preview;

    juce::Label heading, message;
    juce::TextButton useThisButton { "Use this" }, chooseButton { "Choose image..." },
        defaultButton { "Use default artwork" };
    std::unique_ptr<juce::FileChooser> chooser;

    Dispatcher dispatcher;
    ArtworkLoader previewLoader;
    std::unique_ptr<AbandonableTask<ChosenFile>> chosenFile;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ArtworkConfirmationPanel)
};
} // namespace snds
