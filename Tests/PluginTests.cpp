// Tests that need JUCE: presets, A/B, revert. Uses the real parameter layout.
#include "../Source/Params/Layout.h"
#include "../Source/PresetManager.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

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
    for (auto e : { EffectId::heat, EffectId::echo, EffectId::plate, EffectId::morph })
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

namespace
{
struct Proc
{
    juce::ScopedJuceInitialiser_GUI gui;
    ProTunezFXToysProcessor p;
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
    for (int e : { 0, 1, 2, 3, 4 }) // 4 = Wider, not built yet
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
