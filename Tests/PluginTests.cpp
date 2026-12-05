// Tests that need JUCE: presets, A/B, revert. Uses the real parameter layout.
#include "../Source/Params/Layout.h"
#include "../Source/DSP/BundledIrs.h"
#include "../Source/IrLibrary.h"
#include "../Source/IrLoader.h"
#include "../Source/PresetManager.h"
#include "../Source/UI/TuneGraphView.h"
#include "../tools/RenderIRs.h"
#include "Golden.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <functional>

using namespace ptfx;
using Catch::Approx;

namespace
{
struct HostlessProcessor : juce::AudioProcessor
{
    HostlessProcessor() : apvts (*this, nullptr, "ProTunezFXToys", params::createLayout()) {}
    const juce::String getName() const override { return "test"; }
    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    double getTailLengthSeconds() const override { return 0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}
    juce::AudioProcessorValueTreeState apvts;
};

struct Fixture
{
    juce::ScopedJuceInitialiser_GUI gui;
    HostlessProcessor proc;
    juce::TemporaryFile dir;
    EffectId active = EffectId::heat;
    PresetManager pm { proc.apvts, [this] { return active; }, dir.getFile() };

    float value (const char* id) { return proc.apvts.getParameter (id)->convertFrom0to1 (proc.apvts.getParameter (id)->getValue()); }
    void set (const char* id, float v) { auto* p = proc.apvts.getParameter (id); p->setValueNotifyingHost (p->convertTo0to1 (v)); }
};
} // namespace

TEST_CASE ("Presets: each built effect has the five factory folders with at least two presets each")
{
    Fixture f;
    for (auto e : { EffectId::heat, EffectId::echo, EffectId::plate, EffectId::morph, EffectId::tune, EffectId::freeze, EffectId::crystal, EffectId::space })
    {
        auto cats = f.pm.categories (e);
        for (auto* c : { "Church Vocal", "Podcast Voice", "Choir", "Music", "Creative" })
        {
            REQUIRE (cats.contains (c));
            REQUIRE (f.pm.presetsIn (e, c).size() >= 2);
        }
    }
}

TEST_CASE ("Presets: loading a factory preset changes only that effect's parameters")
{
    Fixture f;
    f.set ("echo_mix", 77.0f);
    const auto& first = factoryPresets (EffectId::heat).front();
    f.pm.load (EffectId::heat, first.category, first.name);
    REQUIRE (f.value ("echo_mix") == Approx (77.0f).margin (0.1));
    REQUIRE (f.pm.currentName() == juce::String (first.name));
}

TEST_CASE ("Presets: a saved user preset loads back the same values")
{
    Fixture f;
    f.set ("heat_mix", 42.0f);
    REQUIRE (f.pm.saveUser (EffectId::heat, "My Glow"));
    f.set ("heat_mix", 90.0f);
    REQUIRE (f.pm.presetsIn (EffectId::heat, "User").contains ("My Glow"));
    f.pm.load (EffectId::heat, "User", "My Glow");
    REQUIRE (f.value ("heat_mix") == Approx (42.0f).margin (0.01));
}

TEST_CASE ("Presets: revert goes back to the values from the last load")
{
    Fixture f;
    const auto& p = factoryPresets (EffectId::heat).front();
    f.pm.load (EffectId::heat, p.category, p.name);
    const float before = f.value ("heat_mix");
    f.set ("heat_mix", before > 50 ? 10.0f : 90.0f);
    f.pm.revert();
    REQUIRE (f.value ("heat_mix") == Approx (before).margin (0.01));
}

TEST_CASE ("Presets: A/B compare stores and recalls two settings")
{
    Fixture f;
    f.set ("heat_mix", 20.0f); f.pm.storeAB (0);
    f.set ("heat_mix", 80.0f); f.pm.storeAB (1);
    f.pm.recallAB (0);
    REQUIRE (f.value ("heat_mix") == Approx (20.0f).margin (0.01));
    f.pm.recallAB (1);
    REQUIRE (f.value ("heat_mix") == Approx (80.0f).margin (0.01));
}

TEST_CASE ("Presets: next wraps from the last preset to the first")
{
    Fixture f;
    f.active = EffectId::plate;
    const auto& all = factoryPresets (EffectId::plate);
    f.pm.load (EffectId::plate, all.back().category, all.back().name);
    f.pm.next();
    REQUIRE (f.pm.currentName() == juce::String (all.front().name));
    f.pm.previous();
    REQUIRE (f.pm.currentName() == juce::String (all.back().name));
}

// ---------------------------------------------------------------- whole-processor checks (review fixes)
#include "../Source/PluginProcessor.h"
#include "../Source/UI/Header.h"
#include "../Source/UI/Theme.h"

namespace
{
struct Proc
{
    juce::ScopedJuceInitialiser_GUI gui;
    ProTunezFXToysProcessor p;
    double spaceNow = 1000.0; // the fake message-thread clock of the Space tests (ms)
    explicit Proc (double sr = 48000.0) { p.setPlayConfigDetails (2, 2, sr, 512); p.prepareToPlay (sr, 512); }
    void set (const char* id, float v) { auto* q = p.apvts.getParameter (id); q->setValueNotifyingHost (q->convertTo0to1 (v)); }
    float get (const char* id) { auto* q = p.apvts.getParameter (id); return q->convertFrom0to1 (q->getValue()); }
    juce::AudioBuffer<float> run (juce::AudioBuffer<float> buf)
    {
        juce::MidiBuffer midi;
        for (int i = 0; i < buf.getNumSamples(); i += 512)
        {
            const int n = std::min (512, buf.getNumSamples() - i);
            juce::AudioBuffer<float> sub (buf.getArrayOfWritePointers(), 2, i, n);
            p.processBlock (sub, midi);
        }
        return buf;
    }
    /** Like run(), but `first` goes in with the first 512-sample block. */
    juce::AudioBuffer<float> runMidi (juce::AudioBuffer<float> buf, juce::MidiBuffer first)
    {
        juce::MidiBuffer empty;
        for (int i = 0; i < buf.getNumSamples(); i += 512)
        {
            const int n = std::min (512, buf.getNumSamples() - i);
            juce::AudioBuffer<float> sub (buf.getArrayOfWritePointers(), 2, i, n);
            juce::MidiBuffer& m = i == 0 ? first : empty;
            p.processBlock (sub, m);
        }
        return buf;
    }
    juce::AudioBuffer<float> silence (int n) { juce::AudioBuffer<float> b (2, n); b.clear(); return run (b); }
};

int impulseArrival (Proc& pr)
{
    juce::AudioBuffer<float> b (2, 8192);
    b.clear();
    b.setSample (0, 0, 1.0f); b.setSample (1, 0, 1.0f);
    auto out = pr.run (b);
    int best = -1; float bv = 0.0f;
    for (int i = 0; i < out.getNumSamples(); ++i) if (std::fabs (out.getSample (0, i)) > bv) { bv = std::fabs (out.getSample (0, i)); best = i; }
    return best;
}
} // namespace

TEST_CASE ("Review fix: reported latency never changes and every effect lines up with it")
{
    Proc pr;
    pr.set ("heat_mix", 0.0f); pr.set ("echo_mix", 0.0f); pr.set ("plate_mix", 0.0f); pr.set ("morph_mix", 0.0f);
    const int lat = pr.p.getLatencySamples();
    REQUIRE (lat == ProTunezFXToysProcessor::latencyFor (48000.0));
    REQUIRE (lat == 1088);
    for (int e : { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 }) // 4-9 are not built yet (padded pass-through)
    {
        pr.set ("effect", (float) e);
        pr.silence (48000);
        REQUIRE (pr.p.getLatencySamples() == lat);
        REQUIRE (impulseArrival (pr) == lat);
    }
}

TEST_CASE ("Latency follows the sample rate and stays put when switching effects")
{
    for (auto [sr, want] : { std::pair<double, int> { 44100.0, 1010 }, { 96000.0, 2176 } })
    {
        Proc pr (sr);
        pr.set ("heat_mix", 0.0f); pr.set ("echo_mix", 0.0f); pr.set ("plate_mix", 0.0f); pr.set ("morph_mix", 0.0f);
        REQUIRE (pr.p.getLatencySamples() == want);
        for (int e : { 0, 1, 2, 3 })
        {
            pr.set ("effect", (float) e);
            pr.silence ((int) sr);
            INFO ("sr " << sr << " effect " << e);
            REQUIRE (pr.p.getLatencySamples() == want);
            REQUIRE (impulseArrival (pr) == want);
        }
    }
}

TEST_CASE ("Review fix: Bypass fades to the dry sound, in time with the reported latency")
{
    Proc pr;
    pr.set ("effect", 1.0f);
    pr.set ("echo_mix", 100.0f);
    pr.set ("bypass", 1.0f);
    pr.silence (48000);
    REQUIRE (impulseArrival (pr) == pr.p.getLatencySamples());
}

TEST_CASE ("Review fix: each Undo steps back one change at a time")
{
    Proc pr;
    const float start = pr.get ("heat_mix");
    pr.p.checkpoint(); pr.set ("heat_mix", 20.0f);
    pr.p.checkpoint(); pr.set ("heat_mix", 80.0f);
    REQUIRE (pr.p.undoLast());
    REQUIRE (pr.get ("heat_mix") == Approx (20.0f).margin (0.01));
    REQUIRE (pr.p.undoLast());
    REQUIRE (pr.get ("heat_mix") == Approx (start).margin (0.01));
}

TEST_CASE ("Review fix: Echo presets and A/B keep the rhythm pattern")
{
    Proc pr;
    pr.set ("effect", 1.0f);
    ptfx::RhythmPattern pat; pat.count = 3;
    for (int i = 0; i < 3; ++i) pat.taps[(size_t) i] = { 0.5f * (float) (i + 1), 0.8f };
    pr.p.setEchoPattern (pat);
    juce::TemporaryFile dir;
    ptfx::PresetManager pm (pr.p.apvts, [] { return EffectId::echo; }, dir.getFile(),
                            [&pr] (EffectId) { return pr.p.apvts.state.getProperty ("echoPattern").toString(); },
                            [&pr] (EffectId, const juce::String& s) { pr.p.setEchoPatternString (s); });
    REQUIRE (pm.saveUser (EffectId::echo, "Taps"));
    pr.p.setEchoPattern ({});
    pm.load (EffectId::echo, "User", "Taps");
    REQUIRE (pr.p.getEchoPattern().count == 3);
    const auto& f = factoryPresets (EffectId::echo).front();
    pm.load (EffectId::echo, f.category, f.name);
    REQUIRE (pr.p.getEchoPattern().count == 0); // factory presets use Repeats + Grid
}

#include "../Source/Params/EchoParams.h"

TEST_CASE ("Echo: the chosen style picks its engine")
{
    Proc pr;
    pr.set ("echo_style", 11.0f);
    REQUIRE (ptfx::params::readEcho (pr.p.apvts).styleIndex == 11);
}

// ---------------------------------------------------------------- Voice Morph (v0.4)
#include "../Source/Params/MorphParams.h"
#include "../Source/DSP/Morph.h"

namespace
{
juce::AudioBuffer<float> sineBuffer (double sr, float hz, float amp, int n)
{
    juce::AudioBuffer<float> b (2, n);
    for (int i = 0; i < n; ++i)
    {
        const float v = amp * (float) std::sin (2.0 * juce::MathConstants<double>::pi * hz * (double) i / sr);
        b.setSample (0, i, v); b.setSample (1, i, v);
    }
    return b;
}

bool allFiniteBuf (const juce::AudioBuffer<float>& b)
{
    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int i = 0; i < b.getNumSamples(); ++i) if (! std::isfinite (b.getSample (c, i))) return false;
    return true;
}

float peakOf (const juce::AudioBuffer<float>& b)
{
    float pk = 0.0f;
    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int i = 0; i < b.getNumSamples(); ++i) pk = std::max (pk, std::fabs (b.getSample (c, i)));
    return pk;
}

/** Frequency from upward zero crossings between samples [from, to). */
double zeroCrossHz (const juce::AudioBuffer<float>& b, int from, int to, double sr)
{
    int crossings = 0, first = -1, last = -1;
    for (int i = from + 1; i < to; ++i)
        if (b.getSample (0, i - 1) < 0.0f && b.getSample (0, i) >= 0.0f)
        {
            if (first < 0) first = i;
            last = i; ++crossings;
        }
    return crossings < 2 ? 0.0 : (double) (crossings - 1) * sr / (double) (last - first);
}
} // namespace

TEST_CASE ("Voice Morph: parameters reach the engine")
{
    Proc pr;
    pr.set ("morph_pitch", 5.0f); pr.set ("morph_formant", -3.0f); pr.set ("morph_link", 1.0f);
    pr.set ("morph_mode", 2.0f); pr.set ("morph_key", 2.0f); pr.set ("morph_scale", 1.0f);
    pr.set ("morph_drive", 50.0f); pr.set ("morph_mix", 40.0f); pr.set ("morph_midi", 1.0f);
    const auto m = ptfx::params::readMorph (pr.p.apvts);
    REQUIRE (m.pitch == Approx (5.0f).margin (0.01));
    REQUIRE (m.formant == Approx (-3.0f).margin (0.01));
    REQUIRE (m.link);
    REQUIRE (m.mode == ptfx::Morph::Mode::robot);
    REQUIRE (m.key == 2);
    REQUIRE (m.scale == ptfx::Morph::Scale::major);
    REQUIRE (m.drive == Approx (0.5f).margin (0.001));
    REQUIRE (m.mix == Approx (0.4f).margin (0.001));
    REQUIRE (m.midi);
    REQUIRE (ptfx::isBuilt (EffectId::morph));
}

TEST_CASE ("Voice Morph: latency is 1088 at 48 kHz and the effect lines up with it")
{
    Proc pr;
    pr.set ("effect", 3.0f);
    for (int pass = 0; pass < 2; ++pass)
    {
        if (pass == 0) pr.set ("morph_mix", 0.0f); // Mix 0
        else pr.set ("morph_mix", 100.0f);          // all defaults = identity path
        pr.silence (48000);
        REQUIRE (pr.p.getLatencySamples() == 1088);
        REQUIRE (impulseArrival (pr) == pr.p.getLatencySamples());
    }
}

TEST_CASE ("Switching effects holds silence through the latency, then fades in without a click")
{
    Proc pr;
    pr.set ("effect", 0.0f);
    pr.set ("morph_mix", 100.0f);
    auto in = sineBuffer (48000.0, 220.0f, 0.3f, 96000);
    const int lat = pr.p.getLatencySamples();
    const int switchAt = 24000;
    juce::AudioBuffer<float> out (2, 96000);
    juce::MidiBuffer midi;
    for (int i = 0; i < 96000; i += 512)
    {
        const int n = std::min (512, 96000 - i);
        if (i <= switchAt && switchAt < i + 512) pr.set ("effect", 3.0f);
        juce::AudioBuffer<float> sub (in.getArrayOfWritePointers(), 2, i, n);
        pr.p.processBlock (sub, midi);
    }
    out = in;
    int swap = -1;
    for (int i = switchAt; i < 96000 && swap < 0; ++i) if (out.getSample (0, i) == 0.0f) swap = i;
    REQUIRE (swap > 0);
    for (int i = swap; i <= swap + lat; ++i) REQUIRE (std::fabs (out.getSample (0, i)) < 1e-4f);
    const auto src = sineBuffer (48000.0, 220.0f, 0.3f, 96000);
    float stepIn = 0.0f, stepOut = 0.0f;
    for (int i = 12001; i < 96000; ++i)
    {
        stepIn = std::max (stepIn, std::fabs (src.getSample (0, i) - src.getSample (0, i - 1)));
        stepOut = std::max (stepOut, std::fabs (out.getSample (0, i) - out.getSample (0, i - 1)));
    }
    INFO ("swap " << swap << " step in " << stepIn << " out " << stepOut);
    REQUIRE (stepOut < 2.0f * stepIn + 0.01f);
}

TEST_CASE ("Voice Morph: a MIDI note from the host sets the Robot pitch")
{
    for (int midiOn = 1; midiOn >= 0; --midiOn)
    {
        Proc pr;
        pr.set ("effect", 3.0f);
        pr.set ("morph_mode", 2.0f); pr.set ("morph_link", 1.0f); pr.set ("morph_midi", (float) midiOn);
        pr.silence (24000);
        juce::MidiBuffer first;
        first.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
        auto out = pr.runMidi (sineBuffer (48000.0, 330.0f, 0.3f, 96000), first);
        const double hz = zeroCrossHz (out, 48000, 96000, 48000.0);
        REQUIRE (hz == Approx (midiOn ? 261.63 : 523.25).epsilon (0.01));
    }
}

TEST_CASE ("Voice Morph: two MIDI notes from the host play a two-note harmony")
{
    Proc pr;
    pr.set ("effect", 3.0f);
    pr.set ("morph_mode", 0.0f); pr.set ("morph_link", 1.0f); pr.set ("morph_midi", 1.0f);
    pr.silence (24000);
    juce::MidiBuffer first;
    first.addEvent (juce::MidiMessage::noteOn (1, 64, (juce::uint8) 100), 0);
    first.addEvent (juce::MidiMessage::noteOn (1, 67, (juce::uint8) 100), 0);
    auto out = pr.runMidi (sineBuffer (48000.0, 220.0f, 0.3f, 96000), first);
    // Hann-windowed DFT over [1 s, 2 s), 0.25 Hz steps, 150..500 Hz: the two strongest local maxima
    const int from = 48000, n = 48000;
    std::vector<std::pair<double, double>> mag;
    for (double hz = 150.0; hz <= 500.0; hz += 0.25)
    {
        const double ph = 6.283185307179586 * hz / 48000.0, c = std::cos (ph), s = std::sin (ph);
        double re = 0.0, im = 0.0, cr = 1.0, ci = 0.0;
        for (int i = 0; i < n; ++i)
        {
            const double w = (0.5 - 0.5 * std::cos (6.283185307179586 * i / n)) * out.getSample (0, from + i);
            re += w * cr; im -= w * ci;
            const double nr = cr * c - ci * s; ci = cr * s + ci * c; cr = nr;
        }
        mag.push_back ({ hz, std::sqrt (re * re + im * im) });
    }
    std::vector<std::pair<double, double>> pk;
    for (size_t k = 1; k + 1 < mag.size(); ++k)
        if (mag[k].second > mag[k - 1].second && mag[k].second >= mag[k + 1].second) pk.push_back ({ mag[k].second, mag[k].first });
    std::sort (pk.rbegin(), pk.rend());
    REQUIRE (pk.size() >= 2);
    const double lo = std::min (pk[0].second, pk[1].second), hi = std::max (pk[0].second, pk[1].second);
    INFO ("peaks " << pk[0].second << " and " << pk[1].second);
    REQUIRE (lo == Approx (220.0 * std::pow (2.0, 4.0 / 12.0)).epsilon (0.01));
    REQUIRE (hi == Approx (220.0 * std::pow (2.0, 7.0 / 12.0)).epsilon (0.01));
}

TEST_CASE ("Voice Morph: every factory preset loads and plays finite")
{
    Proc pr;
    pr.set ("effect", 3.0f);
    REQUIRE (factoryPresets (EffectId::morph).size() == 10);
    for (const auto& fp : factoryPresets (EffectId::morph))
    {
        pr.p.presets.load (EffectId::morph, fp.category, fp.name);
        auto out = pr.run (sineBuffer (48000.0, 220.0f, 0.3f, 48000));
        INFO (fp.name);
        REQUIRE (allFiniteBuf (out));
        REQUIRE (peakOf (out) < 4.0f);
    }
}

// ---------------------------------------------------------------- v0.6 Task 1: golden generation (hidden)
// `PluginTests "[.golden-dump]"` writes the numbers that Tests/Golden.h holds, into $PTFX_GOLDEN_OUT.
// Golden.h is generated from this dump by tools/gen-golden.py; run it only on an unedited engine.
#include <fstream>

