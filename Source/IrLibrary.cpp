#include "IrLibrary.h"
#include "DSP/BundledIrs.h"
#include <map>

namespace ptfx
{
namespace
{
juce::CriticalSection lock;
juce::File testFolder;
bool useTestFolder = false;
IrLibrary::Source last = IrLibrary::Source::none;
juce::String lastMsg;
juce::Thread::ThreadID lastThread {};
std::map<int, irtools::Channels> rendered; // in-memory renders (only ever filled when a file is missing), kept for the life of the process

const char* const kMissing = "IR rendered (bundle file missing)";

/** The file's IR, or an empty result if anything about it is wrong (missing, truncated, not 48 kHz stereo, wrong length). */
irtools::Channels readFile (const juce::File& f, int index)
{
    if (! f.existsAsFile()) return {};
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (f));
    const juce::int64 want = (juce::int64) std::llround (bundledIrSeconds (index) * kBundledIrRate);
    if (rd == nullptr || rd->numChannels != 2 || rd->sampleRate != kBundledIrRate || rd->lengthInSamples != want) return {};
    juce::AudioBuffer<float> buf (2, (int) want);
    if (! rd->read (&buf, 0, (int) want, 0, true, true)) return {};
    irtools::Channels ir (2);
    for (int c = 0; c < 2; ++c)
    {
        ir[(size_t) c].assign (buf.getReadPointer (c), buf.getReadPointer (c) + want);
        for (float v : ir[(size_t) c]) if (! std::isfinite (v)) return {};
    }
    // A cut-off stream decodes as silence at its end; a real file always has a (tiny) tail before its last, exactly zero, sample.
    const size_t n = (size_t) want, from = n - std::max<size_t> (2, n / 100);
    bool tail = false;
    for (size_t i = from; i + 1 < n; ++i) tail = tail || ir[0][i] != 0.0f || ir[1][i] != 0.0f;
    return tail ? ir : irtools::Channels {};
}
}

juce::File IrLibrary::folder()
{
    {
        const juce::ScopedLock sl (lock);
        if (useTestFolder) return testFolder;
    }
    // Contents/MacOS/<binary> (macOS) or Contents/<arch>/<binary> (Linux, Windows): Contents/Resources/IRs is next to that folder.
    return juce::File::getSpecialLocation (juce::File::currentExecutableFile).getParentDirectory().getParentDirectory().getChildFile ("Resources").getChildFile ("IRs");
}

void IrLibrary::setFolderForTests (const juce::File& f)
{
    const juce::ScopedLock sl (lock);
    testFolder = f;
    useTestFolder = f != juce::File();
}

IrLibrary::Loaded IrLibrary::load (int index)
{
    index = juce::jlimit (0, kBundledIrCount - 1, index);
    Loaded out;
    out.ir = readFile (folder().getChildFile (bundledIrDef (index).file), index);
    if (! out.ir.empty()) out.source = Source::file;
    else
    {
        out.source = Source::rendered;
        out.message = kMissing;
        const juce::ScopedLock sl (lock);
        auto it = rendered.find (index);
        if (it == rendered.end())
        {
            std::vector<float> l, r;
            renderBundledIr (index, kBundledIrRate, l, r);
            it = rendered.emplace (index, irtools::Channels { std::move (l), std::move (r) }).first;
        }
        out.ir = it->second;
    }
    const juce::ScopedLock sl (lock);
    last = out.source;
    lastMsg = out.message;
    lastThread = juce::Thread::getCurrentThreadId();
    return out;
}

IrLibrary::Source IrLibrary::lastSource() { const juce::ScopedLock sl (lock); return last; }
juce::String IrLibrary::lastMessage() { const juce::ScopedLock sl (lock); return lastMsg; }
juce::Thread::ThreadID IrLibrary::lastLoadThread() { const juce::ScopedLock sl (lock); return lastThread; }
}
