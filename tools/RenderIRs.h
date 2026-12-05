// ProTunez FX Toys — RenderIRs: renders the 8 bundled Space IRs with our own Plate and FdnRoom engines (v0.6 Task 20, Ruling 16).
#pragma once
#include <juce_core/juce_core.h>

namespace ptfx::tools
{
/** Renders all 8 IRs at 48 kHz as 24-bit stereo FLAC files into `dir` (created if needed) and writes PROVENANCE.txt.
    Returns false and sets `error` if anything could not be written. */
bool renderAll (const juce::File& dir, const juce::String& version, juce::String& error);
}