namespace
{
constexpr int kGoldenFrames = 30; // 1.5 s in 50 ms frames

juce::AudioBuffer<float> goldenSignal()
{
    // Vowel at 150 Hz (formant humps at 700 and 1200 Hz, peak 0.3) plus a 20 ms noise burst at 0.5 s.
    const double sr = 48000.0, twoPi = 6.283185307179586;
    const int n = (int) (1.5 * sr);
    std::vector<double> a;
    for (int k = 1; (double) k * 150.0 < 6000.0; ++k)
    {
        const double hz = (double) k * 150.0, e1 = (hz - 700.0) / 150.0, e2 = (hz - 1200.0) / 200.0;
        a.push_back (std::exp (-e1 * e1) + 0.6 * std::exp (-e2 * e2) + 0.05);
    }
    std::vector<double> y ((size_t) n);
    double pk = 0.0;
    for (int i = 0; i < n; ++i)
    {
        double s = 0.0;
        for (size_t k = 0; k < a.size(); ++k) s += a[k] * std::sin (twoPi * (double) (k + 1) * 150.0 * i / sr);
        y[(size_t) i] = s;
        pk = std::max (pk, std::fabs (s));
    }
    juce::AudioBuffer<float> b (2, n);
    std::uint32_t rng = 12345u;
    for (int i = 0; i < n; ++i)
    {
        float v = (float) (0.3 * y[(size_t) i] / pk);
        if (i >= (int) (0.5 * sr) && i < (int) (0.5 * sr) + (int) (0.02 * sr))
        {
            rng = rng * 1664525u + 1013904223u;
            v += 0.2f * ((float) (rng >> 8) / 8388608.0f - 1.0f);
        }
        b.setSample (0, i, v); b.setSample (1, i, v);
    }
    return b;
}

/** Fills `frames` (L then R, kGoldenFrames each) with the RMS of each 50 ms frame, returns the peak of both channels. */
float goldenSummary (const juce::AudioBuffer<float>& out, float* frames)
{
    float pk = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int f = 0; f < kGoldenFrames; ++f)
        {
            double acc = 0.0;
            for (int i = f * 2400; i < (f + 1) * 2400; ++i) acc += (double) out.getSample (ch, i) * out.getSample (ch, i);
            frames[ch * kGoldenFrames + f] = (float) std::sqrt (acc / 2400.0);
        }
    for (int ch = 0; ch < 2; ++ch) pk = std::max (pk, out.getMagnitude (ch, 0, out.getNumSamples()));
    return pk;
}

float goldenFramesFor (EffectId e, const juce::String& category, const juce::String& name, float* frames)
{
    Proc pr;
    pr.set ("effect", (float) (int) e);
    pr.p.prepareToPlay (48000.0, 512); // the menu choice is the running effect from the start
    pr.p.presets.load (e, category, name);
    return goldenSummary (pr.run (goldenSignal()), frames);
}
} // namespace

TEST_CASE ("Golden dump: writes the v0.5 reference numbers (run only on purpose)", "[.golden-dump]")
{
    const char* dirEnv = std::getenv ("PTFX_GOLDEN_OUT");
    REQUIRE (dirEnv != nullptr);
    const juce::File dir (dirEnv);
    dir.createDirectory();

    Proc pr;
    {
        std::ofstream o (dir.getChildFile ("params.txt").getFullPathName().toStdString());
        for (auto* p : pr.p.getParameters())
            if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (p))
            {
                const auto r = rp->getNormalisableRange();
                juce::String items;
                if (auto* c = dynamic_cast<juce::AudioParameterChoice*> (rp)) items = c->choices.joinIntoString ("|");
                o << rp->paramID << "\t" << juce::String (r.start, 9) << "\t" << juce::String (r.end, 9) << "\t" << juce::String (r.interval, 9) << "\t"
                  << juce::String (r.skew, 9) << "\t" << juce::String (rp->convertFrom0to1 (rp->getDefaultValue()), 9) << "\t" << items << "\n";
            }
    }
    {
        std::ofstream o (dir.getChildFile ("presets.txt").getFullPathName().toStdString());
        for (auto e : { EffectId::heat, EffectId::echo, EffectId::plate, EffectId::morph })
            for (auto& fp : factoryPresets (e))
            {
                float frames[2 * kGoldenFrames];
                const float pk = goldenFramesFor (e, fp.category, fp.name, frames);
                o << (int) e << "\t" << fp.category << "\t" << fp.name << "\t" << juce::String (pk, 9);
                for (float v : frames) o << "\t" << juce::String (v, 9);
                o << "\n";
            }
    }
    for (int i = 0; i < 8; ++i)
    {
        Proc one;
        one.set ("effect", (float) i);
        juce::MemoryBlock mb;
        one.p.getStateInformation (mb);
        auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
        REQUIRE (xml != nullptr);
        dir.getChildFile ("session" + juce::String (i) + ".xml").replaceWithText (xml->toString (juce::XmlElement::TextFormat().singleLine().withoutHeader()));
    }
}

// ---------------------------------------------------------------- v0.6 Task 1: guards and transport
TEST_CASE ("Parameters: every v0.5 ID keeps its range, default and choice list")
{
    Proc pr;
    int checked = 0;
    for (auto& g : golden::kParams)
    {
        INFO ("parameter " << g.id);
        auto* rp = dynamic_cast<juce::RangedAudioParameter*> (pr.p.apvts.getParameter (g.id));
        REQUIRE (rp != nullptr);
        const auto r = rp->getNormalisableRange();
        REQUIRE (r.start == Approx (g.start).margin (1e-6));
        REQUIRE (r.interval == Approx (g.interval).margin (1e-6));
        REQUIRE (r.skew == Approx (g.skew).margin (1e-6));
        REQUIRE (rp->convertFrom0to1 (rp->getDefaultValue()) == Approx (g.def).margin (1e-5));
        juce::String items;
        if (auto* c = dynamic_cast<juce::AudioParameterChoice*> (rp)) items = c->choices.joinIntoString ("|");
        if (juce::String (g.id) == "effect")
        {
            // The one written exception (Task 2 appends Tune and Freeze): the v0.5 items stay first and the count follows kNumEffects.
            auto* c = dynamic_cast<juce::AudioParameterChoice*> (rp);
            REQUIRE (c != nullptr);
            REQUIRE (c->choices.size() == kNumEffects);
            REQUIRE (r.end == Approx ((float) (kNumEffects - 1)).margin (1e-6));
            REQUIRE (juce::String (g.items).startsWith ("Heat|Echo|Plate|Voice Morph|Wider|Filter|Crystal Echo|Space"));
            REQUIRE (items.startsWith (g.items));
            REQUIRE (g.def == 0.0f);
        }
        else
        {
            REQUIRE (r.end == Approx (g.end).margin (1e-6));
            REQUIRE (items == juce::String (g.items));
        }
        ++checked;
    }
    REQUIRE (checked == 98);
    // Task 7 appends the 47 tune_ IDs after Voice Morph; nothing else crept in and the 98 keep their host positions.
    // Task 12 appends the 7 echo_x_ IDs after the tune_ ones (a separate function in the Layout, so no host index moves).
    // Task 15 appends the 17 freeze_ IDs after the echo_x_ ones (addFreezeParams runs after addEchoEngineParams, not right after addTuneParams: see the ledger).
    // Task 17 appends the 28 crystal_ IDs after the freeze_ ones.
    // Task 21 appends the 17 space_ IDs after the crystal_ ones (addSpaceParams runs after addCrystalParams).
    REQUIRE (pr.p.getParameters().size() == checked + 47 + 7 + 17 + 28 + 17);
    int pos = 0;
    for (auto& g : golden::kParams)
        REQUIRE (juce::String (g.id) == dynamic_cast<juce::RangedAudioParameter*> (pr.p.getParameters()[pos++])->getParameterID());
    for (int i = checked; i < checked + 47; ++i)
        REQUIRE (dynamic_cast<juce::RangedAudioParameter*> (pr.p.getParameters()[i])->getParameterID().startsWith ("tune_"));
    for (int i = checked + 47; i < checked + 47 + 7; ++i)
        REQUIRE (dynamic_cast<juce::RangedAudioParameter*> (pr.p.getParameters()[i])->getParameterID().startsWith ("echo_x_"));
    for (int i = checked + 47 + 7; i < checked + 47 + 7 + 17; ++i)
        REQUIRE (dynamic_cast<juce::RangedAudioParameter*> (pr.p.getParameters()[i])->getParameterID().startsWith ("freeze_"));
    for (int i = checked + 47 + 7 + 17; i < checked + 47 + 7 + 17 + 28; ++i)
        REQUIRE (dynamic_cast<juce::RangedAudioParameter*> (pr.p.getParameters()[i])->getParameterID().startsWith ("crystal_"));
    for (int i = checked + 47 + 7 + 17 + 28; i < checked + 47 + 7 + 17 + 28 + 17; ++i)
        REQUIRE (dynamic_cast<juce::RangedAudioParameter*> (pr.p.getParameters()[i])->getParameterID().startsWith ("space_"));
}

#if JUCE_LINUX
TEST_CASE ("Presets: every v0.5 factory preset sounds as it did")
{
    int count[4] = {};
    for (auto& g : golden::kPresets)
    {
        INFO ("effect " << g.effect << " " << g.category << " / " << g.name);
        float frames[2 * golden::kFrames];
        const float pk = goldenFramesFor ((EffectId) g.effect, g.category, g.name, frames);
        REQUIRE (std::fabs (pk - g.peak) < 1e-5f);
        for (int i = 0; i < 2 * golden::kFrames; ++i)
        {
            INFO ("frame " << i);
            REQUIRE (std::fabs (frames[i] - g.rms[i]) < 1e-5f);
        }
        ++count[g.effect];
    }
    for (auto e : { EffectId::heat, EffectId::echo, EffectId::plate, EffectId::morph })
        // none removed; Task 12 appends six new Echo presets after the ten v0.5 ones (new presets only)
        REQUIRE ((int) factoryPresets (e).size() == count[(int) e] + (e == EffectId::echo ? 6 : 0));
}
#endif

TEST_CASE ("Sessions: a v0.5 session with each effect index 0-7 restores the same effect")
{
    const char* names[8] = { "Heat", "Echo", "Plate", "Voice Morph", "Wider", "Filter", "Crystal Echo", "Space" };
    for (int i = 0; i < 8; ++i)
    {
        INFO ("effect index " << i);
        auto xml = juce::XmlDocument::parse (golden::kSessions[i]);
        REQUIRE (xml != nullptr);
        juce::MemoryBlock blob;
        juce::AudioProcessor::copyXmlToBinary (*xml, blob);
        Proc pr;
        pr.p.setStateInformation (blob.getData(), (int) blob.getSize());
        REQUIRE ((int) pr.p.getActiveEffect() == i);
        REQUIRE (juce::String (effectName (pr.p.getActiveEffect())) == names[i]);
    }
}

TEST_CASE ("EffectId: values 0-7 are frozen")
{
    static_assert ((int) EffectId::heat == 0 && (int) EffectId::echo == 1 && (int) EffectId::plate == 2 && (int) EffectId::morph == 3
                       && (int) EffectId::wider == 4 && (int) EffectId::filter == 5 && (int) EffectId::crystal == 6 && (int) EffectId::space == 7,
                   "saved sessions store these indices: never reorder, only append");
    CHECK ((int) EffectId::heat == 0);   CHECK ((int) EffectId::echo == 1);   CHECK ((int) EffectId::plate == 2);  CHECK ((int) EffectId::morph == 3);
    CHECK ((int) EffectId::wider == 4);  CHECK ((int) EffectId::filter == 5); CHECK ((int) EffectId::crystal == 6); CHECK ((int) EffectId::space == 7);
    const char* names[8] = { "Heat", "Echo", "Plate", "Voice Morph", "Wider", "Filter", "Crystal Echo", "Space" };
    const char* likes[8] = { "Decapitator", "EchoBoy", "SuperPlate", "Little AlterBoy", "MicroShift", "FilterFreak", "Crystallizer", "SpaceBlender" };
    const char* prefixes[8] = { "heat_", "echo_", "plate_", "morph_", "wider_", "filter_", "crystal_", "space_" };
    for (int i = 0; i < 8; ++i)
    {
        CHECK (juce::String (effectName ((EffectId) i)) == names[i]);
        CHECK (juce::String (effectLike ((EffectId) i)) == likes[i]);
        CHECK (juce::String (effectPrefix ((EffectId) i)) == prefixes[i]);
    }
}

namespace
{
struct FakePlayHead : juce::AudioPlayHead
{
    juce::Optional<PositionInfo> pos;
    juce::Optional<PositionInfo> getPosition() const override { return pos; }
};

struct ProbeEffect : Effect
{
    Transport last;
    int calls = 0;
    void prepare (double, int) override {}
    void reset() override {}
    void process (float*, float*, int) override {}
    void setTransport (const Transport& t) override { last = t; ++calls; }
};
} // namespace

TEST_CASE ("Transport: the processor hands host bpm, ppq, sample time and play state to the running effect")
{
    Proc pr;
    ProbeEffect probe;
    FakePlayHead head;
    pr.p.setProbe (&probe);
    pr.p.prepareToPlay (48000.0, 512);
    pr.p.setPlayHead (&head);

    juce::AudioPlayHead::PositionInfo info;
    info.setBpm (93.5); info.setPpqPosition (17.25); info.setTimeInSamples (123456789012LL); info.setIsPlaying (true);
    head.pos = info;
    pr.silence (512);
    REQUIRE (probe.calls >= 1);
    CHECK (probe.last.bpm == Approx (93.5));
    CHECK (probe.last.ppq == Approx (17.25));
    CHECK (probe.last.timeInSamples == 123456789012LL);
    CHECK (probe.last.playing);

    info.setIsPlaying (false); info.setBpm (140.0);
    head.pos = info;
    pr.silence (512);
    CHECK_FALSE (probe.last.playing);
    CHECK (probe.last.bpm == Approx (140.0));

    head.pos = juce::nullopt; // no position from the host: documented defaults
    pr.silence (512);
    CHECK (probe.last.bpm == Approx (120.0));
    CHECK (probe.last.ppq == 0.0);
    CHECK (probe.last.timeInSamples == 0);
    CHECK_FALSE (probe.last.playing);
    pr.p.setPlayHead (nullptr);
}

// ---------------------------------------------------------------- v0.6 Task 2: Tune and Freeze appended
TEST_CASE ("Effect menu: 10 entries, v0.5 entries 0-7 unchanged, Tune and Freeze appended")
{
    REQUIRE (kNumEffects == 10);
    REQUIRE ((int) EffectId::tune == 8);
    REQUIRE ((int) EffectId::freeze == 9);
    const char* names[10] = { "Heat", "Echo", "Plate", "Voice Morph", "Wider", "Filter", "Crystal Echo", "Space", "Tune", "Freeze" };
    for (int i = 0; i < 10; ++i)
        REQUIRE (juce::String (effectName ((EffectId) i)) == names[i]);
    Proc pr;
    auto* c = dynamic_cast<juce::AudioParameterChoice*> (pr.p.apvts.getParameter ("effect"));
    REQUIRE (c != nullptr);
    REQUIRE (c->choices.size() == 10);
    for (int i = 0; i < 10; ++i)
        REQUIRE (c->choices[i] == names[i]);
    REQUIRE (c->getIndex() == 0);
    REQUIRE (dynamic_cast<juce::RangedAudioParameter*> (c)->convertFrom0to1 (dynamic_cast<juce::RangedAudioParameter*> (c)->getDefaultValue()) == Approx (0.0f));
}

TEST_CASE ("Effect menu: every table has a real entry for every effect")
{
    for (int i = 0; i < kNumEffects; ++i)
    {
        INFO ("effect " << i);
        REQUIRE (effectName ((EffectId) i) != nullptr);
        REQUIRE (effectLike ((EffectId) i) != nullptr);
        REQUIRE (effectPrefix ((EffectId) i) != nullptr);
        REQUIRE (juce::String (effectName ((EffectId) i)).isNotEmpty());
        REQUIRE (juce::String (effectLike ((EffectId) i)).isNotEmpty());
        REQUIRE (juce::String (effectPrefix ((EffectId) i)).endsWithChar ('_'));
        for (int j = 0; j < kNumEffects; ++j)
            if (i != j) REQUIRE (! juce::String (effectPrefix ((EffectId) i)).startsWith (effectPrefix ((EffectId) j)));
        for (int j = i + 1; j < kNumEffects; ++j)
            REQUIRE (ui::accent ((EffectId) i).getARGB() != ui::accent ((EffectId) j).getARGB());
    }
}

TEST_CASE ("Effect menu: Wider and Filter stay coming soon and keep their names")
{
    REQUIRE (! isBuilt (EffectId::wider));
    REQUIRE (! isBuilt (EffectId::filter));
    REQUIRE (isBuilt (EffectId::tune));     // built in v0.6 Task 7
    REQUIRE (isBuilt (EffectId::freeze));   // built in v0.6 Task 15
    REQUIRE (isBuilt (EffectId::crystal));  // built in v0.6 Task 17
    REQUIRE (isBuilt (EffectId::space));    // built in v0.6 Task 21
    REQUIRE (juce::String (effectName (EffectId::wider)) == "Wider");
    REQUIRE (juce::String (effectName (EffectId::filter)) == "Filter");

    Proc pr;
    ui::Header h (pr.p);
    juce::ComboBox* box = nullptr;
    for (auto* ch : h.getChildren())
        if (auto* cb = dynamic_cast<juce::ComboBox*> (ch)) box = cb;
    REQUIRE (box != nullptr);
    REQUIRE (box->getNumItems() == 10);
    for (int id = 1; id <= 10; ++id)
    {
        INFO ("menu item " << id);
        const bool soon = id == 5 || id == 6; // Wider, Filter (items 7 = Crystal Echo, 8 = Space, 9 = Tune and 10 = Freeze are built)
        REQUIRE (box->isItemEnabled (id) == ! soon);
    }
}

TEST_CASE ("Sessions: selecting Tune or Freeze saves and restores index 8 or 9")
{
    for (int idx : { 8, 9 })
    {
        INFO ("effect index " << idx);
        Proc a;
        a.set ("effect", (float) idx);
        REQUIRE ((int) a.p.getActiveEffect() == idx);
        juce::MemoryBlock blob;
        a.p.getStateInformation (blob);
        Proc b;
        b.p.setStateInformation (blob.getData(), (int) blob.getSize());
        REQUIRE ((int) b.p.getActiveEffect() == idx);
        REQUIRE (juce::String (effectName (b.p.getActiveEffect())) == (idx == 8 ? "Tune" : "Freeze"));
    }
}

// ---------------------------------------------------------------- v0.6 Task 7: Tune in the plug-in
#include "../Source/Params/TuneParams.h"
#include "TestSignals.h"

TEST_CASE ("Tune: parameters reach the engine")
{
    Proc pr;
    for (const char* id : { "tune_correct", "tune_mode", "tune_key", "tune_scale", "tune_n0", "tune_n11", "tune_speed", "tune_natural", "tune_tol", "tune_throat",
                            "tune_midi", "tune_lead", "tune_hsource", "tune_h1_on", "tune_h4_on", "tune_h1_int", "tune_h4_int", "tune_h1_level", "tune_h4_level",
                            "tune_h1_pan", "tune_h4_pan", "tune_h1_throat", "tune_h4_throat", "tune_hvary", "tune_croot", "tune_cqual", "tune_mix" })
        REQUIRE (pr.p.apvts.getParameter (id) != nullptr);
    pr.set ("tune_correct", 0.0f); pr.set ("tune_mode", 1.0f); pr.set ("tune_key", 2.0f); pr.set ("tune_scale", 8.0f);
    for (int i = 0; i < 12; ++i) pr.set (("tune_n" + std::to_string (i)).c_str(), (i == 0 || i == 4 || i == 7) ? 1.0f : 0.0f);
    pr.set ("tune_speed", 120.0f); pr.set ("tune_natural", 70.0f); pr.set ("tune_tol", 12.0f); pr.set ("tune_throat", 115.0f);
    pr.set ("tune_midi", 1.0f); pr.set ("tune_lead", -9.0f); pr.set ("tune_hsource", 1.0f);
    const float ints[4] = { 5, -7, 3, 24 }, lv[4] = { -3, -12, -20, 0 }, pan[4] = { -100, 25, 60, -5 }, th[4] = { 80, 90, 110, 125 };
    for (int k = 0; k < 4; ++k)
    {
        const auto n = "tune_h" + std::to_string (k + 1) + "_";
        pr.set ((n + "on").c_str(), k % 2 == 0 ? 1.0f : 0.0f); pr.set ((n + "int").c_str(), ints[k]); pr.set ((n + "level").c_str(), lv[k]);
        pr.set ((n + "pan").c_str(), pan[k]); pr.set ((n + "throat").c_str(), th[k]);
    }
    pr.set ("tune_hvary", 65.0f); pr.set ("tune_croot", 9.0f); pr.set ("tune_cqual", 4.0f); pr.set ("tune_mix", 35.0f);
    const auto t = ptfx::params::readTune (pr.p.apvts);
    REQUIRE (! t.correct);
    REQUIRE (t.mode == 1);
    REQUIRE (t.key == 2);
    REQUIRE (t.scale == ptfx::Tune::Scale::custom);
    REQUIRE (t.customMask == ((1u << 0) | (1u << 4) | (1u << 7)));
    REQUIRE (t.speedMs == Approx (120.0f).margin (0.5));
    REQUIRE (t.natural == Approx (0.7f).margin (0.002));
    REQUIRE (t.tolCents == Approx (12.0f).margin (0.5));
    REQUIRE (t.throat == Approx (1.15f).margin (0.003));
    REQUIRE (t.midiTarget);
    REQUIRE (t.leadDb == Approx (-9.0f).margin (0.01));
    REQUIRE (t.hSource == 1);
    for (int k = 0; k < 4; ++k)
    {
        REQUIRE (t.h[k].on == (k % 2 == 0));
        REQUIRE (t.h[k].interval == (int) ints[k]);
        REQUIRE (t.h[k].levelDb == Approx (lv[k]).margin (0.01));
        REQUIRE (t.h[k].pan == Approx (pan[k] * 0.01f).margin (0.002));
        REQUIRE (t.h[k].throat == Approx (th[k] * 0.01f).margin (0.003));
    }
    REQUIRE (t.vary == Approx (0.65f).margin (0.002));
    REQUIRE (t.chordRoot == 9);
    REQUIRE (t.chordQuality == 4);
    REQUIRE (t.mix == Approx (0.35f).margin (0.002));
    pr.set ("tune_lead", -60.0f);
    REQUIRE (ptfx::params::readTune (pr.p.apvts).leadDb <= -100.0f); // -60 = off
    REQUIRE (ptfx::isBuilt (EffectId::tune));
    ui::Header h (pr.p);
    juce::ComboBox* box = nullptr;
    for (auto* ch : h.getChildren())
        if (auto* cb = dynamic_cast<juce::ComboBox*> (ch)) box = cb;
    REQUIRE (box != nullptr);
    REQUIRE (box->isItemEnabled (9));
}

