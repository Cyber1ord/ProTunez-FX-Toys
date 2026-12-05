// ProTunez FX Toys — RenderIRs (v0.6 Task 20, Ruling 16). Console tool: RenderIRs <output folder>
// Renders the 8 bundled Space IRs with our own Plate and FdnRoom engines (Source/DSP/BundledIrs.h) and writes them as 48 kHz 24-bit stereo FLAC
// plus PROVENANCE.txt. Run by CMake at build time; the files go into every plug-in bundle and are never committed.
#include "RenderIRs.h"
#include "../Source/DSP/BundledIrs.h"
#include <juce_audio_formats/juce_audio_formats.h>

namespace ptfx::tools
{
bool renderAll (const juce::File& dir, const juce::String& version, juce::String& error)
{
    if (! dir.createDirectory().wasOk()) { error = "Cannot create " + dir.getFullPathName(); return false; }
    juce::FlacAudioFormat flac;
    const int bestCompression = flac.getQualityOptions().size() - 1;
    for (int i = 0; i < kBundledIrCount; ++i)
    {
        const auto& d = bundledIrDef (i);
        std::vector<float> l, r;
        renderBundledIr (i, kBundledIrRate, l, r);
        const auto file = dir.getChildFile (d.file);
        file.deleteFile();
        std::unique_ptr<juce::FileOutputStream> out (file.createOutputStream());
        if (out == nullptr || out->failedToOpen()) { error = "Cannot write " + file.getFullPathName(); return false; }
        std::unique_ptr<juce::AudioFormatWriter> w (flac.createWriterFor (out.get(), kBundledIrRate, 2, 24, {}, bestCompression));
        if (w == nullptr) { error = "Cannot create a FLAC writer for " + juce::String (d.file); return false; }
        out.release(); // the writer owns the stream
        const float* chans[2] = { l.data(), r.data() };
        if (! w->writeFromFloatArrays (chans, 2, (int) l.size())) { error = "Cannot write " + juce::String (d.file); return false; }
    }
    // (writers are destroyed above, at the end of each loop pass, which finishes the FLAC stream)
    const auto text = bundledIrProvenance (version.toStdString());
    if (! dir.getChildFile ("PROVENANCE.txt").replaceWithText (juce::String (text))) { error = "Cannot write PROVENANCE.txt"; return false; }
    return true;
}
}

#ifndef PTFX_RENDERIRS_NO_MAIN
int main (int argc, char** argv)
{
    if (argc < 2)
    {
        std::fprintf (stderr, "usage: RenderIRs <output folder>\n");
        return 2;
    }
    juce::String err;
    const bool ok = ptfx::tools::renderAll (juce::File::getCurrentWorkingDirectory().getChildFile (argv[1]), PTFX_VERSION, err);
    if (! ok) std::fprintf (stderr, "RenderIRs: %s\n", err.toRawUTF8());
    return ok ? 0 : 1;
}
#endif
