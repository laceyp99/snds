#include "ui/ArtworkConfirmationPanel.h"
#include "ui/Theme.h"

#include <utility>

namespace snds
{
namespace
{
constexpr int padding = 16;
constexpr int previewSize = 220;
constexpr int maxWaitMs = 20; // for a chosen file: one on a normal disk is usually read by then
} // namespace

ArtworkConfirmationPanel::ArtworkConfirmationPanel (Dispatcher dispatcherToUse)
    : dispatcher (std::move (dispatcherToUse)),
      previewLoader (dispatcher)
{
    heading.setFont (juce::FontOptions (18.0f, juce::Font::bold));
    message.setFont (juce::FontOptions (14.0f));
    message.setMinimumHorizontalScale (1.0f);

    useThisButton.onClick = [this] { useDetected(); };
    chooseButton.onClick = [this] { chooseImage(); };
    defaultButton.onClick = [this] { useDefault(); };

    for (auto* child :
         std::initializer_list<juce::Component*> { &heading, &message, &useThisButton, &chooseButton, &defaultButton })
        addAndMakeVisible (child);

    setSize (560, previewSize + 2 * padding);
}

void ArtworkConfirmationPanel::show (const juce::String& songName,
                                     const juce::String& seed,
                                     std::optional<ImageData> detectedArtwork)
{
    dropPending();
    nameText = songName;
    seedText = seed;
    preview = {};
    detected = detectedArtwork ? std::make_shared<const ImageData> (std::move (*detectedArtwork)) : nullptr;

    if (detected == nullptr)
        return previewDecoded ({});

    heading.setText ("Artwork found in " + nameText, juce::dontSendNotification);
    showMessage ("Loading the picture...");
    useThisButton.setVisible (true);
    useThisButton.setEnabled (false); // until it is known to be a picture
    resized();
    repaint();

    previewLoader.load ([picture = detected]
                        { return fitForDisplay (decodeArtwork (picture->bytes.getData(), picture->bytes.getSize())); },
                        [this] (const juce::Image& image) { previewDecoded (image); });
}

void ArtworkConfirmationPanel::previewDecoded (const juce::Image& image)
{
    preview = image;

    if (preview.isValid())
    {
        // A chosen file that is being read, or could not be, has more to say.
        if (chosenFile == nullptr)
            showMessage ("Use this picture, pick another image, or use the default artwork.");
    }
    else
    {
        detected.reset(); // bytes that do not decode are as good as none
        preview = makeFallbackArtwork (seedText, previewSize);
        heading.setText ("No artwork found in " + nameText, juce::dontSendNotification);

        if (chosenFile == nullptr)
            showMessage ("You can choose an image or use the default artwork shown here.");
    }

    useThisButton.setVisible (detected != nullptr);
    useThisButton.setEnabled (detected != nullptr);
    resized();
    repaint();
}

void ArtworkConfirmationPanel::dropPending()
{
    previewLoader.cancel();
    chosenFile.reset();
}

void ArtworkConfirmationPanel::visibilityChanged()
{
    if (! isVisible())
        dropPending(); // decided, or the import was cancelled
}

void ArtworkConfirmationPanel::paint (juce::Graphics& g)
{
    theme::paintPlate (g, getLocalBounds().toFloat());

    const auto area = juce::Rectangle<int> (padding, padding, previewSize, previewSize);

    if (preview.isValid())
        g.drawImage (preview, area.toFloat(), juce::RectanglePlacement::centred);
}

void ArtworkConfirmationPanel::resized()
{
    auto bounds = getLocalBounds().reduced (padding);
    bounds.removeFromLeft (previewSize + padding);

    heading.setBounds (bounds.removeFromTop (28));
    message.setBounds (bounds.removeFromTop (48));
    bounds.removeFromTop (8);

    for (auto* button : { &useThisButton, &chooseButton, &defaultButton })
    {
        if (button->isVisible())
        {
            button->setBounds (bounds.removeFromTop (32).withWidth (200));
            bounds.removeFromTop (8);
        }
    }
}

void ArtworkConfirmationPanel::showMessage (const juce::String& text)
{
    message.setText (text, juce::dontSendNotification);
}

void ArtworkConfirmationPanel::decide (ArtworkChoice choice)
{
    dropPending();

    if (onChosen != nullptr)
        onChosen (std::move (choice));
}

void ArtworkConfirmationPanel::useDetected()
{
    if (detected)
        decide (makeEmbeddedChoice (*detected));
}

void ArtworkConfirmationPanel::useDefault()
{
    decide (makeFallbackChoice (seedText));
}

void ArtworkConfirmationPanel::chooseImage()
{
    chooser = std::make_unique<juce::FileChooser> ("Choose artwork", juce::File(), "*.png;*.jpg;*.jpeg;*.gif");

    chooser->launchAsync (
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe = juce::Component::SafePointer<ArtworkConfirmationPanel> (this)] (const juce::FileChooser& fc)
        {
            if (safe == nullptr || fc.getResult() == juce::File())
                return; // cancelled: keep the panel as it is

            safe->chooseFile (fc.getResult());
        });
}

void ArtworkConfirmationPanel::chooseFile (const juce::File& file)
{
    showMessage ("Reading " + file.getFileName() + "...");

    // Abandonable: a share that does not answer can take 21 seconds, and nothing should wait for it.
    chosenFile = std::make_unique<AbandonableTask<ChosenFile>> (
        dispatcher,
        [read = readArtwork, file]
        {
            ChosenFile result;
            result.choice = read (file, result.error);
            return result;
        },
        [this] (ChosenFile result) { chosenFileRead (std::move (result)); });

    if (auto result = chosenFile->waitBriefly (maxWaitMs))
        chosenFileRead (std::move (*result));
}

void ArtworkConfirmationPanel::chosenFileRead (ChosenFile result)
{
    chosenFile.reset();

    if (result.choice)
        decide (std::move (*result.choice));
    else
        showMessage (result.error);
}
} // namespace snds