TEST_CASE ("Tune: latency is 1088 at 48 kHz and lines up with the shared latency")
{
    Proc pr;
    pr.set ("effect", 8.0f);
    for (int pass = 0; pass < 2; ++pass)
    {
        pr.set ("tune_mix", pass == 0 ? 0.0f : 100.0f); // Mix 0, then the defaults
        pr.silence (48000);
        REQUIRE (pr.p.getLatencySamples() == 1088);
        REQUIRE (impulseArrival (pr) == pr.p.getLatencySamples());
    }
}

TEST_CASE ("Tune: MIDI from the host reaches Tune and Voice Morph together")
{
    Proc pr;
    pr.set ("effect", 8.0f);
    pr.set ("tune_hsource", 2.0f); // Notes
    pr.set ("tune_h1_on", 1.0f); pr.set ("tune_h2_on", 1.0f);
    pr.silence (24000);
    juce::MidiBuffer first;
    first.addEvent (juce::MidiMessage::noteOn (1, 64, (juce::uint8) 100), 0);
    first.addEvent (juce::MidiMessage::noteOn (1, 67, (juce::uint8) 100), 0);
    const auto s = ptfx::test::vowel (96000, 293.66f, 48000.0);
    juce::AudioBuffer<float> in (2, 96000);
    for (int i = 0; i < 96000; ++i) { in.setSample (0, i, s.l[(size_t) i]); in.setSample (1, i, s.l[(size_t) i]); }
    auto out = pr.runMidi (in, first);
    std::vector<float> mono ((size_t) out.getNumSamples());
    for (size_t i = 0; i < mono.size(); ++i) mono[i] = out.getSample (0, (int) i) + out.getSample (1, (int) i);
    const auto pk = ptfx::test::spectralPeaks (mono, 48000, 96000, 48000.0, 320.0f, 470.0f);
    std::vector<float> hz;
    for (const auto& q : pk)
    {
        bool dup = false;
        for (float h : hz) dup = dup || std::fabs (h - q.hz) < 15.0f;
        if (! dup) hz.push_back (q.hz);
        if (hz.size() == 2) break;
    }
    std::sort (hz.begin(), hz.end());
    REQUIRE (hz.size() == 2);
    REQUIRE (hz[0] == Approx (329.63).epsilon (0.01));
    REQUIRE (hz[1] == Approx (392.00).epsilon (0.01));
    const auto n = pr.p.getMorphNotes();
    REQUIRE (n[0] == 64);
    REQUIRE (n[1] == 67);
    REQUIRE (n[2] == -1);
}

TEST_CASE ("Tune: every factory preset loads and plays finite")
{
    Proc pr;
    pr.set ("effect", 8.0f);
    REQUIRE (factoryPresets (EffectId::tune).size() == 10);
    for (const auto& fp : factoryPresets (EffectId::tune))
    {
        pr.p.presets.load (EffectId::tune, fp.category, fp.name);
        auto out = pr.run (sineBuffer (48000.0, 220.0f, 0.3f, 48000));
        INFO (fp.name);
        REQUIRE (allFiniteBuf (out));
        REQUIRE (peakOf (out) < 4.0f);
    }
}

// ---------------------------------------------------------------- v0.6 Task 8: Tune Graph capture and state
#include "../Source/DSP/TuneGraph.h"
#include <cstdlib>
#include <new>

namespace
{
std::atomic<bool> gCountAllocs { false };
std::atomic<long> gAllocs { 0 };
thread_local bool tlCountMe = false;   // with gOnlyMarked set, only threads that set this are counted (the audio thread of a test; the loader thread is not)
std::atomic<bool> gOnlyMarked { false };
thread_local bool tlNoCount = false; // a helper thread (the "message thread" of a test) is not the audio thread: its allocations are not counted
} // namespace

// Test-only allocation counter (Task 8 test 6 uses it for the capture path; Task 9 reuses it).
void* operator new (std::size_t n)
{
    if (gCountAllocs.load (std::memory_order_relaxed) && ! tlNoCount && (tlCountMe || ! gOnlyMarked.load (std::memory_order_relaxed))) gAllocs.fetch_add (1, std::memory_order_relaxed);
    if (void* p = std::malloc (n != 0 ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }

namespace
{
std::vector<ptfx::GraphNote> demoNotes (int n)
{
    std::vector<ptfx::GraphNote> v;
    for (int i = 0; i < n; ++i)
        v.push_back ({ 1000000 + 48000LL * i, 1000000 + 48000LL * i + 30000, 60.0f + 0.01f * (float) i, 61.0f + 0.37f * (float) (i % 7), 5.0f + (float) i, 0.1f * (float) (i % 10) });
    return v;
}
} // namespace

TEST_CASE ("Tune graph state survives saving and reloading the session")
{
    const auto notes = demoNotes (12);
    juce::MemoryBlock blob;
    {
        Proc a;
        a.p.setGraphNotes (notes);
        REQUIRE (a.p.getGraphNotes().size() == 12);
        a.p.getStateInformation (blob);
    }
    {
        Proc b; // prepared at the same rate
        REQUIRE (b.p.getGraphNotes().empty());
        b.p.setStateInformation (blob.getData(), (int) blob.getSize());
        const auto got = b.p.getGraphNotes();
        REQUIRE (got.size() == notes.size());
        for (size_t i = 0; i < notes.size(); ++i)
        {
            REQUIRE (got[i].start == notes[i].start);
            REQUIRE (got[i].end == notes[i].end);
            REQUIRE (got[i].detectedMidi == notes[i].detectedMidi);
            REQUIRE (got[i].targetMidi == notes[i].targetMidi);
            REQUIRE (got[i].speedMs == notes[i].speedMs);
            REQUIRE (got[i].keepVibrato == notes[i].keepVibrato);
        }
    }
    {
        Proc c (44100.0); // a session saved at 48 kHz opened at 44.1 kHz: positions follow the rate
        c.p.setStateInformation (blob.getData(), (int) blob.getSize());
        const auto got = c.p.getGraphNotes();
        REQUIRE (got.size() == notes.size());
        for (size_t i = 0; i < notes.size(); ++i)
            REQUIRE (std::llabs (got[i].start - (std::int64_t) std::llround ((double) notes[i].start * 44100.0 / 48000.0)) <= 1);
    }
}

TEST_CASE ("Tune graph: tracking a take in the plug-in, and the caps never block or allocate on the audio thread")
{
    Proc pr;
    pr.set ("effect", 8.0f);
    pr.set ("tune_mix", 100.0f);
    FakePlayHead head;
    pr.p.setPlayHead (&head);
    pr.silence (24000);
    const auto s = ptfx::test::vowel (96000, 220.0f, 48000.0);
    juce::AudioBuffer<float> in (2, 96000);
    for (int i = 0; i < 96000; ++i) { in.setSample (0, i, s.l[(size_t) i]); in.setSample (1, i, s.l[(size_t) i]); }
    pr.p.startGraphTracking();
    juce::MidiBuffer midi;
    gAllocs.store (0); // the counter itself works: one deliberate allocation is seen
    gCountAllocs.store (true);
    { std::vector<int> probe (1000, 1); volatile int sink = probe[500]; (void) sink; }
    gCountAllocs.store (false);
    REQUIRE (gAllocs.load() >= 1);
    gAllocs.store (0);
    gCountAllocs.store (true);
    for (int i = 0; i < 96000; i += 512)
    {
        juce::AudioPlayHead::PositionInfo info;
        info.setTimeInSamples (2000000 + i); info.setIsPlaying (true); info.setBpm (120.0);
        head.pos = info;
        juce::AudioBuffer<float> sub (in.getArrayOfWritePointers(), 2, i, std::min (512, 96000 - i));
        pr.p.processBlock (sub, midi);
    }
    gCountAllocs.store (false);
    REQUIRE (gAllocs.load() == 0);
    pr.p.stopGraphTracking();
    pr.p.setPlayHead (nullptr);
    const auto g = pr.p.getGraphNotes();
    REQUIRE (g.size() == 1);
    REQUIRE (g[0].detectedMidi == Approx (57.0f).margin (0.1)); // A3 = 220 Hz
    REQUIRE (std::llabs (g[0].start - 2000000) < 4000);
    REQUIRE (std::llabs (g[0].end - (2000000 + 96000)) < 4000);

    // the note list is capped at 4096; the overflow is counted and shown
    pr.p.setGraphNotes (demoNotes (5000));
    REQUIRE (pr.p.getGraphNotes().size() == 4096);
    REQUIRE (pr.p.graphNotesDropped() == 904);
    REQUIRE (pr.p.getGraphMessage().contains ("4096"));
}

// ---------------------------------------------------------------- v0.6 Task 9: Graph mode playback and editor
#include <thread>

TEST_CASE ("Tune graph: swapping the note list on the audio thread never frees or allocates there")
{
    Proc pr;
    pr.set ("effect", 8.0f);
    pr.set ("tune_mix", 100.0f);
    pr.set ("tune_mode", 1.0f);
    FakePlayHead head;
    pr.p.setPlayHead (&head);
    pr.p.setGraphNotes (demoNotes (4));
    pr.silence (24000);
    const auto s = ptfx::test::vowel (96000, 220.0f, 48000.0);
    juce::AudioBuffer<float> in (2, 96000);
    for (int i = 0; i < 96000; ++i) { in.setSample (0, i, s.l[(size_t) i]); in.setSample (1, i, s.l[(size_t) i]); }
    std::atomic<bool> done { false };
    std::atomic<int> swaps { 0 };
    std::thread messageThread ([&]
    {
        tlNoCount = true;
        for (int k = 0; k < 100; ++k)
        {
            pr.p.setGraphNotes (demoNotes (1 + k % 40)); // building, publishing and freeing happen here, never on the audio thread
            ++swaps;
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
        }
        done = true;
    });
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> sub (2, 512); // allocated once, outside the counted region
    gAllocs.store (0);
    gCountAllocs.store (true);
    long blocks = 0;
    int pos = 0;
    while (! done.load() || blocks < 40)
    {
        juce::AudioPlayHead::PositionInfo info;
        info.setTimeInSamples (1000000 + 512 * blocks); info.setIsPlaying (true); info.setBpm (120.0);
        head.pos = info;
        sub.copyFrom (0, 0, in, 0, pos, 512);
        sub.copyFrom (1, 0, in, 1, pos, 512);
        pr.p.processBlock (sub, midi);
        pos = (pos + 512) % (96000 - 512);
        ++blocks;
    }
    gCountAllocs.store (false);
    messageThread.join();
    INFO ("blocks " << blocks << " swaps " << swaps.load());
    REQUIRE (swaps.load() == 100);
    REQUIRE (blocks >= 40);
    REQUIRE (gAllocs.load() == 0);
    REQUIRE (pr.p.getGraphNotes().size() == 1 + 99 % 40);

    // the last swap really reaches the audio thread: a note +1 semitone over a fresh run is played one semitone up (host range far from the swaps above)
    pr.p.setGraphNotes ({ { 5000000, 5000000 + 96000, 57.0f, 58.0f, 20.0f, 1.0f } });
    std::vector<float> out;
    for (int i = 0; i < 96000; i += 512)
    {
        juce::AudioPlayHead::PositionInfo info;
        info.setTimeInSamples (5000000 + i); info.setIsPlaying (true); info.setBpm (120.0);
        head.pos = info;
        sub.copyFrom (0, 0, in, 0, i, 512);
        sub.copyFrom (1, 0, in, 1, i, 512);
        pr.p.processBlock (sub, midi);
        for (int k = 0; k < 512; ++k) out.push_back (sub.getSample (0, k));
    }
    double mean = 0.0;
    int cnt = 0;
    for (const auto& f : ptfx::test::yinTrack (out, 48000.0, 30000, 90000)) { mean += 1200.0 * std::log2 (f.hz / (220.0 * std::pow (2.0, 1.0 / 12.0))); ++cnt; }
    REQUIRE (cnt > 10);
    mean /= cnt;
    INFO ("mean " << mean << " cents re A#3");
    REQUIRE (std::fabs (mean) < 10.0);
    pr.p.setPlayHead (nullptr);
}

namespace
{
std::vector<ptfx::GraphNote> viewNotes()
{
    std::vector<ptfx::GraphNote> v;
    for (int i = 0; i < 3; ++i) v.push_back ({ 48000LL * i, 48000LL * i + 40000, 60.0f + 2.0f * (float) i, 60.0f + 2.0f * (float) i, 25.0f, 1.0f });
    return v;
}

struct ViewFx
{
    Proc pr;
    std::unique_ptr<ptfx::ui::TuneGraphView> view;
    explicit ViewFx (bool standalone = false) : pr (standalone ? (juce::AudioProcessor::setTypeOfNextNewPlugin (juce::AudioProcessor::wrapperType_Standalone), 48000.0) : 48000.0)
    {
        juce::AudioProcessor::setTypeOfNextNewPlugin (juce::AudioProcessor::wrapperType_Undefined);
        pr.p.setGraphNotes (viewNotes());
        view = std::make_unique<ptfx::ui::TuneGraphView> (pr.p);
        view->setBounds (0, 0, 900, 270);
    }
    juce::MouseEvent ev (juce::Point<float> pt, juce::Point<float> down, bool shift, bool dragged, int clicks = 1)
    {
        auto mods = juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier | (shift ? juce::ModifierKeys::shiftModifier : 0));
        return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), pt, mods, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, view.get(), view.get(),
                                 juce::Time::getCurrentTime(), down, juce::Time::getCurrentTime(), clicks, dragged);
    }
    void drag (juce::Point<float> from, float dy, bool shift = false)
    {
        const auto to = from.translated (0.0f, dy);
        view->mouseDown (ev (from, from, shift, false));
        view->mouseDrag (ev (to, from, shift, true));
        view->mouseUp (ev (to, from, shift, true));
    }
};
} // namespace

TEST_CASE ("Tune graph view: dragging a block changes its target by whole semitones, Shift by cents")
{
    ViewFx fx;
    auto& v = *fx.view;
    REQUIRE (v.model().notes().size() == 3);
    const float pps = v.pixelsPerSemitone();
    REQUIRE (pps > 2.0f);
    fx.drag (v.blockBounds (1).getCentre(), -2.0f * pps); // up two semitones
    REQUIRE (v.model().notes()[1].targetMidi == Approx (64.0f).margin (1e-4));
    REQUIRE (fx.pr.p.getGraphNotes()[1].targetMidi == Approx (64.0f).margin (1e-4)); // the plug-in has it
    fx.drag (v.blockBounds (1).getCentre(), 1.4f * pps); // 1.4 st down rounds to 1
    REQUIRE (v.model().notes()[1].targetMidi == Approx (63.0f).margin (1e-4));
    fx.drag (v.blockBounds (1).getCentre(), -0.37f * pps, true); // Shift: 37 cents up
    REQUIRE (v.model().notes()[1].targetMidi == Approx (63.37f).margin (0.006));
    REQUIRE (v.model().notes()[0].targetMidi == 60.0f); // the others did not move
    REQUIRE (v.model().notes()[2].targetMidi == 64.0f);
}

TEST_CASE ("Tune graph view: split, join, SNAP ALL and 32-step undo/redo edit the note list as asked")
{
    ViewFx fx;
    auto& v = *fx.view;
    const auto original = v.model().notes();
    REQUIRE (v.splitAt (original[1].start + 20000));
    REQUIRE (v.model().notes().size() == 4);
    REQUIRE (v.model().notes()[1].start == original[1].start);
    REQUIRE (v.model().notes()[1].end == original[1].start + 20000);
    REQUIRE (v.model().notes()[2].start == original[1].start + 20000);
    REQUIRE (v.model().notes()[2].end == original[1].end);
    REQUIRE (fx.pr.p.getGraphNotes().size() == 4);
    v.select (1);
    REQUIRE (v.joinSelected());
    REQUIRE (v.model().notes().size() == 3);
    for (size_t i = 0; i < 3; ++i)
    {
        REQUIRE (v.model().notes()[i].start == original[i].start);
        REQUIRE (v.model().notes()[i].end == original[i].end);
        REQUIRE (v.model().notes()[i].targetMidi == original[i].targetMidi);
        REQUIRE (v.model().notes()[i].detectedMidi == original[i].detectedMidi);
    }

    // SNAP ALL in D minor
    fx.pr.set ("tune_key", 2.0f);
    fx.pr.set ("tune_scale", 2.0f);
    {
        const float pps = v.pixelsPerSemitone();
        fx.drag (v.blockBounds (0).getCentre(), -0.4f * pps, true); // 60.4: off the scale
    }
    v.snapAll();
    const unsigned dMinor = ptfx::Tune::scaleMask (2, ptfx::Tune::Scale::minor, 0);
    for (const auto& n : v.model().notes())
    {
        REQUIRE (n.targetMidi == std::round (n.targetMidi));
        REQUIRE ((dMinor & (1u << (((int) n.targetMidi % 12 + 12) % 12))) != 0);
    }

    // 33 edits, then 32 undos: the state after edit 1
    ViewFx e2;
    auto& w = *e2.view;
    const float pps = w.pixelsPerSemitone();
    std::vector<ptfx::GraphNote> afterFirst;
    for (int k = 0; k < 33; ++k)
    {
        e2.drag (w.blockBounds (0).getCentre(), -1.0f * pps); // up one semitone each
        if (k == 0) afterFirst = w.model().notes();
    }
    REQUIRE (w.model().notes()[0].targetMidi == Approx (60.0f + 33.0f).margin (1e-4));
    for (int k = 0; k < 32; ++k) REQUIRE (w.undo());
    REQUIRE_FALSE (w.undo());
    REQUIRE (w.model().notes()[0].targetMidi == afterFirst[0].targetMidi);
    REQUIRE (e2.pr.p.getGraphNotes()[0].targetMidi == afterFirst[0].targetMidi);
    for (int k = 0; k < 32; ++k) REQUIRE (w.redo());
    REQUIRE (w.model().notes()[0].targetMidi == Approx (93.0f).margin (1e-4));
}

TEST_CASE ("Tune graph: the standalone app shows the host-timeline message and Graph is disabled")
{
    ViewFx host (false);
    REQUIRE (host.pr.p.isStandalone() == false);
    REQUIRE (host.view->graphEnabled());
    REQUIRE (host.view->message().isEmpty());

    ViewFx sa (true);
    REQUIRE (sa.pr.p.isStandalone());
    REQUIRE_FALSE (sa.view->graphEnabled());
    REQUIRE (sa.view->message().contains ("host timeline"));

    // Graph falls back to Auto processing: a take 30 cents sharp is corrected to the note although a graph note says +1 semitone
    sa.pr.set ("effect", 8.0f);
    sa.pr.set ("tune_mix", 100.0f);
    sa.pr.set ("tune_mode", 1.0f);
    sa.pr.set ("tune_speed", 20.0f);
    sa.pr.set ("tune_natural", 0.0f);
    const float d3 = 146.8324f * std::pow (2.0f, 30.0f / 1200.0f);
    sa.pr.p.setGraphNotes ({ { 1000000, 1000000 + 96000, 50.3f, 51.3f, 25.0f, 1.0f } });
    FakePlayHead head;
    sa.pr.p.setPlayHead (&head);
    const auto s = ptfx::test::vowel (96000, d3, 48000.0);
    juce::AudioBuffer<float> in (2, 96000);
    for (int i = 0; i < 96000; ++i) { in.setSample (0, i, s.l[(size_t) i]); in.setSample (1, i, s.l[(size_t) i]); }
    juce::MidiBuffer midi;
    std::vector<float> out;
    for (int i = 0; i < 96000; i += 512)
    {
        juce::AudioPlayHead::PositionInfo info;
        info.setTimeInSamples (1000000 + i); info.setIsPlaying (true); info.setBpm (120.0);
        head.pos = info;
        juce::AudioBuffer<float> sub (in.getArrayOfWritePointers(), 2, i, std::min (512, 96000 - i));
        sa.pr.p.processBlock (sub, midi);
        for (int k = 0; k < sub.getNumSamples(); ++k) out.push_back (sub.getSample (0, k));
    }
    sa.pr.p.setPlayHead (nullptr);
    double mean = 0.0;
    int n = 0;
    for (const auto& f : ptfx::test::yinTrack (out, 48000.0, 30000, 90000))
    {
        mean += 1200.0 * std::log2 (f.hz / 146.8324);
        ++n;
    }
    REQUIRE (n > 10);
    mean /= n;
    INFO ("mean " << mean << " cents re D3 (Auto: 0, Graph edit: +100)");
    REQUIRE (std::fabs (mean) < 6.0);
}

