// ProTunez FX Toys — IrLibrary: finds the bundled Space IRs (v0.6 Task 20, Ruling 16). JUCE side; never used on the audio thread.
#pragma once
#include "DSP/IrTools.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

namespace ptfx
{
class IrLibrary
{
public:
    enum class Source { none, file, rendered };

    struct Loaded
    {
        irtools::Channels ir;    // 48 kHz, as stored in the file (peak -1 dBFS)
        Source source = Source::none;
        juce::String message;    // "" when the file was read
    };

    /** Loader thread only. Reads bundled IR `index` from Contents/Resources/IRs, or renders the same IR in memory. */
    static Loaded load (int index);
    /** The folder the IRs are read from: the test hook if set, else Contents/Resources/IRs next to the running binary (may not exist). */
    static juce::File folder();
    /** Tests: read the IRs from this folder instead (an empty File = back to the bundle). */
    static void setFolderForTests (const juce::File& f);
    static Source lastSource();
    static juce::String lastMessage();
    /** The thread that ran load() last. */
    static juce::Thread::ThreadID lastLoadThread();
};
}
