#include "IrLoader.h"
#include "DSP/BundledIrs.h"

namespace ptfx
{
namespace
{

/** A bundled IR from IrLibrary (the file in the bundle, or the same IR rendered in memory), resampled from 48 kHz to the session rate. */
irtools::Channels bundledIr (int index, double sr, IrLoader::Result& res)
{
    auto lib = IrLibrary::load (index);
    res.librarySource = lib.source;
    res.libraryMessage = lib.message;
    for (auto& c : lib.ir) c = irtools::resampleSinc (c, kBundledIrRate, sr);
    return std::move (lib.ir);
}

/** Cuts every channel to `maxLen` samples with a 10 ms raised-cosine fade. Returns true if it cut. */
bool capLength (irtools::Channels& ir, size_t maxLen, double sr)
{
    if (ir.empty() || ir[0].size() <= maxLen) return false;
    for (auto& c : ir) c.resize (maxLen);
    const size_t fade = std::min (maxLen / 2, (size_t) std::llround (0.010 * sr));
    for (auto& c : ir)
        for (size_t i = 0; i < fade; ++i) c[maxLen - 1 - i] *= (float) (0.5 - 0.5 * std::cos (3.14159265358979 * ((double) i + 0.5) / (double) fade));
    return true;
}

double limitSeconds (int channels) { return channels == 4 ? IrLoader::kMaxSecondsFourCh : IrLoader::kMaxSeconds; }

struct Raw
{
    irtools::Channels ir;
    juce::String error; // "" = ok
    bool missing = false;
};

/** Reads and resamples a user file (at most limit + 1 s of it is read). */
Raw readFile (const juce::File& f, double sr)
{
    Raw r;
    if (! f.existsAsFile()) { r.missing = true; r.error = "IR missing: " + f.getFileName(); return r; }
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (f));
    if (rd == nullptr || rd->lengthInSamples < 1 || rd->sampleRate < 1000.0) { r.error = "Cannot read " + f.getFileName(); return r; }
    const int ch = (int) rd->numChannels;
    if (ch != 1 && ch != 2 && ch != 4) { r.error = "Cannot use " + f.getFileName() + ": " + juce::String (ch) + " channels (1, 2 or 4 are supported)"; return r; }
    const juce::int64 want = std::min<juce::int64> (rd->lengthInSamples, (juce::int64) std::ceil ((limitSeconds (ch) + 1.0) * rd->sampleRate));
    juce::AudioBuffer<float> buf (ch, (int) want);
    if (! rd->read (&buf, 0, (int) want, 0, true, true)) { r.error = "Cannot read " + f.getFileName(); return r; }
    r.ir.resize ((size_t) ch);
    for (int c = 0; c < ch; ++c)
    {
        const float* p = buf.getReadPointer (c);
        std::vector<float> v (p, p + want);
        r.ir[(size_t) c] = irtools::resampleSinc (v, rd->sampleRate, sr);
        for (float& x : r.ir[(size_t) c]) if (! std::isfinite (x)) x = 0.0f;
    }
    return r;
}
}

const char* IrLoader::bundledName (int index) { return bundledIrDef (juce::jlimit (0, kBundledCount - 1, index)).name; }

IrLoader::Result IrLoader::load (const Request& rq)
{
    Result res;
    irtools::Channels ir;
    juce::String note;
    bool tooLong = false;
    if (rq.user)
    {
        const juce::File f (rq.path);
        res.fileName = f.getFileName();
        auto raw = readFile (f, rq.sr);
        if (raw.error.isEmpty()) ir = std::move (raw.ir);
        else
        {
            res.missing = raw.missing;
            res.fallback = true;
            note = raw.error + " (using " + bundledName (0) + ")";
            ir = bundledIr (0, rq.sr, res);
        }
    }
    else ir = bundledIr (rq.bundledIndex, rq.sr, res);

    const auto cap = [&]
    {
        const size_t limit = (size_t) std::llround (limitSeconds ((int) ir.size()) * rq.sr);
        if (capLength (ir, limit, rq.sr)) { res.cut = true; tooLong = true; return true; }
        return false;
    };
    cap();
    irtools::shapeIr (ir, rq.sr, rq.shape);
    if (cap()) irtools::normaliseEnergy (ir); // Size made it longer than the limit
    if (tooLong)
    {
        const juce::String lim = juce::String ((int) limitSeconds ((int) ir.size())) + " s";
        note = (note.isEmpty() ? juce::String() : note + "; ") + "IR is longer than " + lim + ": cut to " + lim;
    }
    res.message = note;
    res.channels = (int) ir.size();
    res.length = ir.empty() ? 0 : (int) ir[0].size();
    {
        auto m = ir;
        if (rq.shape.reverse) for (auto& c : m) std::reverse (c.begin(), c.end());
        res.rt60 = irtools::schroederRt60 (m, rq.sr);
    }
    if (! ir.empty())
    {
        std::vector<const float*> p;
        for (auto& c : ir) p.push_back (c.data());
        res.kernel = IrKernel::build (p.data(), (int) ir.size(), res.length, rq.B);
    }
    res.ir = std::move (ir);
    return res;
}

IrLoader::IrLoader() : juce::Thread ("ProTunez IR loader") {}

IrLoader::~IrLoader() { stopThread (10000); }

void IrLoader::request (const Request& rq)
{
    {
        const juce::ScopedLock sl (lock);
        pending = rq;
        working.store (true);
    }
    if (! isThreadRunning()) startThread();
    notify();
}

void IrLoader::run()
{
    while (! threadShouldExit())
    {
        std::optional<Request> rq;
        {
            const juce::ScopedLock sl (lock);
            rq = std::move (pending);
            pending.reset();
        }
        if (! rq)
        {
            working.store (false);
            wait (-1);
            continue;
        }
        auto r = std::make_unique<Result> (load (*rq));
        const juce::ScopedLock sl (lock);
        ready = std::move (r); // an older unclaimed result (never handed to the audio thread) dies here
        if (! pending) working.store (false);
    }
}

bool IrLoader::takeResult (Result& out)
{
    std::unique_ptr<Result> r;
    {
        const juce::ScopedLock sl (lock);
        r = std::move (ready);
    }
    if (r == nullptr) return false;
    out = std::move (*r);
    return true;
}

void IrLoader::releaseAll (Space& space)
{
    {
        const juce::ScopedLock sl (lock);
        pending.reset();
    }
    for (int i = 0; i < 10000 && working.load(); ++i) juce::Thread::sleep (1); // a build that has started finishes (a few hundred ms at most)
    {
        const juce::ScopedLock sl (lock);
        ready.reset();
        pending.reset();
    }
    space.setKernel (nullptr);                      // a kernel the audio thread has not taken yet
    while (space.takeRetired() != nullptr) {}       // retired pointers must not outlive the kernels they name
    owned.clear();
    lastResult = {};
}

bool IrLoader::pump (Space& space)
{
    bool got = false;
    Result r;
    if (takeResult (r))
    {
        got = true;
        if (r.kernel != nullptr)
        {
            const IrKernel* raw = r.kernel.get();
            owned.push_back (std::move (r.kernel));
            if (const IrKernel* replaced = space.setKernel (raw))
                owned.erase (std::remove_if (owned.begin(), owned.end(), [replaced] (const auto& k) { return k.get() == replaced; }), owned.end());
        }
        lastResult = std::move (r);
    }
    while (const IrKernel* k = space.takeRetired())
        owned.erase (std::remove_if (owned.begin(), owned.end(), [k] (const auto& u) { return u.get() == k; }), owned.end());
    return got;
}
}