// ---------------------------------------------------------------- v0.6 Task 10: freehand drawing of the pitch curve
namespace
{
std::vector<ptfx::DrawnCurve> demoCurves (int n, std::int64_t base = 20000000)
{
    std::vector<ptfx::DrawnCurve> v;
    for (int i = 0; i < n; ++i)
    {
        const ptfx::StrokePoint pts[3] = { { base + 100000LL * i, 60.0f + 0.37f * (float) i }, { base + 100000LL * i + 3000, 62.5f }, { base + 100000LL * i + 9100, 59.13f } };
        ptfx::applyStroke (v, ptfx::resampleStroke (pts, 3, 48000.0, false));
    }
    return v;
}

/** A stroke of `n` mouse points from pt, moving by `d` each step (component coordinates), as DRAW sees it. */
void drawStroke (ViewFx& fx, juce::Point<float> pt, juce::Point<float> d, int n, bool shift = false)
{
    auto& v = *fx.view;
    v.mouseDown (fx.ev (pt, pt, shift, false));
    for (int i = 1; i <= n; ++i) v.mouseDrag (fx.ev (pt + d * (float) i, pt, shift, true));
    v.mouseUp (fx.ev (pt + d * (float) n, pt, shift, true));
}
} // namespace

TEST_CASE ("Tune graph view: draw, erase, undo and redo strokes")
{
    ViewFx fx;
    auto& v = *fx.view;
    v.setTool (ptfx::ui::TuneGraphView::Tool::draw);
    const float pps = v.pixelsPerSemitone();
    const auto b0 = v.blockBounds (0);
    drawStroke (fx, { b0.getX() + 5.0f, b0.getY() - 3.0f * pps }, { 6.0f, -0.5f * pps }, 12);
    REQUIRE (v.model().curves().size() == 1);
    REQUIRE (fx.pr.p.getGraphCurves().size() == 1); // the plug-in has it
    const auto& c1 = v.model().curves()[0];
    REQUIRE (c1.stepSamples == 240);
    REQUIRE (c1.midi.size() > 10);
    for (float m : c1.midi) REQUIRE (std::abs (m * 100 - std::round (m * 100)) < 1e-3);
    REQUIRE (c1.midi.back() > c1.midi.front() + 2.0f); // it went up with the mouse
    const auto first = v.model().curves();
    drawStroke (fx, { b0.getX() + 200.0f, b0.getY() - 4.0f * pps }, { 6.0f, 0.0f }, 10);
    drawStroke (fx, { b0.getX() + 400.0f, b0.getY() - 2.0f * pps }, { 6.0f, 0.25f * pps }, 10);
    REQUIRE (v.model().curves().size() == 3);
    REQUIRE (v.undo());
    REQUIRE (v.undo());
    REQUIRE (v.model().curves().size() == 1);
    REQUIRE (v.model().curves()[0].midi == first[0].midi);
    REQUIRE (fx.pr.p.getGraphCurves().size() == 1);
    REQUIRE (v.redo());
    REQUIRE (v.model().curves().size() == 2);
    drawStroke (fx, { b0.getX() + 500.0f, b0.getY() - 1.0f * pps }, { 6.0f, 0.0f }, 8); // a new stroke clears redo
    REQUIRE (v.model().curves().size() == 3);
    REQUIRE_FALSE (v.redo());

    // ERASE: a drag over the second stroke removes it (one step), and undo brings it back
    v.setTool (ptfx::ui::TuneGraphView::Tool::erase);
    const auto second = v.model().curves()[1];
    const float xa = v.xOfHost (second.start) - 6.0f, xb = v.xOfHost (second.end()) + 6.0f;
    const auto y = b0.getY();
    v.mouseDown (fx.ev ({ xa, y }, { xa, y }, false, false));
    v.mouseDrag (fx.ev ({ xb, y }, { xa, y }, false, true));
    v.mouseUp (fx.ev ({ xb, y }, { xa, y }, false, true));
    REQUIRE (v.model().curves().size() == 2);
    REQUIRE (v.undo());
    REQUIRE (v.model().curves().size() == 3);
    REQUIRE (v.model().curves()[1].midi == second.midi);

    // SPLIT mode (untested in Task 9) still splits on a click; choosing DRAW turns it off and a click on a block then draws nothing and splits nothing
    {
        ViewFx sp;
        auto& w = *sp.view;
        w.setSplitMode (true);
        const auto c = w.blockBounds (1).getCentre();
        w.mouseDown (sp.ev (c, c, false, false));
        w.mouseUp (sp.ev (c, c, false, false));
        REQUIRE (w.model().notes().size() == 4);
        w.setTool (ptfx::ui::TuneGraphView::Tool::draw);
        REQUIRE_FALSE (w.splitModeOn());
        w.mouseDown (sp.ev (c, c, false, false));
        w.mouseUp (sp.ev (c, c, false, false));
        REQUIRE (w.model().notes().size() == 4);
        REQUIRE (w.model().curves().empty()); // a click is not a stroke
    }

    // SNAP rounds to whole semitones and Shift inverts it
    ViewFx e1;
    e1.view->setTool (ptfx::ui::TuneGraphView::Tool::draw);
    e1.view->setSnap (true);
    drawStroke (e1, { 300.0f, 100.0f }, { 5.0f, 0.37f * pps }, 14);
    REQUIRE (e1.view->model().curves().size() == 1);
    for (float m : e1.view->model().curves()[0].midi) REQUIRE (m == std::round (m));
    drawStroke (e1, { 500.0f, 100.0f }, { 5.0f, 0.37f * pps }, 14, true); // Shift while drawing: SNAP inverted = free
    bool free = false;
    for (float m : e1.view->model().curves()[1].midi) free |= std::abs (m - std::round (m)) > 0.05f;
    REQUIRE (free);

    // mixed with block drags: 33 edits then 32 undos give the state after edit 1 (one shared 32-step stack)
    ViewFx e2;
    auto& w = *e2.view;
    const float p2 = w.pixelsPerSemitone();
    std::vector<ptfx::GraphNote> n1;
    std::vector<ptfx::DrawnCurve> c1x;
    for (int k = 0; k < 33; ++k)
    {
        if (k % 2 == 0)
        {
            w.setTool (ptfx::ui::TuneGraphView::Tool::draw);
            drawStroke (e2, { 100.0f + 20.0f * (float) k, 90.0f }, { 4.0f, 0.1f * p2 }, 4);
        }
        else
        {
            w.setTool (ptfx::ui::TuneGraphView::Tool::select);
            e2.drag (w.blockBounds (0).getCentre(), -1.0f * p2);
        }
        if (k == 0) { n1 = w.model().notes(); c1x = w.model().curves(); }
    }
    REQUIRE (w.model().curves().size() >= 2);
    for (int k = 0; k < 32; ++k) REQUIRE (w.undo());
    REQUIRE_FALSE (w.undo());
    REQUIRE (w.model().notes()[0].targetMidi == n1[0].targetMidi);
    REQUIRE (w.model().curves().size() == c1x.size());
    REQUIRE (w.model().curves()[0].midi == c1x[0].midi);
    REQUIRE (e2.pr.p.getGraphCurves().size() == c1x.size());
}

TEST_CASE ("Tune graph: drawn curves survive saving and reloading, and a v1 graph text still loads")
{
    const auto notes = demoNotes (3);
    const auto curves = demoCurves (3);
    REQUIRE (curves.size() == 3);
    juce::MemoryBlock blob;
    {
        Proc a;
        a.p.setGraph (notes, curves);
        REQUIRE (a.p.getGraphCurves().size() == 3);
        a.p.getStateInformation (blob);
    }
    {
        Proc b;
        b.p.setStateInformation (blob.getData(), (int) blob.getSize());
        REQUIRE (b.p.getGraphNotes().size() == 3);
        const auto got = b.p.getGraphCurves();
        REQUIRE (got.size() == 3);
        for (size_t i = 0; i < 3; ++i)
        {
            REQUIRE (got[i].start == curves[i].start);
            REQUIRE (got[i].stepSamples == curves[i].stepSamples);
            REQUIRE (got[i].midi.size() == curves[i].midi.size());
            REQUIRE (std::memcmp (got[i].midi.data(), curves[i].midi.data(), curves[i].midi.size() * sizeof (float)) == 0); // bit-exact
        }
    }
    {
        Proc c (44100.0); // a 48 kHz session opened at 44.1 kHz: stroke times follow the rate (start within 1 sample, 5 ms grid)
        c.p.setStateInformation (blob.getData(), (int) blob.getSize());
        const auto got = c.p.getGraphCurves();
        REQUIRE (got.size() == 3);
        for (size_t i = 0; i < 3; ++i)
        {
            REQUIRE (std::llabs (got[i].start - (std::int64_t) std::llround ((double) curves[i].start * 44100.0 / 48000.0)) <= 1);
            REQUIRE (got[i].stepSamples == 221);
        }
    }
    {
        // a v1 text (notes only, as Task 8 wrote it) loads to the same notes and no curves
        Proc d;
        d.p.apvts.state.setProperty ("tuneGraph", juce::String (ptfx::serialise (notes, 48000.0)), nullptr);
        REQUIRE (juce::String (ptfx::serialise (notes, 48000.0)).startsWith ("PTG1"));
        juce::MemoryBlock v1blob;
        d.p.getStateInformation (v1blob);
        Proc e;
        e.p.setStateInformation (v1blob.getData(), (int) v1blob.getSize());
        REQUIRE (e.p.getGraphNotes().size() == 3);
        REQUIRE (e.p.getGraphNotes()[1].targetMidi == notes[1].targetMidi);
        REQUIRE (e.p.getGraphCurves().empty());
    }
}

TEST_CASE ("Tune draw: the curve buffer is capped at 2^18 points and swapping it allocates nothing on the audio thread")
{
    // the cap: two big curves fill the buffer; a stroke drawn on the screen past it is refused, counted and explained
    {
        ViewFx fx;
        std::vector<ptfx::DrawnCurve> big;
        for (int i = 0; i < 2; ++i)
        {
            ptfx::DrawnCurve c;
            c.start = 50000000LL + 40000000LL * i;
            c.stepSamples = 240;
            c.midi.assign (131000, 60.0f);
            big.push_back (c);
        }
        fx.pr.p.setGraph (viewNotes(), big);
        fx.view = std::make_unique<ptfx::ui::TuneGraphView> (fx.pr.p);
        fx.view->setBounds (0, 0, 900, 270);
        fx.view->fitToNotes();
        REQUIRE (fx.view->model().curves().size() == 2);
        fx.view->setTool (ptfx::ui::TuneGraphView::Tool::draw);
        drawStroke (fx, { 60.0f, 120.0f }, { 3.0f, 0.0f }, 280); // ~ 840 px: far more than the 144 free points
        REQUIRE (fx.view->model().curves().size() == 2);
        REQUIRE (fx.view->model().refusedStrokes() == 1);
        REQUIRE (fx.pr.p.getGraphMessage().contains ("262144"));
        REQUIRE (fx.pr.p.getGraphCurves().size() == 2);
        // the plug-in side keeps whole curves up to the cap and counts the rest
        Proc pr;
        std::vector<ptfx::DrawnCurve> three;
        for (int i = 0; i < 3; ++i)
        {
            ptfx::DrawnCurve c;
            c.start = 1000000LL * (i + 1) * 100;
            c.stepSamples = 240;
            c.midi.assign (100000, 61.0f);
            three.push_back (c);
        }
        pr.p.setGraph ({}, three);
        REQUIRE (pr.p.getGraphCurves().size() == 2);
        REQUIRE (pr.p.graphCurvePointsDropped() == 100000);
        REQUIRE (pr.p.getGraphMessage().contains ("262144"));
    }

    Proc pr;
    pr.set ("effect", 8.0f);
    pr.set ("tune_mix", 100.0f);
    pr.set ("tune_mode", 1.0f);
    FakePlayHead head;
    pr.p.setPlayHead (&head);
    pr.p.setGraph (demoNotes (4), demoCurves (4, 1000000));
    pr.silence (24000);
    const auto s = ptfx::test::vowel (96000, 220.0f, 48000.0);
    juce::AudioBuffer<float> in (2, 96000);
    for (int i = 0; i < 96000; ++i) { in.setSample (0, i, s.l[(size_t) i]); in.setSample (1, i, s.l[(size_t) i]); }
    std::atomic<bool> done { false };
    std::atomic<int> swaps { 0 };
    std::thread messageThread ([&]
    {
        tlNoCount = true;
        for (int k = 0; k < 100; ++k)
        {
            pr.p.setGraph (demoNotes (1 + k % 40), demoCurves (1 + k % 30, 1000000)); // building, publishing and freeing happen here
            ++swaps;
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
        }
        done = true;
    });
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> sub (2, 512);
    gAllocs.store (0);
    gCountAllocs.store (true);
    long blocks = 0;
    int pos = 0;
    while (! done.load() || blocks < 40)
    {
        juce::AudioPlayHead::PositionInfo info;
        info.setTimeInSamples (1000000 + 512 * blocks); info.setIsPlaying (true); info.setBpm (120.0);
        head.pos = info;
        sub.copyFrom (0, 0, in, 0, pos, 512);
        sub.copyFrom (1, 0, in, 1, pos, 512);
        pr.p.processBlock (sub, midi);
        pos = (pos + 512) % (96000 - 512);
        ++blocks;
    }
    gCountAllocs.store (false);
    messageThread.join();
    INFO ("blocks " << blocks << " swaps " << swaps.load());
    REQUIRE (swaps.load() == 100);
    REQUIRE (gAllocs.load() == 0);
    REQUIRE (pr.p.getGraphCurves().size() == demoCurves (1 + 99 % 30, 1000000).size());

    // the last swap really reaches the audio thread: a drawn flat curve at A#3 over the A3 vowel plays one semitone up
    const ptfx::StrokePoint flat[2] = { { 5000000, 58.0f }, { 5000000 + 96000, 58.0f } };
    pr.p.setGraph ({}, { ptfx::resampleStroke (flat, 2, 48000.0, false) });
    std::vector<float> out;
    for (int i = 0; i < 96000; i += 512)
    {
        juce::AudioPlayHead::PositionInfo info;
        info.setTimeInSamples (5000000 + i); info.setIsPlaying (true); info.setBpm (120.0);
        head.pos = info;
        sub.copyFrom (0, 0, in, 0, i, 512);
        sub.copyFrom (1, 0, in, 1, i, 512);
        pr.p.processBlock (sub, midi);
        for (int k = 0; k < 512; ++k) out.push_back (sub.getSample (0, k));
    }
    double mean = 0.0;
    int cnt = 0;
    for (const auto& f : ptfx::test::yinTrack (out, 48000.0, 30000, 90000)) { mean += 1200.0 * std::log2 (f.hz / (220.0 * std::pow (2.0, 1.0 / 12.0))); ++cnt; }
    REQUIRE (cnt > 10);
    mean /= cnt;
    INFO ("mean " << mean << " cents re A#3");
    REQUIRE (std::fabs (mean) < 10.0);
    pr.p.setPlayHead (nullptr);
}

// ---------------------------------------------------------------- v0.6 Task 12: Echo engines in the plug-in
namespace
{
/** Index of the largest |sample| of channel 0 in [from, to). */
int peakIndexIn (const juce::AudioBuffer<float>& b, int from, int to)
{
    int best = from; float bv = 0.0f;
    for (int i = from; i < to && i < b.getNumSamples(); ++i)
        if (std::fabs (b.getSample (0, i)) > bv) { bv = std::fabs (b.getSample (0, i)); best = i; }
    return best;
}
float peakIn (const juce::AudioBuffer<float>& b, int from, int to)
{
    float bv = 0.0f;
    for (int i = from; i < to && i < b.getNumSamples(); ++i) bv = std::max (bv, std::fabs (b.getSample (0, i)));
    return bv;
}
} // namespace

TEST_CASE ("Echo engine parameters reach the engine and default to Style")
{
    Proc pr;
    for (const char* id : { "echo_x_engine", "echo_x_pitch", "echo_x_fine", "echo_x_ploc", "echo_x_shift", "echo_x_ratio", "echo_x_window" })
        REQUIRE (pr.p.apvts.getParameter (id) != nullptr);
    auto d = ptfx::params::readEcho (pr.p.apvts);
    REQUIRE (d.engine == 0);                       // Style = the v0.5 Echo
    REQUIRE (d.enginePitch == Approx (12.0f));
    REQUIRE (d.engineFine == Approx (0.0f));
    REQUIRE (d.pitchLoop);                         // Loop
    REQUIRE (d.ghostShift == Approx (0.0f));
    REQUIRE (d.ratioIndex == 1);                   // 2:3
    REQUIRE (d.engineWindowMs == Approx (80.0f));
    auto* c = dynamic_cast<juce::AudioParameterChoice*> (pr.p.apvts.getParameter ("echo_x_engine"));
    REQUIRE (c != nullptr);
    REQUIRE (c->choices.joinIntoString ("|") == "Style|Clear Tape|Clear Analog|Pitch|Voice Pitch|Reverse|Ghost|Ratio");
    auto* r = dynamic_cast<juce::AudioParameterChoice*> (pr.p.apvts.getParameter ("echo_x_ratio"));
    REQUIRE (r->choices.joinIntoString ("|") == "1:2|2:3|3:4|4:5|Golden|1:1 (even)");
    pr.set ("echo_x_engine", 3.0f); pr.set ("echo_x_pitch", -7.5f); pr.set ("echo_x_fine", 23.0f); pr.set ("echo_x_ploc", 1.0f);
    pr.set ("echo_x_shift", -120.0f); pr.set ("echo_x_ratio", 4.0f); pr.set ("echo_x_window", 150.0f);
    auto e = ptfx::params::readEcho (pr.p.apvts);
    REQUIRE (e.engine == 3);
    REQUIRE (e.enginePitch == Approx (-7.5f).margin (0.01));
    REQUIRE (e.engineFine == Approx (23.0f).margin (0.5));
    REQUIRE (! e.pitchLoop);
    REQUIRE (e.ghostShift == Approx (-120.0f).margin (0.5));
    REQUIRE (e.ratioIndex == 4);
    REQUIRE (e.engineWindowMs == Approx (150.0f).margin (0.5));

    // The engine really runs: Ratio 2:3 at 400 ms puts taps at 400 and 600 ms after the latency; Style has no tap at 600 ms.
    auto taps = [] (int engine)
    {
        Proc q;
        q.set ("effect", 1.0f); q.set ("echo_timemode", 0.0f); q.set ("echo_time", 400.0f); q.set ("echo_fb", 50.0f);
        q.set ("echo_sat", 0.0f); q.set ("echo_mix", 100.0f); q.set ("echo_usehost", 0.0f); q.set ("echo_lroffset", 0.0f);
        q.set ("echo_x_engine", (float) engine); q.set ("echo_x_ratio", 1.0f);
        q.silence (48000); // let the effect switch settle
        juce::AudioBuffer<float> b (2, 96000);
        b.clear(); b.setSample (0, 0, 1.0f); b.setSample (1, 0, 1.0f);
        auto out = q.run (b);
        const int lat = q.p.getLatencySamples();
        return std::array<float, 2> { peakIn (out, lat + 19200 - 300, lat + 19200 + 300), peakIn (out, lat + 28800 - 300, lat + 28800 + 300) };
    };
    const auto ratio = taps (7);
    const auto style = taps (0);
    INFO ("ratio taps " << ratio[0] << " " << ratio[1] << " style taps " << style[0] << " " << style[1]);
    REQUIRE (ratio[0] > 0.05f);
    REQUIRE (ratio[1] > 0.05f);
    REQUIRE (style[0] > 0.05f);
    REQUIRE (style[1] < 0.001f);
}

