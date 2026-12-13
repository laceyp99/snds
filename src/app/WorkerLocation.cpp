#include "app/WorkerLocation.h"

namespace snds
{
juce::StringArray WorkerLocation::commandFor (const juce::String& workerCommand) const
{
    return { pythonExecutable().getFullPathName(), "-I", "-m", "snds_worker", workerCommand };
}

WorkerLocation WorkerLocation::resolve (const juce::File& commandLineRoot,
                                        const juce::String& environmentRoot,
                                        const juce::File& workingDirectory,
                                        const juce::File& besideApp,
                                        const juce::File& buildDefault)
{
    if (commandLineRoot != juce::File())
        return { commandLineRoot, "--worker-root" };

    const auto fromEnvironment = environmentRoot.trim().trimCharactersAtStart ("\"").trimCharactersAtEnd ("\"").trim();

    if (fromEnvironment.isNotEmpty())
        return { workingDirectory.getChildFile (fromEnvironment), rootVariable };

    if (besideApp.getChildFile ("pyproject.toml").existsAsFile())
        return { besideApp, "next to the app" };

    return { buildDefault, "build default" };
}

WorkerLocation WorkerLocation::fromEnvironment (const juce::File& commandLineRoot)
{
    // A release zip puts the worker next to SNDS.exe. A source build knows its own checkout:
    // SNDS_DEFAULT_WORKER_ROOT is set on this file only, by CMake.
    const auto besideApp = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getSiblingFile ("worker");
    const juce::File buildDefault (juce::String (juce::CharPointer_UTF8 (SNDS_DEFAULT_WORKER_ROOT)));

    return resolve (commandLineRoot,
                    juce::SystemStats::getEnvironmentVariable (rootVariable, {}),
                    juce::File::getCurrentWorkingDirectory(),
                    besideApp,
                    buildDefault);
}
} // namespace snds
