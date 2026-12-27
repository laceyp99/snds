#include "TestHelpers.h"
#include "ui/ArtworkConfirmationPanel.h"
#include "ui/ImportPanel.h"

#include <map>
#include <memory>
#include <vector>

namespace snds
{
namespace
{
ArtworkChoice choiceNamed (const juce::String& name)
{
    ArtworkChoice choice;
    choice.origin = ArtworkChoice::Origin::file;
    choice.image.extension = name; // stands in for the picture
    return choice;
}

ImageData cover()
{
    ImageData image;
    image.bytes = encodePng (makeFallbackArtwork ("cover", 32));
    image.extension = "png";
    return image;
}

// Reads that hang, as on a share that does not answer, until they are released one by one.
struct HeldReads
{
    std::function<std::optional<ArtworkChoice> (const juce::File&, juce::String&)> function() const
    {
        return [events = events] (const juce::File& file, juce::String& error) -> std::optional<ArtworkChoice>
        {
            if (const auto held = events->find (file.getFileName()); held != events->end())
                held->second->wait();

            if (file.getFileName().startsWith ("bad"))
            {
                error = file.getFileName() + " could not be read.";
                return std::nullopt;
            }

            return choiceNamed (file.getFileName());
        };
    }

    // Before the panel reads anything: the threads only look the events up.
    void hold (const juce::String& name) { (*events)[name] = std::make_shared<juce::WaitableEvent> (true); }
    void release (const juce::String& name) { events->at (name)->signal(); }

    ~HeldReads()
    {
        for (auto& [name, event] : *events)
            event->signal();
    }

    using Events = std::map<juce::String, std::shared_ptr<juce::WaitableEvent>>;
    std::shared_ptr<Events> events = std::make_shared<Events>();
};

juce::File named (const juce::String& name)
{
    return juce::File ("C:\\pictures").getChildFile (name);
}

class ArtworkQuestionTests final : public juce::UnitTest
{
public:
    ArtworkQuestionTests()
        : juce::UnitTest ("Artwork question", "snds")
    {
    }

    void runTest() override
    {
        beginTest ("The detected cover can be used once it is decoded; bytes that are no picture count as none");
        {
            test::DispatchQueue queue;
            ArtworkConfirmationPanel panel (queue.dispatcher());
            std::vector<ArtworkChoice> chosen;
            panel.onChosen = [&] (ArtworkChoice choice) { chosen.push_back (std::move (choice)); };

            panel.show ("song.mp3", "song.mp3", cover());
            expect (queue.pumpUntil ([&] { return ! panel.isLoading(); }));
            expect (panel.hasDetectedArtwork() && panel.useThisControl().isVisible()
                    && panel.useThisControl().isEnabled());
            panel.useThisControl().onClick();
            expect (chosen.size() == 1 && chosen[0].origin == ArtworkChoice::Origin::embedded
                    && chosen[0].image.bytes == cover().bytes);

            auto damaged = cover();
            damaged.bytes.setSize (40);
            panel.show ("song.mp3", "song.mp3", damaged);
            expect (queue.pumpUntil ([&] { return ! panel.isLoading(); }));
            expect (! panel.hasDetectedArtwork() && ! panel.useThisControl().isVisible());

            panel.show ("song.mp3", "song.mp3", std::nullopt);
            expect (! panel.isLoading() && ! panel.useThisControl().isVisible());
        }

        beginTest ("While a chosen file hangs, another one can be chosen, and only that one is used");
        {
            test::DispatchQueue queue;
            HeldReads reads;
            reads.hold ("hangs.png");
            reads.hold ("bad.png");
            ArtworkConfirmationPanel panel (queue.dispatcher());
            panel.readArtwork = reads.function();
            juce::StringArray chosen;
            panel.onChosen = [&] (const ArtworkChoice& choice) { chosen.add (choice.image.extension); };
            panel.show ("song.mp3", "song.mp3", std::nullopt);

            panel.chooseFile (named ("hangs.png"));
            expect (panel.isLoading() && chosen.isEmpty());
            expect (panel.getMessage().contains ("Reading hangs.png"));

            panel.chooseFile (named ("bad.png")); // gives up on the first; fails in the end
            reads.release ("bad.png");
            expect (queue.pumpUntil ([&] { return ! panel.isLoading(); }));
            expect (chosen.isEmpty() && panel.getMessage().contains ("bad.png could not be read"));

            panel.chooseFile (named ("good.png"));
            expect (queue.pumpUntil ([&] { return ! chosen.isEmpty(); }));

            reads.release ("hangs.png"); // too late: it was given up
            settle (queue);
            expect (chosen == juce::StringArray { "good.png" }, chosen.joinIntoString (", "));
        }

        beginTest ("Using the default artwork while a chosen file hangs decides at once, and once");
        {
            test::DispatchQueue queue;
            HeldReads reads;
            reads.hold ("hangs.png");
            ArtworkConfirmationPanel panel (queue.dispatcher());
            panel.readArtwork = reads.function();
            std::vector<ArtworkChoice::Origin> chosen;
            panel.onChosen = [&] (const ArtworkChoice& choice) { chosen.push_back (choice.origin); };
            panel.show ("song.mp3", "song.mp3", std::nullopt);

            panel.chooseFile (named ("hangs.png"));
            panel.useDefaultControl().onClick();
            expect (chosen == std::vector { ArtworkChoice::Origin::fallback } && ! panel.isLoading());

            reads.release ("hangs.png");
            settle (queue);
            expectEquals (static_cast<int> (chosen.size()), 1);
        }

        beginTest ("Closing the panel does not wait for a chosen file that hangs, and nothing arrives afterwards");
        {
            test::DispatchQueue queue;
            HeldReads reads;
            reads.hold ("hangs.png");
            int decisions = 0;
            {
                ArtworkConfirmationPanel panel (queue.dispatcher());
                panel.readArtwork = reads.function();
                panel.onChosen = [&] (const ArtworkChoice&) { ++decisions; };
                panel.show ("song.mp3", "song.mp3", std::nullopt);
                panel.chooseFile (named ("hangs.png"));
                expect (panel.isLoading());
            } // the read is still held here: a destructor that waited for it would never return

            reads.release ("hangs.png");
            settle (queue);
            expectEquals (decisions, 0);
        }

        beginTest ("Cancelling the import while a chosen file hangs: the next song's question does not get it");
        {
            HeldReads reads;
            reads.hold ("hangs.png");
            ImportPanel panel;
            panel.getArtworkPanel().readArtwork = reads.function();
            int decisions = 0;
            panel.onArtworkChosen = [&] (const ArtworkChoice&) { ++decisions; };

            SessionStatus asking;
            asking.state = SessionState::awaitingArtwork;
            asking.songName = "first.mp3";
            panel.setStatus (asking);
            panel.getArtworkPanel().chooseFile (named ("hangs.png"));
            expect (panel.getArtworkPanel().isLoading());

            panel.setStatus ({}); // cancelled
            expect (! panel.getArtworkPanel().isLoading());

            asking.songName = "second.mp3";
            panel.setStatus (asking);
            reads.release ("hangs.png");
            juce::Thread::sleep (50);
            expect (! panel.getArtworkPanel().isLoading() && decisions == 0);
        }
    }

private:
    // Time for an abandoned read to finish and (wrongly) post its result.
    static void settle (test::DispatchQueue& queue)
    {
        juce::Thread::sleep (50);
        queue.runQueued();
    }
};

ArtworkQuestionTests artworkQuestionTests;
} // namespace
} // namespace snds