TEST_CASE ("Echo: picking a Style still sets its engine and Style Edit values")
{
    Proc pr;
    pr.set ("echo_x_engine", 5.0f);                      // a non-Style engine chosen: Style Edit values are still written by a style pick
    ptfx::params::applyEchoStyle (pr.p.apvts, 11);
    REQUIRE (ptfx::params::readEcho (pr.p.apvts).styleIndex == 11);
    const auto& st = ptfx::Echo::styles()[11].edit;
    REQUIRE (ptfx::params::readEcho (pr.p.apvts).style.lowF == Approx (st.lowF).margin (0.5));
    REQUIRE (ptfx::params::readEcho (pr.p.apvts).style.satType == st.satType);
    REQUIRE (ptfx::params::readEcho (pr.p.apvts).engine == 5); // the engine choice is not touched by a style pick
}

TEST_CASE ("Echo: the new presets load and play finite; the v0.5 presets are unchanged")
{
    const auto& all = factoryPresets (EffectId::echo);
    REQUIRE (all.size() == 16);
    const char* added[6] = { "Clear Tape Slap", "Shimmer Octave", "Vocal Fifth Echo", "Reverse Swell", "Ghost Trail", "Golden Taps" };
    for (int i = 0; i < 6; ++i) REQUIRE (juce::String (all[(size_t) (10 + i)].name) == added[i]); // appended after the ten v0.5 ones
    Proc pr;
    pr.set ("effect", 1.0f);
    for (int i = 10; i < 16; ++i)
    {
        const auto& fp = all[(size_t) i];
        pr.p.presets.load (EffectId::echo, fp.category, fp.name);
        INFO (fp.name);
        REQUIRE (ptfx::params::readEcho (pr.p.apvts).engine != 0);
        auto out = pr.run (sineBuffer (48000.0, 220.0f, 0.3f, 48000));
        REQUIRE (allFiniteBuf (out));
        REQUIRE (peakOf (out) < 4.0f);
        REQUIRE (peakOf (out) > 0.05f);
    }
    // A v0.5 preset after an engine preset goes back to Style (loading resets the effect's parameters to defaults).
    pr.p.presets.load (EffectId::echo, all[0].category, all[0].name);
    REQUIRE (ptfx::params::readEcho (pr.p.apvts).engine == 0);
    // Golden half: the v0.5 presets (names, order) and their numbers are the ones in Tests/Golden.h, checked in
    // "Presets: every v0.5 factory preset sounds as it did".
    int echoGolden = 0;
    for (auto& g : golden::kPresets) if (g.effect == 1) { REQUIRE (juce::String (all[(size_t) echoGolden].name) == g.name); ++echoGolden; }
    REQUIRE (echoGolden == 10);
}

// ---------------------------------------------------------------- v0.6 Task 15: Freeze in the plug-in
#include "../Source/Params/FreezeParams.h"

namespace
{
/** Runs the processor block by block with a host that is playing at `bpm`; ppq0 is the position of sample 0. */
juce::AudioBuffer<float> runHosted (Proc& pr, juce::AudioBuffer<float> buf, double bpm, double ppq0, bool playing, juce::MidiBuffer* midiAt = nullptr, int midiBlock = -1,
                                    juce::MidiBuffer* midiAt2 = nullptr, int midiBlock2 = -1)
{
    FakePlayHead head;
    pr.p.setPlayHead (&head);
    const int B = 512;
    for (int i = 0, bi = 0; i < buf.getNumSamples(); i += B, ++bi)
    {
        const int n = std::min (B, buf.getNumSamples() - i);
        juce::AudioPlayHead::PositionInfo info;
        info.setBpm (bpm); info.setPpqPosition (ppq0 + (double) i * bpm / (60.0 * 48000.0)); info.setTimeInSamples (i); info.setIsPlaying (playing);
        head.pos = info;
        juce::AudioBuffer<float> sub (buf.getArrayOfWritePointers(), 2, i, n);
        juce::MidiBuffer empty;
        juce::MidiBuffer& m = (bi == midiBlock && midiAt != nullptr) ? *midiAt : (bi == midiBlock2 && midiAt2 != nullptr) ? *midiAt2 : empty;
        pr.p.processBlock (sub, m);
    }
    pr.p.setPlayHead (nullptr);
    return buf;
}
} // namespace

TEST_CASE ("Freeze: parameters reach the engine")
{
    Proc pr;
    for (const char* id : { "freeze_on", "freeze_capture", "freeze_drift", "freeze_tone", "freeze_attack", "freeze_release", "freeze_level", "freeze_live",
                            "freeze_st_on", "freeze_st_note", "freeze_st_trig", "freeze_st_repeats", "freeze_st_gate", "freeze_st_pitch", "freeze_st_decay",
                            "freeze_st_reverse", "freeze_mix" })
        REQUIRE (pr.p.apvts.getParameter (id) != nullptr);
    {
        const auto d = ptfx::params::readFreeze (pr.p.apvts); // defaults of the plan's table
        REQUIRE (! d.hold);
        REQUIRE (d.captureMs == Approx (250.0f).margin (0.5));
        REQUIRE (d.drift == Approx (0.2f).margin (0.002));
        REQUIRE (d.attackMs == Approx (80.0f).margin (0.5));
        REQUIRE (d.releaseMs == Approx (400.0f).margin (0.5));
        REQUIRE (d.live == Approx (1.0f).margin (0.002));
        REQUIRE (d.mix == Approx (1.0f).margin (0.002));
        REQUIRE (! d.stutter.on);
        REQUIRE (d.stutter.note == 3);
        REQUIRE (d.stutter.trig == Stutter::Trigger::hold);
        REQUIRE (d.stutter.repeats == 8);
        REQUIRE (d.stutter.gate == Approx (0.9f).margin (0.002));
    }
    pr.set ("freeze_on", 1.0f); pr.set ("freeze_capture", 600.0f); pr.set ("freeze_drift", 55.0f); pr.set ("freeze_tone", -3.5f);
    pr.set ("freeze_attack", 300.0f); pr.set ("freeze_release", 1500.0f); pr.set ("freeze_level", -6.0f); pr.set ("freeze_live", 30.0f);
    pr.set ("freeze_st_on", 1.0f); pr.set ("freeze_st_note", 5.0f); pr.set ("freeze_st_trig", 4.0f); pr.set ("freeze_st_repeats", 12.0f);
    pr.set ("freeze_st_gate", 60.0f); pr.set ("freeze_st_pitch", -7.0f); pr.set ("freeze_st_decay", 3.0f); pr.set ("freeze_st_reverse", 1.0f);
    pr.set ("freeze_mix", 40.0f);
    const auto t = ptfx::params::readFreeze (pr.p.apvts);
    REQUIRE (t.hold);
    REQUIRE (t.captureMs == Approx (600.0f).margin (1.0));
    REQUIRE (t.drift == Approx (0.55f).margin (0.002));
    REQUIRE (t.toneDbPerOct == Approx (-3.5f).margin (0.06));
    REQUIRE (t.attackMs == Approx (300.0f).margin (1.0));
    REQUIRE (t.releaseMs == Approx (1500.0f).margin (2.0));
    REQUIRE (t.levelDb == Approx (-6.0f).margin (0.06));
    REQUIRE (t.live == Approx (0.3f).margin (0.002));
    REQUIRE (t.stutter.on);
    REQUIRE (t.stutter.note == 5);
    REQUIRE (t.stutter.trig == Stutter::Trigger::midi);
    REQUIRE (t.stutter.repeats == 12);
    REQUIRE (t.stutter.gate == Approx (0.6f).margin (0.002));
    REQUIRE (t.stutter.glideSt == Approx (-7.0f).margin (0.06));
    REQUIRE (t.stutter.decayDb == Approx (3.0f).margin (0.06));
    REQUIRE (t.stutter.reverse);
    REQUIRE (t.mix == Approx (0.4f).margin (0.002));
    REQUIRE (ptfx::isBuilt (EffectId::freeze));
    ui::Header h (pr.p);
    juce::ComboBox* box = nullptr;
    for (auto* ch : h.getChildren())
        if (auto* cb = dynamic_cast<juce::ComboBox*> (ch)) box = cb;
    REQUIRE (box != nullptr);
    REQUIRE (box->isItemEnabled (10));
    // and they reach the running engine: Freeze on, mix 100, hold: a tone keeps sounding after the input stops
    Proc q;
    q.set ("effect", 9.0f);
    q.set ("freeze_attack", 5.0f);
    q.silence (24000);
    q.run (sineBuffer (48000.0, 440.0f, 0.3f, 24000));
    q.set ("freeze_on", 1.0f);
    juce::AudioBuffer<float> gone (2, 48000);
    gone.clear();
    auto tail = q.run (gone);
    float pk = 0.0f;
    for (int i = 24000; i < 48000; ++i) pk = std::max (pk, std::fabs (tail.getSample (0, i)));
    REQUIRE (pk > 0.02f); // the hold keeps sounding with the input gone
}

TEST_CASE ("Freeze: latency is 1088 at 48 kHz and lines up with the shared latency")
{
    { Proc probe; REQUIRE (probe.p.apvts.getParameter ("freeze_mix") != nullptr); }
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        Proc pr (sr);
        pr.set ("effect", 9.0f);
        for (int pass = 0; pass < 2; ++pass)
        {
            pr.set ("freeze_mix", pass == 0 ? 0.0f : 100.0f); // Mix 0, then the defaults
            pr.silence ((int) sr);
            REQUIRE (pr.p.getLatencySamples() == ProTunezFXToysProcessor::latencyFor (sr));
            REQUIRE (impulseArrival (pr) == pr.p.getLatencySamples());
        }
    }
}

TEST_CASE ("Freeze: every factory preset loads and plays finite")
{
    Proc pr;
    REQUIRE (pr.p.apvts.getParameter ("freeze_mix") != nullptr);
    pr.set ("effect", 9.0f);
    REQUIRE (factoryPresets (EffectId::freeze).size() == 10);
    for (const auto& fp : factoryPresets (EffectId::freeze))
    {
        pr.p.presets.load (EffectId::freeze, fp.category, fp.name);
        pr.set ("freeze_on", 1.0f);
        auto out = pr.run (sineBuffer (48000.0, 220.0f, 0.3f, 48000));
        INFO (fp.name);
        REQUIRE (allFiniteBuf (out));
        REQUIRE (peakOf (out) < 4.0f);
    }
}

TEST_CASE ("Freeze: a stutter in the plug-in sounds on the host grid")
{
    { Proc probe; REQUIRE (probe.p.apvts.getParameter ("freeze_st_on") != nullptr); }
    for (double sr : { 48000.0 })
    {
        Proc pr (sr);
        pr.set ("effect", 9.0f);
        pr.silence (48000);
        pr.set ("freeze_st_on", 1.0f); pr.set ("freeze_st_note", 3.0f); pr.set ("freeze_st_trig", 1.0f); // 1/16, Every bar
        pr.set ("freeze_st_repeats", 4.0f); pr.set ("freeze_st_decay", 0.0f); pr.set ("freeze_st_gate", 100.0f);
        const int L = pr.p.getLatencySamples();
        const double bpm = 120.0, ppq0 = 0.1;
        const int grid = (int) std::lround ((4.0 - ppq0) / bpm * 60.0 * sr); // first bar line after the start: 93600
        const int S = (int) std::lround (0.25 * 60.0 / bpm * sr);              // 1/16 note: 6000
        const int total = grid + 3 * S + L + 4096;
        auto build = [&] (bool play)
        {
            juce::AudioBuffer<float> b (2, total);
            b.clear();
            b.setSample (0, grid + 200, 1.0f); b.setSample (1, grid + 200, 1.0f);   // an impulse in the slice that starts on the grid
            return b;
        };
        auto out = runHosted (pr, build (true), bpm, ppq0, true);
        auto peakAt = [&] (int centre) { float v = 0.0f; int at = centre; for (int i = centre - 40; i <= centre + 40; ++i) if (std::fabs (out.getSample (0, i)) > v) { v = std::fabs (out.getSample (0, i)); at = i; } return std::pair<int, float> { at, v }; };
        const auto live = peakAt (grid + 200 + L);
        REQUIRE (live.first == grid + 200 + L);
        REQUIRE (live.second > 0.9f);
        const auto rep1 = peakAt (grid + S + 200 + L);
        INFO ("first repeat at " << rep1.first << " wanted " << grid + S + 200 + L);
        REQUIRE (std::abs (rep1.first - (grid + S + 200 + L)) <= 1);
        REQUIRE (rep1.second > 0.9f);
        const auto rep2 = peakAt (grid + 2 * S + 200 + L);
        REQUIRE (std::abs (rep2.first - (grid + 2 * S + 200 + L)) <= 1);
        // nothing sounds before the grid (the impulse is the only content)
        float early = 0.0f;
        for (int i = 0; i < grid + L - 100; ++i) early = std::max (early, std::fabs (out.getSample (0, i)));
        REQUIRE (early < 1e-6f);
        // and with the transport stopped nothing repeats: the bar trigger waits (Ruling 20)
        Proc st (sr);
        st.set ("effect", 9.0f);
        st.silence (48000);
        st.set ("freeze_st_on", 1.0f); st.set ("freeze_st_note", 3.0f); st.set ("freeze_st_trig", 1.0f); st.set ("freeze_st_repeats", 4.0f);
        auto still = runHosted (st, build (false), bpm, ppq0, false);
        float rep = 0.0f;
        for (int i = grid + S + 100 + L; i < grid + S + 400 + L; ++i) rep = std::max (rep, std::fabs (still.getSample (0, i)));
        REQUIRE (rep < 1e-6f);
    }
}

TEST_CASE ("Freeze: a MIDI key starts a stutter and its release stops it")
{
    Proc pr;
    REQUIRE (pr.p.apvts.getParameter ("freeze_st_on") != nullptr);
    pr.set ("effect", 9.0f);
    pr.silence (48000);
    pr.set ("freeze_st_on", 1.0f); pr.set ("freeze_st_note", 3.0f); pr.set ("freeze_st_trig", 4.0f); // 1/16, MIDI
    pr.set ("freeze_st_repeats", 32.0f); pr.set ("freeze_st_gate", 100.0f);
    const int L = pr.p.getLatencySamples();
    const int total = 512 * 60;
    juce::AudioBuffer<float> in (2, total);
    juce::Random rnd (99);
    for (int i = 0; i < total; ++i) { const float v = 0.5f * (rnd.nextFloat() * 2.0f - 1.0f); in.setSample (0, i, v); in.setSample (1, i, v); }
    juce::MidiBuffer on, off;
    on.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
    off.addEvent (juce::MidiMessage::noteOff (1, 60), 0);
    const int onBlock = 4, offBlock = 40;
    auto out = runHosted (pr, in, 120.0, 0.0, true, &on, onBlock, &off, offBlock);
    auto diffRms = [&] (int from, int to) // output against the plain delayed input
    {
        double acc = 0.0;
        for (int i = from; i < to; ++i) { const double d = out.getSample (0, i) - (i - L >= 0 ? in.getSample (0, i - L) : 0.0f); acc += d * d; }
        return std::sqrt (acc / (double) (to - from));
    };
    const int S = 6000, t0 = onBlock * 512, t1 = offBlock * 512;
    REQUIRE (diffRms (L + 1000, t0 + L) < 1e-6);                    // before the key: the input, exactly
    REQUIRE (diffRms (t0 + L + S + 500, t0 + L + S + 3000) > 0.1);  // the first repeat plays the slice again
    double rep = 0.0;                                               // repeat 2 equals repeat 1 (a copy of the same slice)
    for (int i = t0 + L + 2 * S + 500; i < t0 + L + 2 * S + 3000; ++i) rep = std::max (rep, (double) std::fabs (out.getSample (0, i) - out.getSample (0, i - S)));
    REQUIRE (rep < 1e-3);
    REQUIRE (diffRms (t1 + L + 400, total - 1) < 1e-6);            // the key is up: the input again
    // control: without the release the stutter would still be repeating
    Proc c;
    c.set ("effect", 9.0f);
    c.silence (48000);
    c.set ("freeze_st_on", 1.0f); c.set ("freeze_st_note", 3.0f); c.set ("freeze_st_trig", 4.0f); c.set ("freeze_st_repeats", 32.0f); c.set ("freeze_st_gate", 100.0f);
    auto held = runHosted (c, in, 120.0, 0.0, true, &on, onBlock);
    double acc = 0.0;
    for (int i = t1 + L + 400; i < total - 1; ++i) { const double d = held.getSample (0, i) - in.getSample (0, i - L); acc += d * d; }
    REQUIRE (std::sqrt (acc / (double) (total - 1 - t1 - L - 400)) > 0.1);
}

// ---------------------------------------------------------------- v0.6 Task 17: Crystal Echo in the plug-in
#include "../Source/Params/CrystalParams.h"

TEST_CASE ("Crystal: parameters reach the engine")
{
    Proc pr;
    const char* ids[28] = { "crystal_pitch", "crystal_splice", "crystal_delay", "crystal_recycle", "crystal_mix", "crystal_thresh", "crystal_gateduck", "crystal_dir",
                            "crystal_sync", "crystal_density", "crystal_spray", "crystal_pspray", "crystal_quant", "crystal_key", "crystal_scale", "crystal_window",
                            "crystal_spread", "crystal_hold", "crystal_fbmode", "crystal_pitch_lr", "crystal_splice_lr", "crystal_delay_lr", "crystal_att", "crystal_rel",
                            "crystal_lowcut", "crystal_highcut", "crystal_in", "crystal_out" };
    for (auto* id : ids) REQUIRE (pr.p.apvts.getParameter (id) != nullptr);
    {
        const auto d = ptfx::params::readCrystal (pr.p.apvts, 120.0); // the defaults of the plan's table
        REQUIRE (d.pitchCents == Approx (1200.0f).margin (0.5));
        REQUIRE (d.spliceMs == Approx (180.0f).margin (0.5));
        REQUIRE (d.delayMs == Approx (0.0f).margin (0.5));
        REQUIRE (d.recycle == Approx (0.3f).margin (0.002));
        REQUIRE (d.mix == Approx (0.4f).margin (0.002));
        REQUIRE (d.thresholdDb == Approx (-60.0f).margin (0.1));
        REQUIRE (d.gateDuck == Approx (0.0f).margin (0.002));
        REQUIRE (d.direction == CrystalEcho::reverse);
        REQUIRE (d.density == Approx (2.0f).margin (0.01));
        REQUIRE (! d.quantize);
        REQUIRE (d.key == 0);
        REQUIRE (d.scale == CrystalEcho::major);
        REQUIRE (d.window == CrystalEcho::smooth);
        REQUIRE (d.spread == Approx (0.5f).margin (0.002));
        REQUIRE (! d.hold);
        REQUIRE (d.recycleMode == CrystalEcho::stack);
        REQUIRE (d.attackMs == Approx (5.0f).margin (0.1));
        REQUIRE (d.releaseMs == Approx (150.0f).margin (0.5));
        REQUIRE (d.lowCutHz == Approx (20.0f).margin (0.1));
        REQUIRE (d.highCutHz == Approx (20000.0f).margin (1.0));
        REQUIRE (d.inDb == Approx (0.0f).margin (0.01));
        REQUIRE (d.outDb == Approx (0.0f).margin (0.01));
    }
    pr.set ("crystal_pitch", -700.0f); pr.set ("crystal_splice", 333.0f); pr.set ("crystal_delay", 450.0f); pr.set ("crystal_recycle", 80.0f);
    pr.set ("crystal_mix", 65.0f); pr.set ("crystal_thresh", -30.0f); pr.set ("crystal_gateduck", -40.0f); pr.set ("crystal_dir", 2.0f);
    pr.set ("crystal_density", 5.0f); pr.set ("crystal_spray", 120.0f); pr.set ("crystal_pspray", 300.0f); pr.set ("crystal_quant", 1.0f);
    pr.set ("crystal_key", 7.0f); pr.set ("crystal_scale", 3.0f); pr.set ("crystal_window", 2.0f); pr.set ("crystal_spread", 80.0f);
    pr.set ("crystal_hold", 1.0f); pr.set ("crystal_fbmode", 1.0f); pr.set ("crystal_pitch_lr", 25.0f); pr.set ("crystal_splice_lr", -20.0f);
    pr.set ("crystal_delay_lr", 12.0f); pr.set ("crystal_att", 30.0f); pr.set ("crystal_rel", 500.0f); pr.set ("crystal_lowcut", 200.0f);
    pr.set ("crystal_highcut", 8000.0f); pr.set ("crystal_in", -6.0f); pr.set ("crystal_out", 3.0f);
    const auto t = ptfx::params::readCrystal (pr.p.apvts, 120.0);
    REQUIRE (t.pitchCents == Approx (-700.0f).margin (0.6));
    REQUIRE (t.spliceMs == Approx (333.0f).margin (1.0));
    REQUIRE (t.delayMs == Approx (450.0f).margin (1.0));
    REQUIRE (t.recycle == Approx (0.8f).margin (0.002));
    REQUIRE (t.mix == Approx (0.65f).margin (0.002));
    REQUIRE (t.thresholdDb == Approx (-30.0f).margin (0.1));
    REQUIRE (t.gateDuck == Approx (-0.4f).margin (0.01));
    REQUIRE (t.direction == CrystalEcho::randomDir);
    REQUIRE (t.density == Approx (5.0f).margin (0.02));
    REQUIRE (t.sprayMs == Approx (120.0f).margin (0.6));
    REQUIRE (t.pitchSprayCents == Approx (300.0f).margin (1.0));
    REQUIRE (t.quantize);
    REQUIRE (t.key == 7);
    REQUIRE (t.scale == CrystalEcho::minorPentatonic);
    REQUIRE (t.window == CrystalEcho::pluck);
    REQUIRE (t.spread == Approx (0.8f).margin (0.002));
    REQUIRE (t.hold);
    REQUIRE (t.recycleMode == CrystalEcho::clean);
    REQUIRE (t.pitchLRCents == Approx (25.0f).margin (0.2));
    REQUIRE (t.spliceLR == Approx (-0.2f).margin (0.002));
    REQUIRE (t.delayLRMs == Approx (12.0f).margin (0.1));
    REQUIRE (t.attackMs == Approx (30.0f).margin (0.2));
    REQUIRE (t.releaseMs == Approx (500.0f).margin (1.0));
    REQUIRE (t.lowCutHz == Approx (200.0f).margin (1.0));
    REQUIRE (t.highCutHz == Approx (8000.0f).margin (5.0));
    REQUIRE (t.inDb == Approx (-6.0f).margin (0.1));
    REQUIRE (t.outDb == Approx (3.0f).margin (0.1));
    REQUIRE (ptfx::isBuilt (EffectId::crystal));
    ui::Header h (pr.p);
    juce::ComboBox* box = nullptr;
    for (auto* ch : h.getChildren())
        if (auto* cb = dynamic_cast<juce::ComboBox*> (ch)) box = cb;
    REQUIRE (box != nullptr);
    REQUIRE (box->isItemEnabled (7));
    // and they reach the running engine: Forward, +1200 cents, Mix 100: a 440 Hz sine comes out an octave up
    Proc q;
    q.set ("effect", 6.0f);
    q.set ("crystal_mix", 100.0f); q.set ("crystal_dir", 0.0f); q.set ("crystal_pitch", 1200.0f); q.set ("crystal_splice", 100.0f);
    q.set ("crystal_recycle", 0.0f); q.set ("crystal_density", 2.0f);
    auto out = q.run (sineBuffer (48000.0, 440.0f, 0.3f, 48000));
    int crossings = 0;
    for (int i = 24000 + 1; i < 48000; ++i) if (out.getSample (0, i - 1) <= 0.0f && out.getSample (0, i) > 0.0f) ++crossings;
    const double hz = crossings / 0.5;
    INFO ("measured " << hz << " Hz");
    REQUIRE (hz == Approx (880.0).epsilon (0.03));
}

TEST_CASE ("Crystal: Sync sets Splice and Delay to note values at the host tempo")
{
    // the pure mapping: the nearest note value (log distance) whose length is inside the parameter's range
    using ptfx::params::crystalSyncMs;
    REQUIRE (crystalSyncMs (180.0f, 100.0, 10.0f, 1000.0f, false) == Approx (200.0f).margin (0.01));   // 1/8 triplet
    REQUIRE (crystalSyncMs (180.0f, 140.0, 10.0f, 1000.0f, false) == Approx (160.714f).margin (0.01)); // dotted 1/16
    REQUIRE (crystalSyncMs (560.0f, 120.0, 10.0f, 1000.0f, false) == Approx (500.0f).margin (0.01));   // 1/4 (a bar is out of range)
    REQUIRE (crystalSyncMs (900.0f, 60.0, 10.0f, 1000.0f, false) == Approx (1000.0f).margin (0.01));   // 1/4 at 60 BPM
    REQUIRE (crystalSyncMs (450.0f, 100.0, 0.0f, 2000.0f, true) == Approx (450.0f).margin (0.01));     // dotted 1/8 (500 -> 450)
    REQUIRE (crystalSyncMs (500.0f, 100.0, 0.0f, 2000.0f, true) == Approx (450.0f).margin (0.01));
    REQUIRE (crystalSyncMs (0.0f, 100.0, 0.0f, 2000.0f, true) == 0.0f);                                 // Delay 0 stays 0
    REQUIRE (crystalSyncMs (5.0f, 100.0, 0.0f, 2000.0f, true) == 0.0f);                                 // far below the shortest note
    for (double bpm : { 40.0, 73.0, 120.0, 200.0, 400.0 })
        for (float ms : { 10.0f, 33.0f, 180.0f, 640.0f, 1000.0f })
        {
            const float v = crystalSyncMs (ms, bpm, 10.0f, 1000.0f, false);
            REQUIRE (v >= 10.0f);
            REQUIRE (v <= 1000.0f);
        }

    // in the plug-in: the engine gets the synced value, and follows the host tempo
    Proc pr;
    pr.set ("effect", 6.0f);
    pr.set ("crystal_splice", 180.0f); pr.set ("crystal_delay", 500.0f);
    auto blocks = [&] (double bpm) { runHosted (pr, juce::AudioBuffer<float> (2, 2048), bpm, 0.0, true); };
    blocks (100.0);
    REQUIRE (pr.p.getCrystalSpliceMs() == Approx (180.0f).margin (0.01)); // Sync off: the knob values
    REQUIRE (pr.p.getCrystalDelayMs() == Approx (500.0f).margin (0.01));
    pr.set ("crystal_sync", 1.0f);
    blocks (100.0);
    REQUIRE (pr.p.getCrystalSpliceMs() == Approx (200.0f).margin (0.01));
    REQUIRE (pr.p.getCrystalDelayMs() == Approx (450.0f).margin (0.01));
    blocks (140.0);
    REQUIRE (pr.p.getCrystalSpliceMs() == Approx (160.714f).margin (0.02));
    REQUIRE (pr.p.getCrystalDelayMs() == Approx (571.429f).margin (0.02)); // 500 ms at 140 BPM: nearest is the 1/2 triplet (the 1/4 is 428.6)
    pr.set ("crystal_sync", 0.0f);
    blocks (140.0);
    REQUIRE (pr.p.getCrystalSpliceMs() == Approx (180.0f).margin (0.01));
}

TEST_CASE ("Crystal: latency is 1088 at 48 kHz and lines up with the shared latency")
{
    { Proc probe; REQUIRE (probe.p.apvts.getParameter ("crystal_mix") != nullptr); }
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        Proc pr (sr);
        pr.set ("effect", 6.0f);
        for (int pass = 0; pass < 2; ++pass)
        {
            pr.set ("crystal_mix", pass == 0 ? 0.0f : 40.0f); // Mix 0, then the default
            pr.silence ((int) sr);
            INFO ("sr " << sr << " pass " << pass);
            REQUIRE (pr.p.getLatencySamples() == ProTunezFXToysProcessor::latencyFor (sr));
            REQUIRE (impulseArrival (pr) == pr.p.getLatencySamples());
        }
    }
}

TEST_CASE ("Crystal: every factory preset loads and plays finite")
{
    Proc pr;
    REQUIRE (pr.p.apvts.getParameter ("crystal_mix") != nullptr);
    pr.set ("effect", 6.0f);
    const auto& list = factoryPresets (EffectId::crystal);
    REQUIRE (list.size() == 10);
    int found = 0;
    for (auto* name : { "Octave Sparkle", "Reverse Halo", "In-Key Cloud", "Frozen Grains" })
        for (const auto& fp : list) if (juce::String (fp.name) == name) ++found;
    REQUIRE (found == 4);
    for (const auto& fp : list)
    {
        pr.p.presets.load (EffectId::crystal, fp.category, fp.name);
        INFO (fp.name);
        REQUIRE (pr.get ("effect") == Approx (6.0f)); // loading never changes the menu
        auto out = pr.run (sineBuffer (48000.0, 220.0f, 0.3f, 48000));
        REQUIRE (allFiniteBuf (out));
        REQUIRE (peakOf (out) < 4.0f);
        REQUIRE (peakOf (out) > 0.01f);
    }
}

// ---------------------------------------------------------------- Space IR loading (v0.6 Task 19)
namespace
{
/** Writes a decaying-noise IR (ch channels, `sec` seconds at `rate`) in the format of the file's extension. */
void writeTestIr (const juce::File& f, double rate, int ch, double sec, int bits = 24)
{
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    auto* fmt = fm.findFormatForFileExtension (f.getFileExtension());
    REQUIRE (fmt != nullptr);
    f.deleteFile();
    std::unique_ptr<juce::AudioFormatWriter> w (fmt->createWriterFor (new juce::FileOutputStream (f), rate, (unsigned) ch, bits, {}, 0));
    REQUIRE (w != nullptr);
    const int n = (int) (sec * rate);
    juce::AudioBuffer<float> b (ch, n);
    juce::Random rnd (1234);
    for (int c = 0; c < ch; ++c)
        for (int i = 0; i < n; ++i) b.setSample (c, i, (rnd.nextFloat() * 2.0f - 1.0f) * 0.5f * std::exp (-6.9f * (float) i / (float) (0.5 * rate)));
    REQUIRE (w->writeFromAudioSampleBuffer (b, 0, n));
}

double meanOutputEnergy (const ptfx::irtools::Channels& ir)
{
    double e = 0.0;
    for (auto& c : ir) for (float v : c) e += (double) v * v;
    return e / (ir.size() == 4 ? 2.0 : (double) std::max<size_t> (1, ir.size()) == 1.0 ? 1.0 : (double) ir.size());
}
}

TEST_CASE ("IR loader: WAV/AIFF/FLAC mono, stereo and 4 ch load; > 20 s is cut with a message; a missing user file falls back to the first bundled IR and says so")
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::TemporaryFile dir;
    const auto folder = dir.getFile();
    REQUIRE (folder.createDirectory());
    for (const char* ext : { "wav", "aiff", "flac" })
        for (int ch : { 1, 2, 4 })
        {
            INFO (ext << " " << ch << " ch");
            const auto f = folder.getChildFile (juce::String ("ir") + juce::String (ch) + "." + ext);
            writeTestIr (f, 44100.0, ch, 1.0);
            IrLoader::Request rq; rq.user = true; rq.path = f.getFullPathName(); rq.sr = 48000.0; rq.B = 1024;
            auto r = IrLoader::load (rq);
            REQUIRE (! r.missing);
            REQUIRE (! r.fallback);
            REQUIRE (r.message.isEmpty());
            REQUIRE (r.channels == ch);
            REQUIRE (r.kernel != nullptr);
            REQUIRE (r.kernel->channels == ch);
            REQUIRE (std::abs (r.length - 48000) <= 2);                     // 1 s at 44.1 kHz became 1 s at 48 kHz
            REQUIRE (r.rt60 > 0.3);
            REQUIRE (meanOutputEnergy (r.ir) == Approx (ptfx::irtools::kReferenceEnergy).epsilon (0.01)); // equal loudness whatever the file
        }
    {   // longer than 20 s (10 s for 4 channels): cut with a fade and a message
        for (int ch : { 1, 4 })
        {
            const double lim = ch == 4 ? 10.0 : 20.0;
            const auto f = folder.getChildFile ("long" + juce::String (ch) + ".wav");
            writeTestIr (f, 8000.0, ch, lim + 1.0, 16);
            IrLoader::Request rq; rq.user = true; rq.path = f.getFullPathName(); rq.sr = 48000.0; rq.B = 1024;
            auto r = IrLoader::load (rq);
            INFO ("limit " << lim << " message '" << r.message << "'");
            REQUIRE (r.cut);
            REQUIRE (r.length == (int) (lim * 48000.0));
            REQUIRE (r.message.contains (juce::String ((int) lim) + " s"));
            REQUIRE (r.kernel != nullptr);
            REQUIRE (std::fabs (r.ir[0].back()) < 1.0e-4f);                  // faded out at the cut
        }
    }
    {   // a missing file: the first bundled IR plays and the message says so
        IrLoader::Request rq; rq.user = true; rq.path = folder.getChildFile ("gone.wav").getFullPathName(); rq.sr = 48000.0; rq.B = 1024;
        auto r = IrLoader::load (rq);
        REQUIRE (r.missing);
        REQUIRE (r.fallback);
        REQUIRE (r.message.contains ("gone.wav"));
        REQUIRE (r.message.containsIgnoreCase ("missing"));
        REQUIRE (r.message.contains (IrLoader::bundledName (0)));
        REQUIRE (r.kernel != nullptr);
        IrLoader::Request b = rq; b.user = false; b.bundledIndex = 0;
        const auto ref = IrLoader::load (b);
        REQUIRE (ref.message.isEmpty());
        REQUIRE (r.ir == ref.ir);
        // a file that is not audio: unreadable, same fallback
        const auto junk = folder.getChildFile ("junk.wav");
        REQUIRE (junk.replaceWithText ("this is not a wave file"));
        rq.path = junk.getFullPathName();
        auto u = IrLoader::load (rq);
        REQUIRE (! u.missing);
        REQUIRE (u.fallback);
        REQUIRE (u.message.containsIgnoreCase ("read"));
        REQUIRE (u.message.contains ("junk.wav"));
        REQUIRE (u.ir == ref.ir);
    }
    {   // the 8 bundled names exist, and every bundled index loads at 44.1 / 48 / 96 kHz
        for (int i = 0; i < IrLoader::kBundledCount; ++i) REQUIRE (juce::String (IrLoader::bundledName (i)).isNotEmpty());
        for (double sr : { 44100.0, 96000.0 })
        {
            IrLoader::Request rq; rq.bundledIndex = 7; rq.sr = sr; rq.B = ptfx::Space::partitionFor (sr);
            auto r = IrLoader::load (rq);
            REQUIRE (r.kernel != nullptr);
            REQUIRE (r.rt60 > 0.5);
        }
    }
}

TEST_CASE ("Space: the IR path is saved in the session and in user presets")
{
    Proc a;
    REQUIRE (a.p.getSpaceIrPath().isEmpty());
    a.p.setSpaceIrPath ("/tmp/some folder/Plate 7.wav");
    REQUIRE (a.p.getSpaceIrPath() == "/tmp/some folder/Plate 7.wav");
    juce::MemoryBlock blob;
    a.p.getStateInformation (blob);
    {   // a new session gets it back
        Proc b;
        REQUIRE (b.p.getSpaceIrPath().isEmpty());
        b.p.setStateInformation (blob.getData(), (int) blob.getSize());
        REQUIRE (b.p.getSpaceIrPath() == "/tmp/some folder/Plate 7.wav");
        REQUIRE (b.p.apvts.state.getProperty ("spaceIrPath").toString() == "/tmp/some folder/Plate 7.wav");
    }
    // user presets carry it through the extended extra callbacks
    juce::TemporaryFile dir;
    ptfx::PresetManager pm (a.p.apvts, [] { return EffectId::space; }, dir.getFile(),
                            [&a] (EffectId e) { return a.p.getPresetExtra (e); },
                            [&a] (EffectId e, const juce::String& s) { a.p.setPresetExtra (e, s); });
    REQUIRE (pm.saveUser (EffectId::space, "My Plate"));
    a.p.setSpaceIrPath ("/elsewhere/other.flac");
    pm.load (EffectId::space, "User", "My Plate");
    REQUIRE (a.p.getSpaceIrPath() == "/tmp/some folder/Plate 7.wav");
    // other effects' presets do not touch it
    REQUIRE (a.p.getPresetExtra (EffectId::heat).isEmpty());
    a.p.setPresetExtra (EffectId::heat, "x");
    REQUIRE (a.p.getSpaceIrPath() == "/tmp/some folder/Plate 7.wav");
}

TEST_CASE ("IR loader: the loader thread hands kernels to Space and every replaced kernel is freed on the message thread")
{
    const double sr = 48000.0;
    ptfx::Space sp;
    ptfx::Space::Params p; p.mix = 1.0f;
    sp.setParams (p);
    sp.prepare (sr, 256);
    std::vector<float> l (256), r (256);
    juce::Random rnd (9);
    const auto feed = [&] (double seconds)
    {
        for (int done = 0; done < (int) (seconds * sr); done += 256)
        {
            for (int i = 0; i < 256; ++i) l[(size_t) i] = r[(size_t) i] = 0.3f * (rnd.nextFloat() * 2.0f - 1.0f);
            sp.process (l.data(), r.data(), 256);
        }
    };
    ptfx::IrLoader ld;
    const auto waitFor = [&]
    {
        for (int i = 0; i < 2000; ++i) { if (ld.pump (sp)) return true; juce::Thread::sleep (5); }
        return false;
    };
    ptfx::IrLoader::Request rq; rq.sr = sr; rq.B = ptfx::Space::partitionFor (sr); rq.bundledIndex = 2;
    ld.request (rq);
    REQUIRE (waitFor());
    REQUIRE (ld.last().kernel == nullptr); // handed over
    REQUIRE (ld.ownedKernels() == 1);
    feed (1.0);
    REQUIRE (sp.swapCount() == 1);
    rq.bundledIndex = 5;
    ld.request (rq);
    REQUIRE (waitFor());
    feed (1.5);
    REQUIRE (sp.swapCount() == 2);
    ld.pump (sp);
    REQUIRE (ld.ownedKernels() == 1); // the first kernel came back and was freed
    REQUIRE (! ld.busy());
    // rapid requests: the latest wins, nothing is leaked
    for (int i = 0; i < 6; ++i) { rq.bundledIndex = i; ld.request (rq); }
    REQUIRE (waitFor());
    REQUIRE (ld.last().rt60 > 0.5);
    feed (1.5);
    ld.pump (sp);
    REQUIRE (ld.ownedKernels() <= 2);
}

// ---------------------------------------------------------------- Task 20: bundled IRs
namespace
{
constexpr juce::int64 kMiB = 1024 * 1024;

/** One render of all 8 IRs per test run (about 10 s of work), shared by the tests below. */
const juce::File& renderedIrFolder()
{
    static juce::TemporaryFile holder;
    static bool done = false;
    if (! done)
    {
        done = true;
        juce::String err;
        const bool ok = ptfx::tools::renderAll (holder.getFile(), PTFX_VERSION, err);
        INFO (err);
        REQUIRE (ok);
    }
    return holder.getFile();
}

std::vector<std::vector<float>> decodeFlac (const juce::File& f, double& rate, int& channels, int& bits)
{
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (f));
    std::vector<std::vector<float>> out;
    if (rd == nullptr) { rate = 0; channels = 0; bits = 0; return out; }
    rate = rd->sampleRate; channels = (int) rd->numChannels; bits = (int) rd->bitsPerSample;
    juce::AudioBuffer<float> b (channels, (int) rd->lengthInSamples);
    rd->read (&b, 0, (int) rd->lengthInSamples, 0, true, true);
    for (int c = 0; c < channels; ++c) out.emplace_back (b.getReadPointer (c), b.getReadPointer (c) + b.getNumSamples());
    return out;
}
}

TEST_CASE ("RenderIRs: writes 8 FLAC files in space_ir order and a provenance file")
{
    juce::ScopedJuceInitialiser_GUI gui;
    const auto folder = renderedIrFolder();
    for (int i = 0; i < ptfx::kBundledIrCount; ++i)
    {
        const auto& d = ptfx::bundledIrDef (i);
        INFO (d.file);
        REQUIRE (juce::String (d.file).startsWith (juce::String::formatted ("%02d-", i + 1)));
        const auto f = folder.getChildFile (d.file);
        REQUIRE (f.existsAsFile());
        double rate; int ch, bits;
        const auto pcm = decodeFlac (f, rate, ch, bits);
        REQUIRE (rate == 48000.0);
        REQUIRE (ch == 2);
        REQUIRE (bits == 24);
        REQUIRE (pcm[0].size() == (size_t) std::llround (ptfx::bundledIrSeconds (i) * 48000.0));
    }
    const auto prov = folder.getChildFile ("PROVENANCE.txt");
    REQUIRE (prov.existsAsFile());
    const auto text = prov.loadFileAsString();
    REQUIRE (text.contains ("no third-party recordings"));
    REQUIRE (text.contains (PTFX_VERSION));
    REQUIRE (text.contains ("same licence as the plug-in"));
    for (int i = 0; i < ptfx::kBundledIrCount; ++i)
    {
        const auto& d = ptfx::bundledIrDef (i);
        const int at = text.indexOf (d.file);
        INFO (d.file);
        REQUIRE (at >= 0);
        const int next = text.indexOfChar (at, '\n');
        const int end = text.indexOf (next, "\n\n") < 0 ? text.length() : text.indexOf (next, "\n\n");
        const auto block = text.substring (at, end);
        REQUIRE (block.contains (d.plate ? "Engine: Plate" : "Engine: FdnRoom"));
        REQUIRE (block.contains ("Settings:"));
        REQUIRE (block.contains ("Seed:"));
        REQUIRE (block.contains (d.name));
        REQUIRE (block.contains ("Version: " PTFX_VERSION));
    }
}

TEST_CASE ("Bundled IRs: each file is <= 2 MB and all files together <= 8 MB")
{
    juce::ScopedJuceInitialiser_GUI gui;
    const auto folder = renderedIrFolder();
    juce::int64 total = 0;
    for (int i = 0; i < ptfx::kBundledIrCount; ++i)
    {
        const auto f = folder.getChildFile (ptfx::bundledIrDef (i).file);
        REQUIRE (f.existsAsFile());
        const auto sz = f.getSize();
        std::printf ("%s: %lld bytes\n", ptfx::bundledIrDef (i).file, (long long) sz);
        REQUIRE (sz > 0);
        REQUIRE (sz <= 2 * kMiB);
        total += sz;
    }
    const auto prov = folder.getChildFile ("PROVENANCE.txt");
    REQUIRE (prov.existsAsFile());
    total += prov.getSize();
    std::printf ("total with PROVENANCE.txt: %lld bytes\n", (long long) total);
    REQUIRE (total <= 8 * kMiB);
}

TEST_CASE ("Bundled IRs: every bundled file is our own render")
{
    juce::ScopedJuceInitialiser_GUI gui;
    const auto folder = renderedIrFolder();
    for (int i = 0; i < ptfx::kBundledIrCount; ++i)
    {
        const auto& d = ptfx::bundledIrDef (i);
        INFO (d.file);
        double rate; int ch, bits;
        const auto pcm = decodeFlac (folder.getChildFile (d.file), rate, ch, bits);
        REQUIRE (pcm.size() == 2);
        std::vector<float> l, r;
        ptfx::renderBundledIr (i, 48000.0, l, r);
        REQUIRE (pcm[0].size() == l.size());
        double worst = 0.0;
        for (size_t k = 0; k < l.size(); ++k)
            worst = std::max ({ worst, (double) std::fabs (pcm[0][k] - l[k]), (double) std::fabs (pcm[1][k] - r[k]) });
        std::printf ("%s: max difference to a fresh render %.3g (bound %.3g)\n", d.file, worst, 1.5 * std::pow (2.0, -23.0));
        REQUIRE (worst <= 1.5 * std::pow (2.0, -23.0));
    }
}

TEST_CASE ("IrLibrary: loads bundled IRs from the bundle and renders a missing or corrupt one in memory")
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::TemporaryFile copy;
    const auto folder = copy.getFile();
    REQUIRE (renderedIrFolder().copyDirectoryTo (folder));
    ptfx::IrLibrary::setFolderForTests (folder);
    struct Reset { ~Reset() { ptfx::IrLibrary::setFolderForTests ({}); } } reset;
    using Src = ptfx::IrLibrary::Source;

    auto fresh = [] (int i) { std::vector<float> l, r; ptfx::renderBundledIr (i, 48000.0, l, r); return ptfx::irtools::Channels { l, r }; };
    auto same = [] (const ptfx::irtools::Channels& a, const ptfx::irtools::Channels& b)
    {
        if (a.size() != b.size() || a.empty() || a[0].size() != b[0].size()) return false;
        for (size_t c = 0; c < a.size(); ++c)
            for (size_t k = 0; k < a[c].size(); ++k) if (std::fabs (a[c][k] - b[c][k]) > 1.5f * std::pow (2.0f, -23.0f)) return false;
        return true;
    };
    {   // index 3 comes from its file
        const auto r = ptfx::IrLibrary::load (3);
        REQUIRE (r.source == Src::file);
        REQUIRE (r.message.isEmpty());
        REQUIRE (ptfx::IrLibrary::lastSource() == Src::file);
        REQUIRE (same (r.ir, fresh (3)));
    }
    {   // delete file 3: rendered in memory, same sound, the message says so
        REQUIRE (folder.getChildFile (ptfx::bundledIrDef (3).file).deleteFile());
        const auto r = ptfx::IrLibrary::load (3);
        REQUIRE (r.source == Src::rendered);
        REQUIRE (r.message == "IR rendered (bundle file missing)");
        REQUIRE (ptfx::IrLibrary::lastSource() == Src::rendered);
        REQUIRE (ptfx::IrLibrary::lastMessage() == "IR rendered (bundle file missing)");
        REQUIRE (same (r.ir, fresh (3)));
    }
    {   // a truncated file 5: the same fallback
        const auto f = folder.getChildFile (ptfx::bundledIrDef (5).file);
        juce::MemoryBlock all;
        REQUIRE (f.loadFileAsData (all));
        REQUIRE (f.replaceWithData (all.getData(), all.getSize() / 3));
        const auto r = ptfx::IrLibrary::load (5);
        REQUIRE (r.source == Src::rendered);
        REQUIRE (r.message == "IR rendered (bundle file missing)");
        REQUIRE (same (r.ir, fresh (5)));
        // and a file that is not audio at all
        REQUIRE (f.replaceWithText ("not a flac file"));
        REQUIRE (ptfx::IrLibrary::load (5).source == Src::rendered);
    }
    {   // a folder that does not exist: everything is rendered
        ptfx::IrLibrary::setFolderForTests (folder.getChildFile ("nope"));
        REQUIRE (ptfx::IrLibrary::load (0).source == Src::rendered);
        ptfx::IrLibrary::setFolderForTests (folder);
    }
    {   // loading runs on the loader thread only: the audio thread never calls IrLibrary
        ptfx::IrLoader ld;
        ptfx::IrLoader::Request rq; rq.bundledIndex = 4; rq.sr = 48000.0; rq.B = 1024;
        ld.request (rq);
        ptfx::IrLoader::Result res;
        for (int i = 0; i < 4000 && ! ld.takeResult (res); ++i) juce::Thread::sleep (5);
        REQUIRE (res.kernel != nullptr);
        REQUIRE (res.librarySource == Src::file);
        REQUIRE (ptfx::IrLibrary::lastLoadThread() == ld.loaderThreadId());
        REQUIRE (ptfx::IrLibrary::lastLoadThread() != juce::Thread::getCurrentThreadId());
    }
}

// ---------------------------------------------------------------- Task 21: Space in the plug-in
#include "../Source/Params/SpaceParams.h"
#include "../Source/UI/SpaceView.h"

namespace
{
/** Message-thread loop for the Space tests: pumps with a fake clock (25 ms a turn) while 512-sample blocks of quiet noise play, until the knobs, the loader and the engine have settled. */
bool settleSpace (Proc& pr, int maxTurns = 4000)
{
    juce::AudioBuffer<float> b (2, 512);
    juce::Random rnd (5);
    juce::MidiBuffer midi;
    for (int it = 0; it < maxTurns; ++it)
    {
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < 512; ++i) b.setSample (c, i, 0.05f * (rnd.nextFloat() * 2.0f - 1.0f));
        pr.p.processBlock (b, midi);
        pr.spaceNow += 25.0;
        pr.p.pumpSpace (pr.spaceNow);
        if (pr.p.isSpaceSettled()) return true;
        juce::Thread::sleep (2);
    }
    return false;
}

juce::AudioBuffer<float> noiseBuffer (int n, float amp, int seed = 3)
{
    juce::AudioBuffer<float> b (2, n);
    juce::Random rnd (seed);
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < n; ++i) b.setSample (c, i, amp * (rnd.nextFloat() * 2.0f - 1.0f));
    return b;
}

float rmsRange (const juce::AudioBuffer<float>& b, int from, int to)
{
    double e = 0.0;
    for (int i = from; i < to; ++i) e += (double) b.getSample (0, i) * b.getSample (0, i) + (double) b.getSample (1, i) * b.getSample (1, i);
    return (float) std::sqrt (e / (2.0 * std::max (1, to - from)));
}
}

TEST_CASE ("Space: parameters reach the engine")
{
    Proc pr;
    REQUIRE (pr.p.apvts.getParameter ("space_mix") != nullptr);
    const char* ids[17] = { "space_source", "space_ir", "space_pre", "space_size", "space_decay", "space_start", "space_reverse", "space_damp_lo", "space_damp_hi",
                            "space_low", "space_high", "space_width", "space_freeze", "space_duck", "space_in", "space_out", "space_mix" };
    for (auto* id : ids) REQUIRE (pr.p.apvts.getParameter (id) != nullptr);
    auto range = [&] (const char* id) { return dynamic_cast<juce::RangedAudioParameter*> (pr.p.apvts.getParameter (id))->getNormalisableRange(); };
    REQUIRE (range ("space_pre").start == Approx (0.0f)); REQUIRE (range ("space_pre").end == Approx (250.0f));
    REQUIRE (range ("space_size").start == Approx (50.0f)); REQUIRE (range ("space_size").end == Approx (150.0f));
    REQUIRE (range ("space_decay").start == Approx (25.0f)); REQUIRE (range ("space_decay").end == Approx (200.0f));
    REQUIRE (range ("space_start").end == Approx (500.0f));
    REQUIRE (range ("space_damp_lo").start == Approx (50.0f)); REQUIRE (range ("space_damp_lo").end == Approx (200.0f));
    REQUIRE (range ("space_damp_hi").start == Approx (25.0f)); REQUIRE (range ("space_damp_hi").end == Approx (200.0f));
    REQUIRE (range ("space_low").start == Approx (20.0f)); REQUIRE (range ("space_low").end == Approx (1000.0f));
    REQUIRE (range ("space_high").start == Approx (1000.0f)); REQUIRE (range ("space_high").end == Approx (20000.0f));
    REQUIRE (range ("space_width").end == Approx (200.0f));
    auto* ir = dynamic_cast<juce::AudioParameterChoice*> (pr.p.apvts.getParameter ("space_ir"));
    REQUIRE (ir != nullptr);
    REQUIRE (ir->choices.joinIntoString ("|") == "Steel Plate|Gold Foil Plate|Studio Plate A|Studio Plate B|Studio Plate C|Room|Hall|Cathedral");
    auto* src = dynamic_cast<juce::AudioParameterChoice*> (pr.p.apvts.getParameter ("space_source"));
    REQUIRE (src != nullptr);
    REQUIRE (src->choices.joinIntoString ("|") == "Bundled|User file");
    {
        const auto d = ptfx::params::readSpace (pr.p.apvts); // the defaults of the plan's table
        REQUIRE (d.preDelayMs == Approx (0.0f).margin (0.01));
        REQUIRE (d.width == Approx (1.0f).margin (0.002));
        REQUIRE (d.lowCutHz == Approx (20.0f).margin (0.1));
        REQUIRE (d.highCutHz == Approx (20000.0f).margin (1.0));
        REQUIRE (d.duck == Approx (0.0f).margin (0.002));
        REQUIRE (d.inDb == Approx (0.0f).margin (0.01));
        REQUIRE (d.outDb == Approx (0.0f).margin (0.01));
        REQUIRE (d.mix == Approx (0.35f).margin (0.002));
        REQUIRE (! d.freeze);
        const auto sh = ptfx::params::readSpaceShape (pr.p.apvts);
        REQUIRE (sh.startMs == Approx (0.0).margin (0.01));
        REQUIRE (! sh.reverse);
        REQUIRE (sh.size == Approx (1.0).margin (0.002));
        REQUIRE (sh.decay == Approx (1.0).margin (0.002));
        REQUIRE (sh.dampLo == Approx (1.0).margin (0.002));
        REQUIRE (sh.dampHi == Approx (1.0).margin (0.002));
    }
    pr.set ("space_pre", 80.0f); pr.set ("space_size", 120.0f); pr.set ("space_decay", 60.0f); pr.set ("space_start", 40.0f); pr.set ("space_reverse", 1.0f);
    pr.set ("space_damp_lo", 150.0f); pr.set ("space_damp_hi", 50.0f); pr.set ("space_low", 200.0f); pr.set ("space_high", 9000.0f);
    pr.set ("space_width", 150.0f); pr.set ("space_freeze", 1.0f); pr.set ("space_duck", 40.0f); pr.set ("space_in", -6.0f); pr.set ("space_out", 3.0f);
    pr.set ("space_mix", 70.0f);
    const auto t = ptfx::params::readSpace (pr.p.apvts);
    REQUIRE (t.preDelayMs == Approx (80.0f).margin (0.5));
    REQUIRE (t.width == Approx (1.5f).margin (0.005));
    REQUIRE (t.lowCutHz == Approx (200.0f).margin (1.0));
    REQUIRE (t.highCutHz == Approx (9000.0f).margin (5.0));
    REQUIRE (t.duck == Approx (0.4f).margin (0.005));
    REQUIRE (t.inDb == Approx (-6.0f).margin (0.1));
    REQUIRE (t.outDb == Approx (3.0f).margin (0.1));
    REQUIRE (t.mix == Approx (0.7f).margin (0.005));
    REQUIRE (t.freeze);
    const auto sh = ptfx::params::readSpaceShape (pr.p.apvts);
    REQUIRE (sh.size == Approx (1.2).margin (0.005));
    REQUIRE (sh.decay == Approx (0.6).margin (0.005));
    REQUIRE (sh.startMs == Approx (40.0).margin (0.5));
    REQUIRE (sh.reverse);
    REQUIRE (sh.dampLo == Approx (1.5).margin (0.01));
    REQUIRE (sh.dampHi == Approx (0.5).margin (0.01));
    REQUIRE (ptfx::isBuilt (EffectId::space));
}

TEST_CASE ("Space: the knobs reach the running engine (wet tail, Mix 0 is dry only, Pre-Delay moves the onset)")
{
    Proc pr;
    REQUIRE (pr.p.apvts.getParameter ("space_mix") != nullptr);
    pr.set ("effect", 7.0f);
    pr.set ("space_mix", 100.0f);
    REQUIRE (settleSpace (pr));
    REQUIRE (pr.p.getRunningEffect() == EffectId::space);
    REQUIRE (pr.p.getSpaceInfo().serial > 0);
    REQUIRE (pr.p.getSpaceInfo().rt60 > 1.0); // Steel Plate, 2.0 s by its name
    // 0.25 s of noise, then silence: the tail rings on after the input has stopped
    auto in = noiseBuffer (48000 * 3, 0.0f);
    {
        auto burst = noiseBuffer (12000, 0.3f);
        for (int c = 0; c < 2; ++c) in.copyFrom (c, 0, burst, c, 0, 12000);
    }
    auto out = pr.run (in);
    const int lat = pr.p.getLatencySamples();
    REQUIRE (rmsRange (out, lat + 24000, lat + 36000) > 0.003f);
    REQUIRE (allFiniteBuf (out));
    // Mix 0: the dry sound only, delayed by the latency, no tail
    pr.set ("space_mix", 0.0f);
    pr.silence (48000);
    auto dry = pr.run (in);
    REQUIRE (rmsRange (dry, lat + 24000, lat + 36000) < 1.0e-6f);
    REQUIRE (rmsRange (dry, lat + 1000, lat + 9000) > 0.05f);
    // Pre-delay 100 ms moves the first wet sample by 4800 samples
    auto onset = [&] (float preMs)
    {
        pr.set ("space_mix", 100.0f); pr.set ("space_pre", preMs);
        pr.silence (48000 * 2);
        juce::AudioBuffer<float> b (2, 24000);
        b.clear(); b.setSample (0, 0, 1.0f); b.setSample (1, 0, 1.0f);
        const auto o = pr.run (b);
        for (int i = 0; i < 24000; ++i) if (std::fabs (o.getSample (0, i)) > 0.002f) return i;
        return -1;
    };
    const int a = onset (0.0f), b = onset (100.0f);
    INFO ("onsets " << a << " and " << b);
    REQUIRE (a >= 0);
    REQUIRE (b - a == Approx (4800.0).margin (64.0));
}

TEST_CASE ("Space: latency is 1088 at 48 kHz and lines up with the shared latency")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        Proc pr (sr);
        REQUIRE (pr.p.apvts.getParameter ("space_mix") != nullptr);
        REQUIRE (pr.p.apvts.getParameter ("space_mix") != nullptr);
        pr.set ("effect", 7.0f);
        REQUIRE (settleSpace (pr));
        for (int pass = 0; pass < 2; ++pass)
        {
            pr.set ("space_mix", pass == 0 ? 0.0f : 35.0f); // Mix 0, then the default
            pr.silence ((int) sr);
            INFO ("sr " << sr << " pass " << pass);
            REQUIRE (pr.p.getLatencySamples() == ProTunezFXToysProcessor::latencyFor (sr));
            REQUIRE (pr.p.getSpaceEngine().latency() == Space::partitionFor (sr));
            REQUIRE (impulseArrival (pr) == pr.p.getLatencySamples());
        }
    }
}

TEST_CASE ("Space: every bundled IR in the menu plays from the bundle file at 44.1, 48 and 96 kHz")
{
    ptfx::IrLibrary::setFolderForTests (renderedIrFolder());
    struct Reset { ~Reset() { ptfx::IrLibrary::setFolderForTests ({}); } } reset;
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        Proc pr (sr);
        REQUIRE (pr.p.apvts.getParameter ("space_mix") != nullptr);
        REQUIRE (pr.p.apvts.getParameter ("space_mix") != nullptr);
        pr.set ("effect", 7.0f);
        pr.set ("space_mix", 100.0f);
        for (int i = 0; i < 8; ++i)
        {
            pr.set ("space_ir", (float) i);
            INFO ("sr " << sr << " IR " << i);
            REQUIRE (settleSpace (pr));
            const auto& info = pr.p.getSpaceInfo();
            REQUIRE (info.bundledIndex == i);
            REQUIRE (info.source == ptfx::IrLibrary::Source::file);
            REQUIRE (ptfx::IrLibrary::lastSource() == ptfx::IrLibrary::Source::file);
            REQUIRE (info.message.isEmpty());
            REQUIRE (info.rt60 == Approx (ptfx::bundledIrDef (i).rt60).epsilon (0.15)); // within 15 % of its name after resampling
            auto out = pr.run (noiseBuffer (24000, 0.2f));
            REQUIRE (allFiniteBuf (out));
            REQUIRE (peakOf (out) > 0.01f);
        }
    }
}

TEST_CASE ("Space: dragging Size, Decay and Damp rebuilds at most every 500 ms, never allocates on the audio thread and ends on the final value")
{
    Proc pr;
    REQUIRE (pr.p.apvts.getParameter ("space_mix") != nullptr);
    pr.set ("effect", 7.0f);
    pr.set ("space_mix", 100.0f);
    REQUIRE (settleSpace (pr));
    const int swaps0 = pr.p.getSpaceSwaps();
    const int before = pr.p.getSpaceRebuilds();
    auto in = noiseBuffer (960, 0.2f);
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> sub (2, 480);
    tlCountMe = true;
    gOnlyMarked.store (true);
    gAllocs.store (0); // the counter itself works on this thread (a deliberate allocation is seen) ...
    gCountAllocs.store (true);
    { std::vector<int> probe (1000, 1); volatile int sink = probe[500]; (void) sink; }
    gCountAllocs.store (false);
    REQUIRE (gAllocs.load() >= 1);
    {   // ... and does not see the loader thread: a thread that is not marked allocates freely
        std::thread other ([] { std::vector<int> probe (1000, 1); volatile int sink = probe[500]; (void) sink; });
        gCountAllocs.store (true);
        other.join();
        gCountAllocs.store (false);
    }
    REQUIRE (gAllocs.load() == 1);
    gAllocs.store (0);
    long counted = 0;
    // 3 s of dragging on the fake clock: a step every 20 ms, Size 50 -> 150 %, Decay 200 -> 50 %, High Damp 25 -> 100 %
    for (int step = 0; step < 150; ++step)
    {
        const float t = (float) step / 149.0f;
        pr.set ("space_size", 50.0f + 100.0f * t);
        pr.set ("space_decay", 200.0f - 150.0f * t);
        pr.set ("space_damp_hi", 25.0f + 75.0f * t);
        pr.spaceNow += 20.0;
        pr.p.pumpSpace (pr.spaceNow);
        for (int half = 0; half < 2; ++half)
        {
            sub.copyFrom (0, 0, in, 0, half * 480, 480);
            sub.copyFrom (1, 0, in, 1, half * 480, 480);
            gCountAllocs.store (true);
            pr.p.processBlock (sub, midi);
            gCountAllocs.store (false);
            ++counted;
        }
        juce::Thread::sleep (3); // the loader thread works in real time
    }
    gOnlyMarked.store (false);
    tlCountMe = false;
    const int rebuilds = pr.p.getSpaceRebuilds() - before;
    INFO ("rebuilds " << rebuilds << " in 3.0 s, blocks " << counted << ", loader swaps so far " << (pr.p.getSpaceSwaps() - swaps0));
    REQUIRE (rebuilds >= 2);                 // it does follow the knobs
    REQUIRE (rebuilds <= 7);                 // one request every 500 ms at most (the plan allowed 10 a second)
    REQUIRE (gAllocs.load() == 0);
    // it ends on the final value: the last request carries the final knobs and the engine has taken that kernel
    REQUIRE (settleSpace (pr));
    const auto& info = pr.p.getSpaceInfo();
    REQUIRE (info.shape.size == Approx (1.5).margin (0.005));
    REQUIRE (info.shape.decay == Approx (0.5).margin (0.005));
    REQUIRE (info.shape.dampHi == Approx (1.0).margin (0.005));
    ptfx::IrLoader::Request rq;
    rq.sr = 48000.0; rq.B = Space::partitionFor (48000.0); rq.shape = ptfx::params::readSpaceShape (pr.p.apvts);
    REQUIRE (ptfx::IrLoader::load (rq).rt60 == Approx (info.rt60).epsilon (1.0e-6));
    REQUIRE (pr.p.getSpaceSwaps() > swaps0);
    REQUIRE (! pr.p.getSpaceEngine().busy());
    REQUIRE (pr.p.getSpaceOwnedKernels() <= 2);
}

TEST_CASE ("Space: every factory preset loads from the bundled IRs and plays finite")
{
    Proc pr;
    REQUIRE (pr.p.apvts.getParameter ("space_mix") != nullptr);
    pr.set ("effect", 7.0f);
    const auto& list = factoryPresets (EffectId::space);
    REQUIRE (list.size() == 10);
    int found = 0;
    for (auto* name : { "Steel Plate Vocal", "Gold Foil Snare", "Small Room Voice", "Hall Choir", "Cathedral Pad", "Reverse Plate Swell" })
        for (const auto& fp : list) if (juce::String (fp.name) == name) ++found;
    REQUIRE (found == 6);
    pr.p.setSpaceIrPath ("/tmp/leftover.wav");
    for (const auto& fp : list)
    {
        pr.p.presets.load (EffectId::space, fp.category, fp.name);
        INFO (fp.name);
        REQUIRE (pr.get ("effect") == Approx (7.0f)); // loading never changes the menu
        REQUIRE (pr.get ("space_source") == Approx (0.0f)); // bundled IRs only
        REQUIRE (pr.p.getSpaceIrPath().isEmpty());
        REQUIRE (settleSpace (pr));
        REQUIRE (pr.p.getSpaceInfo().source != ptfx::IrLibrary::Source::none);
        REQUIRE (pr.p.getSpaceInfo().bundledIndex == (int) std::lround (pr.get ("space_ir")));
        auto out = pr.run (noiseBuffer (48000, 0.3f));
        REQUIRE (allFiniteBuf (out));
        REQUIRE (peakOf (out) < 4.0f);
        REQUIRE (peakOf (out) > 0.01f);
        pr.p.setSpaceIrPath ("/tmp/leftover.wav");
    }
}

TEST_CASE ("Space: a session with a user IR restores it; a missing file says so and plays the first bundled IR")
{
    juce::TemporaryFile dir;
    REQUIRE (dir.getFile().createDirectory());
    const auto wav = dir.getFile().getChildFile ("My Hall.wav");
    writeTestIr (wav, 44100.0, 2, 1.0);
    juce::MemoryBlock blob;
    {
        Proc a;
        REQUIRE (a.p.apvts.getParameter ("space_mix") != nullptr);
        a.set ("effect", 7.0f);
        a.set ("space_source", 1.0f);
        a.p.setSpaceIrPath (wav.getFullPathName());
        REQUIRE (settleSpace (a));
        const auto& info = a.p.getSpaceInfo();
        REQUIRE (info.user);
        REQUIRE (info.fileName == "My Hall.wav");
        REQUIRE (! info.missing);
        REQUIRE (info.rt60 > 0.2);
        REQUIRE (info.rt60 < 1.0);
        a.p.getStateInformation (blob);
    }
    {
        Proc b;
        REQUIRE (b.p.apvts.getParameter ("space_mix") != nullptr);
        b.p.setStateInformation (blob.getData(), (int) blob.getSize());
        REQUIRE (b.get ("effect") == Approx (7.0f));
        REQUIRE (settleSpace (b));
        REQUIRE (b.p.getSpaceInfo().user);
        REQUIRE (b.p.getSpaceInfo().fileName == "My Hall.wav");
        REQUIRE (b.p.getSpaceInfo().rt60 > 0.2);
        ui::SpaceView v (b.p);
        v.setBounds (0, 0, 972, 518);
        REQUIRE (v.fileText() == "My Hall.wav");
        REQUIRE (! v.fileTextIsError());
        // the file goes away: the next rebuild falls back to Steel Plate and the screen says so in red
        REQUIRE (wav.deleteFile());
        b.set ("space_size", 90.0f); // any rebuild
        REQUIRE (settleSpace (b));
        const auto& info = b.p.getSpaceInfo();
        REQUIRE (info.missing);
        REQUIRE (info.fallback);
        REQUIRE (info.message.contains ("IR missing: My Hall.wav"));
        REQUIRE (info.rt60 > 1.0);
        REQUIRE (v.fileText() == "IR missing: My Hall.wav");
        REQUIRE (v.fileTextIsError());
        auto out = b.run (noiseBuffer (24000, 0.2f));
        REQUIRE (allFiniteBuf (out));
    }
}

TEST_CASE ("Space: the screen is the Space view, draws the IR and its Start marker drives space_start")
{
    Proc pr;
    REQUIRE (pr.p.apvts.getParameter ("space_mix") != nullptr);
    pr.set ("effect", 7.0f);
    REQUIRE (settleSpace (pr));
    auto view = ui::makeView (EffectId::space, pr.p);
    REQUIRE (dynamic_cast<ui::SpaceView*> (view.get()) != nullptr);
    auto* v = dynamic_cast<ui::SpaceView*> (view.get());
    v->setBounds (0, 0, 972, 518);
    REQUIRE (pr.p.getSpaceInfo().envDb.size() == (size_t) ProTunezFXToysProcessor::kEnvPoints);
    const auto area = v->irArea();
    REQUIRE (area.getWidth() > 500);
    REQUIRE (v->startMarkerX() == Approx ((float) area.getX() + 8.0f).margin (1.0)); // the picture has an 8 px inset
    v->setStartFromX ((float) area.getX() + 0.25f * (float) area.getWidth());
    const float s1 = pr.get ("space_start");
    REQUIRE (s1 > 0.0f);
    REQUIRE (s1 <= 500.0f);
    v->setStartFromX ((float) area.getX() + 0.5f * (float) area.getWidth());
    REQUIRE (pr.get ("space_start") >= s1);
    REQUIRE (v->startMarkerX() > (float) area.getX());
    v->setStartFromX ((float) area.getX() - 50.0f); // dragged past the left edge: clamps to 0
    REQUIRE (pr.get ("space_start") == Approx (0.0f));
    auto img = v->createComponentSnapshot (v->getLocalBounds(), true, 1.0f); // paints without trouble
    REQUIRE (img.isValid());
}

TEST_CASE ("Space: a sample-rate change rebuilds the kernel for the new rate and frees the old ones")
{
    Proc pr;
    REQUIRE (pr.p.apvts.getParameter ("space_mix") != nullptr);
    pr.set ("effect", 7.0f);
    pr.set ("space_mix", 100.0f);
    REQUIRE (settleSpace (pr));
    const int len48 = pr.p.getSpaceInfo().length;
    pr.p.setPlayConfigDetails (2, 2, 96000.0, 512);
    pr.p.prepareToPlay (96000.0, 512);
    REQUIRE (pr.p.getSpaceOwnedKernels() == 0); // the 48 kHz kernel is gone with the old rate
    REQUIRE (settleSpace (pr));
    REQUIRE (pr.p.getSpaceInfo().length == Approx (2.0 * len48).epsilon (0.01));
    REQUIRE (pr.p.getSpaceOwnedKernels() == 1);
    auto out = pr.run (noiseBuffer (48000, 0.2f));
    REQUIRE (allFiniteBuf (out));
    REQUIRE (peakOf (out) > 0.01f);
    REQUIRE (pr.p.getLatencySamples() == ProTunezFXToysProcessor::latencyFor (96000.0));
}

TEST_CASE ("Space: closing the plug-in while a rebuild is under way is safe")
{
    for (int k = 0; k < 3; ++k)
    {
        Proc pr;
        REQUIRE (pr.p.apvts.getParameter ("space_mix") != nullptr);
        pr.set ("effect", 7.0f);
        pr.p.pumpSpace (pr.spaceNow);
        pr.run (noiseBuffer (4800, 0.2f));
        pr.set ("space_decay", 150.0f - 20.0f * (float) k);
        pr.spaceNow += 1000.0;
        pr.p.pumpSpace (pr.spaceNow); // a request may still be running when pr goes out of scope
    }
    SUCCEED();
}

// ---------------------------------------------------------------- Task 22: whole-bundle guards

namespace
{
const char* const kMixIds[] = { "heat_mix", "echo_mix", "plate_mix", "morph_mix", "tune_mix", "freeze_mix", "crystal_mix", "space_mix" };

/** A voice-like test signal: 8 harmonics of 180 Hz with a slow amplitude wobble, both channels. */
juce::AudioBuffer<float> voiceLikeBuffer (double sr, int n, float amp)
{
    juce::AudioBuffer<float> b (2, n);
    for (int i = 0; i < n; ++i)
    {
        double v = 0.0;
        for (int h = 1; h <= 8; ++h) v += std::sin (2.0 * 3.14159265358979 * 180.0 * h * i / sr) / h;
        const float s = amp * (float) (v * (0.75 + 0.25 * std::sin (2.0 * 3.14159265358979 * 3.0 * i / sr)));
        b.setSample (0, i, s); b.setSample (1, i, s);
    }
    return b;
}

using BlockHook = std::function<void (long long)>; // called before each block with the running sample count

void runBlocks (Proc& pr, juce::AudioBuffer<float>& buf, juce::MidiBuffer first, long long& pos, const BlockHook& hook)
{
    juce::MidiBuffer empty;
    for (int i = 0; i < buf.getNumSamples(); i += 512)
    {
        const int n = std::min (512, buf.getNumSamples() - i);
        if (hook) hook (pos);
        juce::AudioBuffer<float> sub (buf.getArrayOfWritePointers(), 2, i, n);
        pr.p.processBlock (sub, i == 0 ? first : empty);
        pos += n;
    }
}

double bestRunMs (Proc& pr, const juce::AudioBuffer<float>& in, const juce::MidiBuffer& firstMidi, int runs, long long& pos, const BlockHook& hook, std::vector<double>* all)
{
    double best = 1e9;
    for (int r = 0; r < runs; ++r)
    {
        auto buf = in;
        const auto t0 = std::chrono::steady_clock::now();
        runBlocks (pr, buf, r == 0 ? firstMidi : juce::MidiBuffer(), pos, hook);
        const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
        if (all) all->push_back (ms);
        best = std::min (best, ms);
    }
    return best;
}
} // namespace

TEST_CASE ("All 10 effects report the shared latency and line up at 44.1, 48 and 96 kHz")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        Proc pr (sr);
        for (const char* id : kMixIds) pr.set (id, 0.0f);
        const int lat = ProTunezFXToysProcessor::latencyFor (sr);
        for (int e = 0; e < 10; ++e) // 4 and 5 (Wider, Filter) are the padded pass-through
        {
            pr.set ("effect", (float) e);
            pr.silence ((int) sr);
            INFO ("sr " << sr << " effect " << e);
            REQUIRE (pr.p.getLatencySamples() == lat);
            REQUIRE (impulseArrival (pr) == lat);
        }
        if (sr == 48000.0) REQUIRE (lat == 1088);
    }
}

TEST_CASE ("Every built effect at its worst setting stays under 250 ms per second at 48 kHz")
{
    const double limit = std::getenv ("CI") ? 500.0 : 250.0;
    const auto in = voiceLikeBuffer (48000.0, 48000, 0.3f);
    juce::MidiBuffer none;
    struct Case { const char* name; double ms; };
    std::vector<Case> results;

    auto timeIt = [&] (const char* name, Proc& pr, const juce::MidiBuffer& midi = {}, const BlockHook& hook = {})
    {
        long long pos = 0;
        auto warm = voiceLikeBuffer (48000.0, 9600, 0.3f); // settle: engines warm up, smoothers arrive
        runBlocks (pr, warm, {}, pos, hook);
        std::vector<double> all;
        const double ms = bestRunMs (pr, in, midi, 3, pos, hook, &all);
        std::printf ("CPU %-34s best %6.1f ms (runs %.1f %.1f %.1f), limit %.0f\n", name, ms, all[0], all[1], all[2], limit);
        results.push_back ({ name, ms });
        INFO (name);
        REQUIRE (ms < limit);
    };

    { // Heat: Punish, Drive 10, every style
        for (int style : { 0, 4 })
        {
            Proc pr;
            pr.set ("effect", 0.0f); pr.set ("heat_style", (float) style); pr.set ("heat_drive", 10.0f); pr.set ("heat_punish", 1.0f); pr.set ("heat_mix", 100.0f);
            timeIt (style == 0 ? "Heat A Drive 10 Punish" : "Heat P Drive 10 Punish", pr);
        }
    }
    for (int engine = 0; engine < 8; ++engine) // Echo, every engine
    {
        Proc pr;
        pr.set ("effect", 1.0f); pr.set ("echo_x_engine", (float) engine); pr.set ("echo_time", 250.0f); pr.set ("echo_fb", 90.0f);
        pr.set ("echo_sat", 60.0f); pr.set ("echo_mix", 60.0f);
        pr.set ("echo_x_pitch", 7.0f); pr.set ("echo_x_shift", 120.0f);
        const std::string name = "Echo engine " + std::to_string (engine);
        timeIt (name.c_str(), pr);
    }
    {
        Proc pr;
        pr.set ("effect", 2.0f); pr.set ("plate_decay", 100.0f); pr.set ("plate_mod", 100.0f); pr.set ("plate_mix", 100.0f);
        timeIt ("Plate", pr);
    }
    {
        Proc pr; // Voice Morph, Robot with four MIDI keys
        pr.set ("effect", 3.0f); pr.set ("morph_mode", 2.0f); pr.set ("morph_midi", 1.0f); pr.set ("morph_formant", 3.0f); pr.set ("morph_mix", 100.0f);
        juce::MidiBuffer m;
        for (int k : { 60, 64, 67, 71 }) m.addEvent (juce::MidiMessage::noteOn (1, k, (juce::uint8) 100), 0);
        timeIt ("Voice Morph Robot, 4 keys", pr, m);
    }
    {
        Proc pr; // Crystal Echo: the worst setting of Task 16
        pr.set ("effect", 6.0f); pr.set ("crystal_density", 8.0f); pr.set ("crystal_splice", 30.0f); pr.set ("crystal_pitch", 2400.0f);
        pr.set ("crystal_spray", 500.0f); pr.set ("crystal_recycle", 90.0f); pr.set ("crystal_dir", 2.0f); pr.set ("crystal_quant", 1.0f); pr.set ("crystal_mix", 100.0f);
        timeIt ("Crystal Echo", pr);
    }
    {
        Proc pr; // Space: the longest bundled IR, Reverse, Freeze, full mix
        pr.set ("effect", 7.0f); pr.set ("space_mix", 100.0f); pr.set ("space_decay", 200.0f); pr.set ("space_size", 150.0f);
        pr.set ("space_reverse", 1.0f); pr.set ("space_freeze", 1.0f);
        pr.p.pumpSpace (pr.spaceNow);
        REQUIRE (settleSpace (pr));
        timeIt ("Space (reverse, freeze, long)", pr);
    }
    {
        Proc pr; // Tune: lead + 4 voices, Throat 120 %, Graph playback over three notes
        pr.set ("effect", 8.0f); pr.set ("tune_mix", 100.0f); pr.set ("tune_throat", 120.0f); pr.set ("tune_mode", 1.0f);
        for (int k = 1; k <= 4; ++k) pr.set (("tune_h" + std::to_string (k) + "_on").c_str(), 1.0f);
        std::vector<ptfx::GraphNote> notes;
        for (int i = 0; i < 3; ++i) notes.push_back ({ 2000000 + 14000LL * i, 2000000 + 14000LL * i + 12000, 54.0f, 56.0f + (float) i, 20.0f, 0.5f });
        pr.p.setGraph (notes, {});
        FakePlayHead head;
        pr.p.setPlayHead (&head);
        juce::AudioPlayHead::PositionInfo info;
        timeIt ("Tune lead + 4 voices, Graph", pr, {}, [&] (long long p)
        {
            info.setTimeInSamples (2000000 + p); info.setIsPlaying (true); info.setBpm (120.0);
            head.pos = info;
        });
        pr.p.setPlayHead (nullptr);
    }
    {
        Proc pr; // Freeze: hold + 1/64 stutter, 32 repeats, Drift 100 %
        pr.set ("effect", 9.0f); pr.set ("freeze_drift", 100.0f); pr.set ("freeze_on", 1.0f); pr.set ("freeze_mix", 100.0f);
        pr.set ("freeze_st_on", 1.0f); pr.set ("freeze_st_note", 6.0f); pr.set ("freeze_st_repeats", 32.0f); pr.set ("freeze_st_pitch", -24.0f);
        pr.set ("freeze_st_trig", 1.0f); // every bar, at 480 BPM a bar is 0.5 s: 32 repeats of 1/64 (1 s) are running all the time
        FakePlayHead head;
        pr.p.setPlayHead (&head);
        juce::AudioPlayHead::PositionInfo info;
        timeIt ("Freeze hold + stutter", pr, {}, [&] (long long p)
        {
            info.setTimeInSamples (p); info.setIsPlaying (true); info.setBpm (480.0);
            info.setPpqPosition ((double) p / 48000.0 * 8.0);
            head.pos = info;
        });
        pr.p.setPlayHead (nullptr);
    }
    REQUIRE (results.size() == 2 + 8 + 6);
}

TEST_CASE ("Switching between all 10 menu entries holds silence through the latency and fades in without a click")
{
    constexpr int total = 36000, switchAt = 12000;
    const auto src = voiceLikeBuffer (48000.0, total, 0.3f);
    auto maxStep = [] (const juce::AudioBuffer<float>& b, int from)
    {
        float s = 0.0f;
        for (int i = from; i < b.getNumSamples(); ++i) s = std::max (s, std::fabs (b.getSample (0, i) - b.getSample (0, i - 1)));
        return s;
    };
    Proc pr;
    for (const char* id : kMixIds) pr.set (id, 50.0f); // dry sound stays in the output, so exact zeros mean the hold
    const int lat = pr.p.getLatencySamples();

    auto runWith = [&] (int from, int to) // from == to: no switch
    {
        pr.set ("effect", (float) from);
        auto in = src;
        juce::MidiBuffer midi;
        for (int i = 0; i < total; i += 512)
        {
            const int n = std::min (512, total - i);
            if (from != to && i <= switchAt && switchAt < i + 512) pr.set ("effect", (float) to);
            juce::AudioBuffer<float> sub (in.getArrayOfWritePointers(), 2, i, n);
            pr.p.processBlock (sub, midi);
            pr.spaceNow += 10.0;
            pr.p.pumpSpace (pr.spaceNow); // the message-thread timer of a host (Space loads its IR through it)
        }
        return in;
    };

    float ref[10];
    for (int e = 0; e < 10; ++e) { auto o = runWith (e, e); ref[e] = maxStep (o, 6000); REQUIRE (peakOf (o) > 0.0f); }

    int pairs = 0;
    for (int a = 0; a < 10; ++a)
        for (int b = 0; b < 10; ++b)
        {
            if (a == b) continue;
            runWith (a, a); // settle A
            auto out = runWith (a, b);
            int swap = -1;
            for (int i = switchAt; i < total && swap < 0; ++i) if (out.getSample (0, i) == 0.0f) swap = i;
            INFO ("from " << a << " to " << b << " swap at " << swap);
            REQUIRE (swap > 0);
            REQUIRE (swap < switchAt + 1024);
            for (int i = swap; i <= swap + lat; ++i) REQUIRE (std::fabs (out.getSample (0, i)) < 1e-4f);
            REQUIRE (allFiniteBuf (out));
            const float bound = 2.0f * std::max (ref[a], ref[b]) + 0.01f;
            const float got = maxStep (out, 6000);
            INFO ("max step " << got << " bound " << bound);
            REQUIRE (got < bound);
            ++pairs;
        }
    REQUIRE (pairs == 90);
}
