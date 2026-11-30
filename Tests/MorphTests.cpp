// Tests for the Voice Morph engine (pitch, formant, quantize, robot, drive, MIDI). No JUCE needed.
#include "../Source/DSP/Analog.h"
#include "../Source/DSP/Envelope.h"
#include "../Source/DSP/Fft.h"
#include "../Source/DSP/Morph.h"
#include "../Source/DSP/Vocoder.h"
#include "../Source/DSP/VoiceCore.h"
#include "TestSignals.h"
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <functional>
#include <vector>

using namespace ptfx;
using namespace ptfx::test;
using Catch::Approx;

namespace
{
constexpr double kSr = 48000.0;

Morph::Params morphP() { return Morph::Params {}; }

Stereo through (Morph::Params p, Stereo in, double sr = kSr)
{
    Morph m;
    m.setParams (p);
    m.prepare (sr, kBlock);
    run (m, in);
    return in;
}

size_t at (double seconds, double sr = kSr) { return (size_t) (seconds * sr); }
} // namespace

TEST_CASE ("Morph: the pitch detector finds 80 Hz to 1 kHz within 0.3 % at 44.1, 48 and 96 kHz and calls noise unvoiced")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        const int n = (int) (0.5 * sr);
        for (float hz : { 80.0f, 150.0f, 440.0f, 1000.0f })
        {
            Morph::PitchDetector det;
            det.prepare (sr);
            const auto s = sineFs (n, hz, 0.3f, sr);
            for (float x : s.l) det.push (x);
            INFO ("sr " << sr << " hz " << hz);
            REQUIRE (det.voiced());
            REQUIRE ((float) (sr / det.periodSamples()) == Approx (hz).epsilon (0.003));
        }
        Morph::PitchDetector det;
        det.prepare (sr);
        for (float x : whiteFs (n, 0.3f, sr).l) det.push (x);
        INFO ("noise at sr " << sr);
        REQUIRE_FALSE (det.voiced());
        for (float x : sineFs (n, 220.0f, 0.3f, sr).l) det.push (x);
        REQUIRE (det.voiced());
        for (int i = 0; i < n; ++i) det.push (0.0f);
        REQUIRE_FALSE (det.voiced());
    }
}

TEST_CASE ("Morph: snapToScale picks the nearest note of the key and scale")
{
    using S = Morph::Scale;
    REQUIRE (Morph::snapToScale (61.3f, 0, S::chromatic) == 61);
    REQUIRE (Morph::snapToScale (61.5f, 0, S::chromatic) == 62);  // ties go up
    REQUIRE (Morph::snapToScale (61.3f, 0, S::major) == 62);
    REQUIRE (Morph::snapToScale (61.3f, 2, S::major) == 61);
    REQUIRE (Morph::snapToScale (61.3f, 0, S::pentatonic) == 62); // C D E G A
    REQUIRE (Morph::snapToScale (61.3f, 0, S::blues) == 60);      // C Eb F Gb G Bb
    REQUIRE (Morph::snapToScale (61.3f, 0, S::minor) == 62);      // C D Eb F G Ab Bb
    REQUIRE (Morph::snapToScale (63.3f, 0, S::wholeTone) == 64);  // C D E F# G# A#
    REQUIRE (Morph::snapToScale (60.2f, 11, S::major) == 61);
    REQUIRE (Morph::snapToScale (63.3f, 0, S::major) == 64);

    const std::vector<std::vector<int>> intervals {
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 }, { 0, 2, 4, 5, 7, 9, 11 }, { 0, 2, 3, 5, 7, 8, 10 },
        { 0, 2, 4, 7, 9 },                         { 0, 3, 5, 6, 7, 10 },    { 0, 2, 4, 6, 8, 10 } };
    REQUIRE ((int) intervals.size() == Morph::kNumScales);
    for (int sc = 0; sc < Morph::kNumScales; ++sc)
        for (int key = 0; key < 12; ++key)
            for (float m = 48.0f; m < 84.0f; m += 0.37f)
            {
                const int n = Morph::snapToScale (m, key, (S) sc);
                const int pc = ((n - key) % 12 + 12) % 12;
                INFO ("scale " << sc << " key " << key << " midi " << m << " -> " << n);
                REQUIRE (std::find (intervals[(size_t) sc].begin(), intervals[(size_t) sc].end(), pc) != intervals[(size_t) sc].end());
                REQUIRE (std::fabs ((float) n - m) <= 3.0f);
            }
    for (int i = 0; i < Morph::kNumScales; ++i) REQUIRE (std::string (Morph::scaleName (i)).size() > 2);
}

TEST_CASE ("Morph: +12 and -12 semitones move a 440 Hz sine to 880 and 220 Hz")
{
    const auto in = sineFs (96000, 440.0f, 0.3f, kSr);
    for (float st : { 12.0f, -12.0f })
    {
        auto p = morphP();
        p.link = true;
        p.pitch = st;
        const auto out = through (p, in);
        INFO ("pitch " << st);
        REQUIRE (zeroCrossHz (out.l, at (0.5), at (1.5), kSr) == Approx (st > 0 ? 880.0f : 220.0f).epsilon (0.01));
        REQUIRE (std::fabs (gainToDb (rms (out.l, at (0.5), at (1.5)) / rms (in.l, at (0.5), at (1.5)))) <= 1.5f);
    }
}

TEST_CASE ("Morph: with Link off, Pitch moves a voice-like tone and keeps its formants")
{
    const auto in = vowel (96000, 150.0f, kSr);
    auto p = morphP();
    p.pitch = 12.0f;
    const auto out = through (p, in);
    REQUIRE (yinHz (out.l, at (0.5), at (1.5), kSr) == Approx (300.0f).epsilon (0.01));
    const float cIn = harmonicCentroid (in.l, 150.0f, at (0.5), at (1.5), kSr);
    const float cOut = harmonicCentroid (out.l, 300.0f, at (0.5), at (1.5), kSr);
    INFO ("centroid in " << cIn << " out " << cOut);
    REQUIRE (cOut == Approx (cIn).epsilon (0.15));
}

TEST_CASE ("Morph: Formant moves the formants and leaves the pitch unchanged")
{
    const auto in = vowel (96000, 150.0f, kSr);
    const float cIn = harmonicCentroid (in.l, 150.0f, at (0.5), at (1.5), kSr);
    auto up = morphP(), down = morphP();
    up.formant = 6.0f;
    down.formant = -6.0f;
    const auto outUp = through (up, in), outDown = through (down, in);
    REQUIRE (yinHz (outUp.l, at (0.5), at (1.5), kSr) == Approx (150.0f).epsilon (0.01));
    REQUIRE (yinHz (outDown.l, at (0.5), at (1.5), kSr) == Approx (150.0f).epsilon (0.01));
    const float cUp = harmonicCentroid (outUp.l, 150.0f, at (0.5), at (1.5), kSr);
    const float cDown = harmonicCentroid (outDown.l, 150.0f, at (0.5), at (1.5), kSr);
    INFO ("centroid in " << cIn << " +6 " << cUp << " -6 " << cDown);
    REQUIRE (cUp > 1.2f * cIn);
    REQUIRE (cDown < 0.85f * cIn);
}

TEST_CASE ("Morph: Link makes Formant follow Pitch")
{
    const auto in = vowel (96000, 150.0f, kSr);
    const float cIn = harmonicCentroid (in.l, 150.0f, at (0.5), at (1.5), kSr);
    const float target = 150.0f * std::pow (2.0f, 7.0f / 12.0f);
    auto p = morphP();
    p.pitch = 7.0f;
    for (bool link : { true, false })
    {
        p.link = link;
        const auto out = through (p, in);
        const float f0 = yinHz (out.l, at (0.5), at (1.5), kSr);
        INFO ("link " << link << " f0 " << f0);
        REQUIRE (f0 == Approx (target).epsilon (0.01));
        const float c = harmonicCentroid (out.l, f0, at (0.5), at (1.5), kSr);
        INFO ("centroid in " << cIn << " out " << c);
        if (link) REQUIRE (c > 1.3f * cIn);
        else REQUIRE (c == Approx (cIn).epsilon (0.15));
    }
}

TEST_CASE ("Morph: Quantize snaps to the nearest note of the chosen key and scale")
{
    struct Case { float inHz; int key; Morph::Scale scale; float pitch; float outHz; };
    const std::vector<Case> cases {
        { 450.0f, 0, Morph::Scale::chromatic, 0.0f, 440.00f },
        { 282.0f, 0, Morph::Scale::chromatic, 0.0f, 277.18f },
        { 282.0f, 0, Morph::Scale::major, 0.0f, 293.66f },
        { 282.0f, 2, Morph::Scale::major, 0.0f, 277.18f },
        { 282.0f, 0, Morph::Scale::blues, 0.0f, 261.63f },
        { 282.0f, 0, Morph::Scale::major, 2.0f, 329.63f },
    };
    for (const auto& c : cases)
    {
        auto p = morphP();
        p.mode = Morph::Mode::quantize;
        p.link = true;
        p.key = c.key;
        p.scale = c.scale;
        p.pitch = c.pitch;
        const auto out = through (p, sineFs (96000, c.inHz, 0.3f, kSr));
        INFO ("in " << c.inHz << " key " << c.key << " scale " << (int) c.scale << " pitch " << c.pitch);
        REQUIRE (zeroCrossHz (out.l, at (0.5), at (1.5), kSr) == Approx (c.outHz).epsilon (0.01));
    }
}

TEST_CASE ("Morph: Robot holds the voice on C5, moved by Pitch")
{
    auto p = morphP();
    p.mode = Morph::Mode::robot;
    p.link = true;
    for (float hz : { 330.0f, 392.0f })
        REQUIRE (zeroCrossHz (through (p, sineFs (96000, hz, 0.3f, kSr)).l, at (0.5), at (1.5), kSr) == Approx (523.25f).epsilon (0.01));
    p.pitch = -12.0f;
    REQUIRE (zeroCrossHz (through (p, sineFs (96000, 330.0f, 0.3f, kSr)).l, at (0.5), at (1.5), kSr) == Approx (261.63f).epsilon (0.01));
}

TEST_CASE ("Morph: MIDI notes play intervals in Transpose and set the note in Robot")
{
    {
        auto p = morphP();
        p.link = true;
        p.midi = true;
        Morph m;
        m.setParams (p);
        m.prepare (kSr, kBlock);
        m.noteOn (67);
        REQUIRE (m.currentNote() == 67);
        auto s = sineFs (144000, 440.0f, 0.3f, kSr);
        run (m, s, [&] (size_t i) { if (i >= at (1.5) && m.currentNote() >= 0) m.noteOff (67); });
        REQUIRE (m.currentNote() == -1);
        REQUIRE (zeroCrossHz (s.l, at (0.5), at (1.5), kSr) == Approx (659.26f).epsilon (0.01));
        REQUIRE (zeroCrossHz (s.l, at (2.5), at (3.0), kSr) == Approx (440.0f).epsilon (0.01));
    }
    for (bool midi : { true, false })
    {
        auto p = morphP();
        p.link = true;
        p.mode = Morph::Mode::robot;
        p.midi = midi;
        Morph m;
        m.setParams (p);
        m.prepare (kSr, kBlock);
        m.noteOn (60);
        auto s = sineFs (96000, 330.0f, 0.3f, kSr);
        run (m, s);
        INFO ("midi " << midi);
        REQUIRE (zeroCrossHz (s.l, at (0.5), at (1.5), kSr) == Approx (midi ? 261.63f : 523.25f).epsilon (0.01));
    }
}

TEST_CASE ("Morph: latency is 20 ms of look-ahead plus the formant filter delay")
{
    REQUIRE (Morph::latencyFor (44100.0) == 1010);
    REQUIRE (Morph::latencyFor (48000.0) == 1088);
    REQUIRE (Morph::latencyFor (88200.0) == 2020);
    REQUIRE (Morph::latencyFor (96000.0) == 2176);
    REQUIRE (Morph::latencyFor (192000.0) == 4352);
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        Morph m;
        m.prepare (sr, kBlock);
        REQUIRE (m.latency() == Morph::latencyFor (sr));
    }
}

TEST_CASE ("Morph: Transpose 0 with Formant 0 is transparent, delayed by latency()")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        const int n = (int) sr;
        const int lat = Morph::latencyFor (sr);
        auto in = vowel (n, 150.0f, sr);
        const auto tone = sineFs (n, 1000.0f, 0.1f, sr);
        for (int i = 0; i < n; ++i) in.l[(size_t) i] += tone.l[(size_t) i], in.r[(size_t) i] = in.l[(size_t) i];
        const auto out = through (morphP(), in, sr);
        OnePoleHP hp;
        hp.setCutoff (10.0f, sr);
        float worst = 0.0f;
        for (int i = 0; i + lat < n; ++i)
        {
            const float ref = hp.process (in.l[(size_t) i]);
            worst = std::max ({ worst, std::fabs (out.l[(size_t) i + (size_t) lat] - ref), std::fabs (out.r[(size_t) i + (size_t) lat] - ref) });
        }
        INFO ("sr " << sr << " latency " << lat << " worst " << worst);
        REQUIRE (worst < 1e-6f);

        Stereo imp (n);
        imp.l[1000] = imp.r[1000] = 1.0f;
        const auto io = through (morphP(), imp, sr);
        size_t pkAt = 0;
        for (size_t i = 0; i < io.l.size(); ++i) if (std::fabs (io.l[i]) > std::fabs (io.l[pkAt])) pkAt = i;
        REQUIRE ((int) pkAt == 1000 + lat);
    }
}

TEST_CASE ("Morph: with only Formant moved the wet lags the dry by latency() within 1 sample")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        const int lat = Morph::latencyFor (sr);
        const auto in = vibratoVowel ((int) (2.0 * sr), 150.0f, 30.0, 5.0, sr);
        const int halfP = (int) (sr / 150.0 / 2.0);
        for (float formant : { 1.0f, 3.0f })
        {
            auto p = morphP();
            p.formant = formant;
            const auto out = through (p, in, sr);
            const int lag = xcorrLag (out.l, in.l, lat - halfP, lat + halfP, at (0.5, sr), at (1.5, sr));
            INFO ("sr " << sr << " formant " << formant << " latency " << lat << " lag " << lag);
            REQUIRE (std::abs (lag - lat) <= 1);
        }
    }
}

TEST_CASE ("Morph: every pitch shift is centred on latency()")
{
    const auto in = vibratoVowel (96000, 150.0f, 30.0, 5.0, kSr, 0.9, 4.0);
    const auto envIn = rmsEnvelope (in.l, kSr);
    const int lat = Morph::latencyFor (kSr);
    for (float semis : { 7.0f, -7.0f })
    {
        auto p = morphP();
        p.pitch = semis;
        const auto out = through (p, in);
        const auto envOut = rmsEnvelope (out.l, kSr);
        const int lag = xcorrLag (envOut, envIn, lat - 960, lat + 960, at (0.5), at (1.8));
        INFO ("semis " << semis << " latency " << lat << " envelope lag " << lag);
        REQUIRE (std::abs (lag - lat) <= 48);
    }
}


// ---- Task B: aligned marks, period tracking, unvoiced and transient bypass --------------------------------------

TEST_CASE ("TransientDetector: fires on clicks and onsets, not on steady voice or noise, with a 30 ms refractory time")
{
    using TD = Morph::TransientDetector;
    auto count = [] (const std::vector<float>& v, size_t from, size_t to, double sr, std::vector<size_t>* where = nullptr)
    {
        TD td;
        td.prepare (sr);
        int c = 0;
        for (size_t i = 0; i < v.size(); ++i)
            if (td.push (v[i]) && i >= from && i < to) { ++c; if (where) where->push_back (i); }
        return c;
    };
    // steady voices (sharp glottal pulses at low f0 are the hard case) and noise never fire after the first 0.2 s
    for (float f0 : { 60.0f, 80.0f, 100.0f, 150.0f, 250.0f })
    {
        const auto v = vowel (48000, f0, kSr);
        INFO ("steady vowel f0 " << f0);
        REQUIRE (count (v.l, at (0.2), v.l.size(), kSr) == 0);
    }
    REQUIRE (count (vibratoVowel (48000, 150.0f, 50.0, 5.0, kSr).l, at (0.2), 48000, kSr) == 0);
    REQUIRE (count (whiteFs (48000, 0.3f, kSr).l, at (0.2), 48000, kSr) == 0);
    REQUIRE (count (std::vector<float> (48000, 0.0f), 0, 48000, kSr) == 0);

    // a vowel starting out of silence fires once, within 2 ms of its start
    auto onset = vowel (48000, 150.0f, kSr);
    for (size_t i = 0; i < at (0.5); ++i) onset.l[i] = 0.0f;
    std::vector<size_t> where;
    REQUIRE (count (onset.l, at (0.45), 48000, kSr, &where) == 1);
    REQUIRE (where[0] >= at (0.5));
    REQUIRE (where[0] <= at (0.5) + 96);

    // a click on a vowel fires on the click sample; 10 ms apart gives one onset, 40 ms apart two
    auto clicks = vowel (48000, 150.0f, kSr);
    for (auto& x : clicks.l) x *= 0.2f / 0.3f;
    clicks.l[at (0.5)] += 0.8f;
    where.clear();
    REQUIRE (count (clicks.l, at (0.3), 48000, kSr, &where) == 1);
    REQUIRE (where[0] <= at (0.5) + 1);
    auto two = clicks;
    two.l[at (0.5) + 480] += 0.8f;
    REQUIRE (count (two.l, at (0.3), 48000, kSr) == 1);
    two = clicks;
    two.l[at (0.5) + 1920] += 0.8f;
    REQUIRE (count (two.l, at (0.3), 48000, kSr) == 2);
}

TEST_CASE ("Morph: the period tracker takes the median of 3 hops and ignores one- and two-hop octave jumps")
{
    Morph::PeriodTracker t;
    t.reset();
    for (int i = 0; i < 10; ++i) t.push (true, 320.0f);
    REQUIRE (t.period() == Approx (320.0f).epsilon (0.001));
    // an outlier at half the period, once or twice, is ignored (octave guard)
    for (int run : { 1, 2 })
    {
        for (int i = 0; i < run; ++i) REQUIRE (std::fabs (t.push (true, 160.0f) / 320.0f - 1.0f) < 0.03f);
        for (int i = 0; i < 3; ++i) REQUIRE (std::fabs (t.push (true, 320.0f) / 320.0f - 1.0f) < 0.03f);
    }
    // and at the double period
    for (int i = 0; i < 2; ++i) REQUIRE (std::fabs (t.push (true, 640.0f) / 320.0f - 1.0f) < 0.03f);
    for (int i = 0; i < 3; ++i) REQUIRE (std::fabs (t.push (true, 320.0f) / 320.0f - 1.0f) < 0.03f);
    // a single non-octave outlier is removed by the median
    REQUIRE (std::fabs (t.push (true, 290.0f) / 320.0f - 1.0f) < 0.03f);
    REQUIRE (std::fabs (t.push (true, 320.0f) / 320.0f - 1.0f) < 0.03f);
    // a real octave change that repeats for 3 hops is followed
    float last = 0.0f;
    for (int i = 0; i < 3; ++i) last = t.push (true, 160.0f);
    REQUIRE (last == Approx (160.0f).epsilon (0.03));
    // a real glide (not an octave) is followed within 3 hops
    for (int i = 0; i < 3; ++i) last = t.push (true, 200.0f);
    REQUIRE (last == Approx (200.0f).epsilon (0.03));
    // unvoiced resets
    REQUIRE (t.push (false, 0.0f) == 0.0f);
    REQUIRE (t.push (true, 400.0f) == Approx (400.0f).epsilon (0.001));
}

TEST_CASE ("Morph: the bypass weight is 1 on noise and 0 on a steady voice, and returns to 0 after silence")
{
    auto p = morphP();
    p.pitch = 5.0f;
    {
        Morph m;
        m.setParams (p);
        m.prepare (kSr, kBlock);
        auto n = whiteFs (48000, 0.3f, kSr);
        run (m, n);
        INFO ("noise weight " << m.bypassWeight());
        REQUIRE (m.bypassWeight() > 0.99f);
    }
    {
        Morph m;
        m.setParams (p);
        m.prepare (kSr, kBlock);
        auto v = vowel (48000, 150.0f, kSr);
        run (m, v);
        INFO ("voice weight " << m.bypassWeight());
        REQUIRE (m.bypassWeight() < 0.01f);
    }
}

// Guard on the Task C + A engine (measured 2.0 / 3.8 cents before Task B; RED only on v0.4). Task B must keep it: the marks now
// come from the aligned waveform and the synthesis period from their spacing.
TEST_CASE ("Morph: pitch-shifted speech tracks the target pitch without warble")
{
    const Speech sp (kSr);
    const int lat = Morph::latencyFor (kSr);
    for (float semis : { 5.0f, -5.0f })
    {
        auto p = morphP();
        p.pitch = semis;
        const auto out = through (p, sp.s);
        const auto frames = yinTrack (out.l, kSr, 0, out.l.size());
        double sum2 = 0.0, steadySum = 0.0, steadySum2 = 0.0;
        int n = 0, ns = 0;
        for (const auto& f : frames)
        {
            const double tc = (f.centre - lat) / kSr, hs = f.halfSpan / kSr;
            for (const auto& sg : sp.vowels)
                if (tc - hs >= sg.t0 + 0.05 && tc + hs <= sg.t1)
                {
                    const double cents = 1200.0 * std::log2 (f.hz / (Speech::f0In (tc) * std::pow (2.0, (double) semis / 12.0)));
                    sum2 += cents * cents;
                    ++n;
                    if (sg.t0 == 0.74) { steadySum += cents; steadySum2 += cents * cents; ++ns; }
                }
        }
        REQUIRE (n > 20);
        REQUIRE (ns > 5);
        const double rmsC = std::sqrt (sum2 / n), mean = steadySum / ns, sd = std::sqrt (std::max (0.0, steadySum2 / ns - mean * mean));
        INFO ("semis " << semis << " frames " << n << " rms cents " << rmsC << " steady frames " << ns << " mean " << mean << " sd " << sd);
        REQUIRE (rmsC < 10.0);
        REQUIRE (sd < 3.0);
    }
}

// Guard (passed on the Task C + A engine: max step 0.208 vs input 0.220).
TEST_CASE ("Morph: speech through Voice Morph has no clicks")
{
    const Speech sp (kSr);
    const int lat = Morph::latencyFor (kSr);
    const size_t plo = at (sp.plosiveAt), ex = at (0.005);
    struct Setting { float pitch, formant; bool link; Morph::Mode mode; };
    for (const auto& st : { Setting { 7.0f, -3.0f, false, Morph::Mode::transpose }, Setting { -5.0f, 0.0f, true, Morph::Mode::transpose },
                            Setting { 0.0f, 0.0f, false, Morph::Mode::quantize } })
    {
        auto p = morphP();
        p.pitch = st.pitch;
        p.formant = st.formant;
        p.link = st.link;
        p.mode = st.mode;
        p.key = 0;
        p.scale = Morph::Scale::major;
        const auto out = through (p, sp.s);
        const float mIn = maxStepExcl (sp.s.l, 0, sp.s.l.size(), plo - ex, plo + ex);
        const float mOut = maxStepExcl (out.l, 0, out.l.size(), plo + (size_t) lat - ex, plo + (size_t) lat + ex);
        INFO ("pitch " << st.pitch << " formant " << st.formant << " link " << st.link << " mode " << (int) st.mode << ": max step out " << mOut << " in " << mIn);
        REQUIRE (allFinite (out));
        REQUIRE (mOut < 1.5f * mIn + 0.005f);
    }
}

TEST_CASE ("Morph: an attack passes once, on time, when the pitch is shifted")
{
    const int lat = Morph::latencyFor (kSr);
    auto in = vowel (72000, 150.0f, kSr);
    for (auto& x : in.l) x *= 0.2f / 0.3f;
    const size_t click = at (0.75);
    in.l[click] += 0.8f;
    for (size_t i = 0; i < in.l.size(); ++i) in.r[i] = in.l[i];
    for (float semis : { 7.0f, -7.0f })
    {
        auto p = morphP();
        p.pitch = semis;
        const auto out = through (p, in);
        const size_t lo = click + (size_t) lat - at (0.030), hi = click + (size_t) lat + at (0.030);
        int over = 0;
        size_t where = 0;
        for (size_t i = lo; i < hi; ++i)
            if (std::fabs (out.l[i]) > 0.6f) { ++over; where = i; }
        INFO ("semis " << semis << " samples over 0.6: " << over << " at " << (long) where << " expected " << click + (size_t) lat);
        REQUIRE (over == 1);
        REQUIRE (std::abs ((long) where - (long) (click + (size_t) lat)) <= 1);
    }
}

TEST_CASE ("Morph: noise and breaths do not warble when the pitch is shifted")
{
    const auto in = whiteFs (96000, 0.3f, kSr);
    const int lat = Morph::latencyFor (kSr);
    for (auto mode : { Morph::Mode::transpose, Morph::Mode::quantize, Morph::Mode::robot })
        for (bool link : { false, true })
        {
            auto p = morphP();
            p.mode = mode;
            p.pitch = 5.0f;
            p.link = link;
            const auto out = through (p, in);
            const float ac = autocorrMax (out.l, at (0.5) + (size_t) lat, at (1.5) + (size_t) lat, 300, 960);
            const float dB = gainToDb (rms (out.l, at (0.5) + (size_t) lat, at (1.5) + (size_t) lat) / rms (in.l, at (0.5), at (1.5)));
            INFO ("mode " << (int) mode << " link " << link << " autocorr " << ac << " level dB " << dB);
            REQUIRE (ac < 0.1f);
            REQUIRE (std::fabs (dB) <= 3.0f);
        }
}

// Guard (the detector already tracks 188 of 188 hops); the octave rule itself is tested by the PeriodTracker test above.
TEST_CASE ("Morph: the pitch detector does not jump octaves on a voice with a weak fundamental")
{
    // vowel at 150 Hz whose fundamental is 0.2 x the amplitude of the second harmonic
    const int n = 96000;
    Stereo in (n);
    double pk = 0.0;
    for (int i = 0; i < n; ++i)
    {
        double y = 0.0;
        for (int k = 1; k * 150.0 < 6000.0; ++k)
        {
            const double hz = k * 150.0, e1 = (hz - 700.0) / 150.0, e2 = (hz - 1200.0) / 200.0;
            double a = std::exp (-e1 * e1) + 0.6 * std::exp (-e2 * e2) + 0.05;
            if (k == 1) a = 0.2 * (std::exp (-((300.0 - 700.0) / 150.0) * ((300.0 - 700.0) / 150.0)) + 0.6 * std::exp (-((300.0 - 1200.0) / 200.0) * ((300.0 - 1200.0) / 200.0)) + 0.05);
            y += a * std::sin (kTwoPi * k * 150.0 * i / kSr);
        }
        in.l[(size_t) i] = (float) y;
        pk = std::max (pk, std::fabs (y));
    }
    for (int i = 0; i < n; ++i) in.l[(size_t) i] *= (float) (0.3 / pk), in.r[(size_t) i] = in.l[(size_t) i];
    auto p = morphP();
    p.pitch = 5.0f;
    Morph m;
    m.setParams (p);
    m.prepare (kSr, kBlock);
    int good = 0, total = 0;
    run (m, in, [&] (size_t i)
    {
        if (i < at (0.5) || i >= at (1.5)) return;
        ++total;
        if (std::fabs (m.trackedPeriod() / 320.0f - 1.0f) <= 0.03f) ++good;
    });
    INFO ("tracked within 3 % of 320: " << good << " of " << total);
    REQUIRE (total > 150);
    REQUIRE (good >= (int) std::ceil (0.99 * total));
}

TEST_CASE ("Fft: forward then inverse gives the input back and a bin-centred sine lands in its bin")
{
    for (int n : { 64, 1024, 4096 })
    {
        Fft fft;
        fft.prepare (n);
        REQUIRE (fft.size() == n);
        std::vector<float> re ((size_t) n), im ((size_t) n, 0.0f), ref;
        unsigned seed = 12345u;
        for (auto& x : re) { seed = seed * 1664525u + 1013904223u; x = (float) (seed >> 8) / (float) (1 << 24) * 2.0f - 1.0f; }
        ref = re;
        fft.forward (re.data(), im.data());
        fft.inverse (re.data(), im.data());
        float worst = 0.0f;
        for (int i = 0; i < n; ++i) worst = std::max ({ worst, std::fabs (re[(size_t) i] - ref[(size_t) i]), std::fabs (im[(size_t) i]) });
        INFO ("n " << n << " round trip worst " << worst);
        REQUIRE (worst < 1e-5f);
    }
    Fft fft;
    fft.prepare (1024);
    std::vector<float> re (1024), im (1024, 0.0f);
    for (int i = 0; i < 1024; ++i) re[(size_t) i] = (float) std::sin (kTwoPi * 37.0 * i / 1024.0);
    fft.forward (re.data(), im.data());
    int best = 0;
    float bestMag = 0.0f;
    for (int k = 0; k < 512; ++k)
    {
        const float m = std::hypot (re[(size_t) k], im[(size_t) k]);
        if (m > bestMag) { bestMag = m; best = k; }
    }
    REQUIRE (best == 37);
    REQUIRE (bestMag >= 0.49f * 1024.0f);
}

namespace
{
/** Hann-windowed log|X| of a frame by the Fft class: the same quantity SpectralEnvelope estimates the envelope of. */
std::vector<float> logSpectrum (const float* frame, int n)
{
    Fft fft;
    fft.prepare (n);
    std::vector<float> re ((size_t) n), im ((size_t) n, 0.0f), out ((size_t) n / 2 + 1);
    for (int i = 0; i < n; ++i) re[(size_t) i] = frame[i] * (0.5f - 0.5f * (float) std::cos (kTwoPi * i / n));
    fft.forward (re.data(), im.data());
    for (int k = 0; k <= n / 2; ++k) out[(size_t) k] = 0.5f * std::log (std::max (re[(size_t) k] * re[(size_t) k] + im[(size_t) k] * im[(size_t) k], 1.0e-12f));
    return out;
}
} // namespace

TEST_CASE ("SpectralEnvelope: the true envelope of a voice-like frame peaks at its formant and rides on the harmonics")
{
    constexpr int N = 1024;
    for (float f0 : { 100.0f, 150.0f, 250.0f })
    {
        const auto v = vowel (4096, f0, kSr);
        SpectralEnvelope env;
        env.prepare (N, kSr);
        const float* frame = v.l.data() + 2048;
        env.analyse (frame, (float) (kSr / f0));
        const float peak = env.peakHz (300.0f, 1000.0f);
        INFO ("f0 " << f0 << " peak " << peak);
        REQUIRE (peak == Approx (700.0f).epsilon (0.05));
        const auto logX = logSpectrum (frame, N);
        const float binHz = (float) (kSr / N);
        float worst = 0.0f;
        for (int k = 1; (double) k * f0 < 2000.0; ++k)
        {
            if ((double) k * f0 < 300.0) continue;
            const int c = (int) std::lround ((double) k * f0 / binHz);
            int bb = c;
            for (int b = c - 1; b <= c + 1; ++b) if (logX[(size_t) b] > logX[(size_t) bb]) bb = b;
            worst = std::max (worst, std::fabs (env.logMagAtBin ((float) bb) - logX[(size_t) bb]));
        }
        INFO ("worst harmonic deviation (nepers) " << worst);
        REQUIRE (worst < std::log (std::pow (10.0f, 3.0f / 20.0f)));
    }
}

TEST_CASE ("FormantFilter at ratio 1 is an exact delay of M samples")
{
    constexpr int N = 1024;
    const auto v = vowel (4096, 150.0f, kSr);
    SpectralEnvelope env;
    env.prepare (N, kSr);
    env.analyse (v.l.data() + 2048, (float) (kSr / 150.0));
    FormantFilter ff;
    ff.prepare (kSr, N);
    const int M = N / 8;
    REQUIRE (ff.latency() == M);
    auto impulseResponse = [&] (float alpha)
    {
        ff.reset();
        ff.design (env, alpha);
        ff.snap();
        std::vector<float> h ((size_t) (2 * M + 1));
        for (size_t i = 0; i < h.size(); ++i) { ff.tick(); h[i] = ff.process (0, i == 0 ? 1.0f : 0.0f); }
        return h;
    };
    auto h = impulseResponse (1.0f);
    for (int i = 0; i < 2 * M + 1; ++i) REQUIRE (h[(size_t) i] == (i == M ? 1.0f : 0.0f));

    h = impulseResponse (1.5f);
    float offDelta = 0.0f, asym = 0.0f;
    for (int i = 0; i <= 2 * M; ++i)
    {
        if (i != M) offDelta = std::max (offDelta, std::fabs (h[(size_t) i]));
        asym = std::max (asym, std::fabs (h[(size_t) i] - h[(size_t) (2 * M - i)]));
    }
    // power-weighted fit of E |H| to the shifted envelope E (f / 1.5)
    Fft fft;
    fft.prepare (N);
    std::vector<float> re ((size_t) N, 0.0f), im ((size_t) N, 0.0f);
    for (int i = 0; i <= 2 * M; ++i) re[(size_t) i] = h[(size_t) i];
    fft.forward (re.data(), im.data());
    double errP = 0.0, refP = 0.0;
    for (int k = 0; k <= N / 2; ++k)
    {
        const double got = std::exp (env.logMagAtBin ((float) k)) * std::hypot (re[(size_t) k], im[(size_t) k]);
        const double want = std::exp (env.logMagAtBin ((float) k / 1.5f));
        errP += (got - want) * (got - want);
        refP += want * want;
    }
    INFO ("largest off-centre tap " << offDelta << " asymmetry " << asym << " relative fit error power " << errP / refP);
    REQUIRE (offDelta > 0.01f);        // a real filter, not a delta
    REQUIRE (asym < 1e-6f);            // linear phase
    REQUIRE (errP / refP < 0.1);       // output envelope within 10 % power of the shifted one
}

TEST_CASE ("Morph: Formant shifts the envelope peak by the expected ratio and keeps pitch within 0.5 %")
{
    const auto in = vowel (96000, 100.0f, kSr);
    const int lat = Morph::latencyFor (kSr);
    const float peakIn = envelopePeakHz (in.l, 100.0f, at (0.5), at (1.5), kSr);
    for (float st : { 3.0f, -3.0f, 6.0f, -6.0f })
    {
        auto p = morphP();
        p.formant = st;
        const auto out = through (p, in);
        const float peakOut = envelopePeakHz (out.l, 100.0f, at (0.5) + (size_t) lat, at (1.5) + (size_t) lat, kSr);
        const float f0 = yinHz (out.l, at (0.5), at (1.5), kSr);
        INFO ("formant " << st << " in peak " << peakIn << " out peak " << peakOut << " f0 " << f0);
        CHECK (peakOut == Approx (peakIn * std::pow (2.0f, st / 12.0f)).epsilon (0.04));
        CHECK (f0 == Approx (100.0f).epsilon (0.005));
    }
    auto p = morphP();
    p.pitch = 7.0f;
    p.formant = 3.0f;
    const auto out = through (p, in);
    const float f0 = 100.0f * std::pow (2.0f, 7.0f / 12.0f);
    const float peakOut = envelopePeakHz (out.l, f0, at (0.5) + (size_t) lat, at (1.5) + (size_t) lat, kSr);
    const float yin = yinHz (out.l, at (0.5), at (1.5), kSr);
    INFO ("combined: peak " << peakOut << " expected " << peakIn * std::pow (2.0f, 3.0f / 12.0f) << " f0 " << yin);
    CHECK (yin == Approx (f0).epsilon (0.005));
    CHECK (peakOut == Approx (peakIn * std::pow (2.0f, 3.0f / 12.0f)).epsilon (0.04));
}

TEST_CASE ("Morph: unvoiced input does not warble when Formant moves")
{
    const auto in = whiteFs (96000, 0.3f, kSr);
    const int lat = Morph::latencyFor (kSr);
    for (float st : { 4.0f, -4.0f })
    {
        auto p = morphP();
        p.formant = st;
        const auto out = through (p, in);
        const float ac = autocorrMax (out.l, at (0.5) + (size_t) lat, at (1.5) + (size_t) lat, 300, 960);
        const float dB = gainToDb (rms (out.l, at (0.5) + (size_t) lat, at (1.5) + (size_t) lat) / rms (in.l, at (0.5), at (1.5)));
        INFO ("formant " << st << " autocorr " << ac << " level dB " << dB);
        REQUIRE (ac < 0.1f);
        REQUIRE (std::fabs (dB) <= 3.0f);
    }
}

TEST_CASE ("Morph: Formant on a flat-spectrum pulse train keeps the level within 1 dB")
{
    const auto in = pulseTrain (96000, 150.0f, kSr);
    const int lat = Morph::latencyFor (kSr);
    for (float st : { 12.0f, -12.0f })
    {
        auto p = morphP();
        p.formant = st;
        const auto out = through (p, in);
        const float dB = gainToDb (rms (out.l, at (0.5) + (size_t) lat, at (1.5) + (size_t) lat) / rms (in.l, at (0.5), at (1.5)));
        INFO ("formant " << st << " level change " << dB << " dB");
        REQUIRE (std::fabs (dB) <= 1.0f);
    }
}

TEST_CASE ("Morph: Drive adds tube harmonics and Drive 0 adds none")
{
    const auto in = sineFs (48000, 220.0f, 0.3f, kSr);
    auto p = morphP();
    const auto clean = through (p, in);
    p.drive = 1.0f;
    const auto hot = through (p, in);
    const float thdClean = thd (clean.l, 220.0f, 24000, kSr), thdHot = thd (hot.l, 220.0f, 24000, kSr);
    const float dB = gainToDb (rms (hot.l, 24000, 48000) / rms (in.l, 24000, 48000));
    INFO ("thd clean " << thdClean << " hot " << thdHot << " level change " << dB << " dB");
    REQUIRE (thdClean < 0.001f);
    REQUIRE (thdHot > 0.03f);
    REQUIRE (std::fabs (dB) <= 6.0f);
}

TEST_CASE ("Morph: Mix 0 gives back the input exactly, delayed by latency()")
{
    auto p = morphP();
    p.mix = 0.0f;
    p.pitch = 7.0f;
    p.formant = -5.0f;
    p.mode = Morph::Mode::robot;
    p.drive = 1.0f;
    const auto in = vowel (48000, 150.0f, kSr);
    const auto out = through (p, in);
    const size_t lat = (size_t) Morph::latencyFor (kSr);
    REQUIRE (lat == 1088);
    float worst = 0.0f;
    for (size_t i = 0; i < in.l.size(); ++i)
    {
        const float ref = i < lat ? 0.0f : in.l[i - lat];
        worst = std::max ({ worst, std::fabs (out.l[i] - ref), std::fabs (out.r[i] - ref) });
    }
    REQUIRE (worst == 0.0f);
}

TEST_CASE ("Morph: noise and breaths stay bounded in every mode")
{
    const auto in = whiteFs (96000, 0.3f, kSr);
    for (auto mode : { Morph::Mode::transpose, Morph::Mode::quantize, Morph::Mode::robot })
        for (bool link : { false, true })
        {
            auto p = morphP();
            p.mode = mode;
            p.pitch = 5.0f;
            p.link = link;
            const auto out = through (p, in);
            const float dB = gainToDb (rms (out.l, 0, out.l.size()) / rms (in.l, 0, in.l.size()));
            INFO ("mode " << (int) mode << " link " << link << " level " << dB << " dB peak " << peak (out.l));
            REQUIRE (allFinite (out));
            REQUIRE (peak (out.l) < 4.0f);
            REQUIRE (std::fabs (dB) <= 6.0f);
        }
}

TEST_CASE ("Morph: changing Pitch and Mode while singing does not click")
{
    const auto in = vowel (144000, 150.0f, kSr);
    auto out = in;
    Morph m;
    auto p = morphP();
    m.setParams (p);
    m.prepare (kSr, kBlock);
    run (m, out, [&] (size_t i)
    {
        if (i >= at (2.0)) p.mode = Morph::Mode::robot;
        else if (i >= at (1.0)) p.pitch = 7.0f;
        m.setParams (p);
    });
    REQUIRE (allFinite (out));
    INFO ("max step out " << maxStep (out.l) << " in " << maxStep (in.l));
    REQUIRE (maxStep (out.l) < 2.0f * maxStep (in.l) + 0.02f);
}

TEST_CASE ("Morph: every mode processes 1 s of 48 kHz stereo in under 250 ms")
{
    double worstMs = 0.0;
    for (auto mode : { Morph::Mode::transpose, Morph::Mode::quantize, Morph::Mode::robot })
        for (bool link : { false, true })
        {
            auto p = morphP();
            p.mode = mode;
            p.link = link;
            p.pitch = 12.0f;
            p.formant = -12.0f;
            p.drive = 1.0f;
            p.mix = 0.5f;
            Morph m;
            m.setParams (p);
            m.prepare (kSr, kBlock);
            auto s = vowel (48000, 150.0f, kSr);
            const auto t0 = std::chrono::steady_clock::now();
            run (m, s);
            const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
            worstMs = std::max (worstMs, ms);
            UNSCOPED_INFO ("mode " << (int) mode << " link " << link << ": " << ms << " ms, dropped " << m.droppedGrains());
            REQUIRE (ms < 250.0);
            REQUIRE (m.droppedGrains() == 0);
        }
    UNSCOPED_INFO ("worst " << worstMs << " ms");
    WARN ("Morph CPU worst case " << worstMs << " ms per 1 s");
}

TEST_CASE ("Morph: every mode is silent, DC-free, finite and lets go at 44.1, 48 and 96 kHz")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
        for (auto mode : { Morph::Mode::transpose, Morph::Mode::quantize, Morph::Mode::robot })
            for (int setting = 0; setting < 2; ++setting)
            {
                auto p = morphP();
                p.mode = mode;
                p.pitch = setting == 0 ? 12.0f : -12.0f;
                p.formant = setting == 0 ? -12.0f : 12.0f;
                p.link = setting == 1;
                p.drive = setting == 0 ? 1.0f : 0.5f;
                INFO ("sr " << sr << " mode " << (int) mode << " setting " << setting);
                Morph m;
                m.setParams (p);
                m.prepare (sr, kBlock);
                const int s1 = (int) sr;

                auto a = Stereo (s1);
                run (m, a);
                REQUIRE (peak (a.l) < 1e-6f);
                REQUIRE (peak (a.r) < 1e-6f);

                auto b = squareFs (s1, sr);
                run (m, b);
                REQUIRE (allFinite (b));
                REQUIRE (peak (b.l) < 4.0f);

                auto c = dcFs (2 * s1, 0.5f);
                run (m, c);
                REQUIRE (allFinite (c));
                double mean = 0.0;
                for (int i = s1; i < 2 * s1; ++i) mean += c.l[(size_t) i];
                REQUIRE (std::fabs (mean / s1) < 1e-3);

                auto d = Stereo (s1);
                run (m, d);
                REQUIRE (peak (d.l, (size_t) s1 / 2) < 1e-6f);
                REQUIRE (peak (d.r, (size_t) s1 / 2) < 1e-6f);
            }
}

// ---------------------------------------------------------------------------------------------------------------------
// Task D: chords, MIDI multi-note input, vocoder Robot
// ---------------------------------------------------------------------------------------------------------------------
namespace
{
/** Runs a Morph with MIDI on; `events` (time s, note, on) are applied at the first block that starts at or after the time. */
struct NoteEvent { double t; int note; bool on; };
Stereo withNotes (Morph::Params p, Stereo in, const std::vector<NoteEvent>& events, double sr = kSr)
{
    p.midi = true;
    Morph m;
    m.setParams (p);
    m.prepare (sr, kBlock);
    std::vector<bool> done (events.size(), false);
    run (m, in, [&] (size_t i)
    {
        for (size_t e = 0; e < events.size(); ++e)
            if (! done[e] && i >= at (events[e].t, sr)) { done[e] = true; if (events[e].on) m.noteOn (events[e].note); else m.noteOff (events[e].note); }
    });
    return in;
}

bool nearHz (float hz, double target, double tol = 0.01) { return std::fabs ((double) hz / target - 1.0) < tol; }
float dB (float a, float b) { return gainToDb (a / b); }
} // namespace

TEST_CASE ("Morph: a two-note chord produces both target pitches within 1 %")
{
    {
        auto p = morphP();
        p.link = true;
        const auto out = withNotes (p, sineFs (96000, 220.0f, 0.3f, kSr), { { 0.0, 64, true }, { 0.0, 67, true } });
        const auto pk = spectralPeaks (out.l, at (0.5), at (1.5), kSr, 150.0f, 500.0f);
        REQUIRE (pk.size() >= 2);
        INFO ("strongest peaks " << pk[0].hz << " (" << pk[0].mag << "), " << pk[1].hz << " (" << pk[1].mag << ")");
        const double a = 220.0 * std::pow (2.0, 4.0 / 12.0), b = 220.0 * std::pow (2.0, 7.0 / 12.0);
        const bool order = pk[0].hz < pk[1].hz;
        REQUIRE (nearHz (order ? pk[0].hz : pk[1].hz, a));
        REQUIRE (nearHz (order ? pk[1].hz : pk[0].hz, b));
        REQUIRE (std::fabs (dB (pk[0].mag, pk[1].mag)) < 6.0f);
        for (size_t k = 2; k < pk.size(); ++k)
            if (std::fabs (pk[k].hz - pk[0].hz) > 6.0f && std::fabs (pk[k].hz - pk[1].hz) > 6.0f)
                REQUIRE (dB (pk[1].mag, pk[k].mag) >= 20.0f);
    }
    {
        auto p = morphP();
        const auto out = withNotes (p, vowel (96000, 150.0f, kSr), { { 0.0, 64, true }, { 0.0, 67, true } });
        const auto pk = spectralPeaks (out.l, at (0.5), at (1.5), kSr, 150.0f, 260.0f);
        REQUIRE (pk.size() >= 2);
        INFO ("vowel peaks " << pk[0].hz << ", " << pk[1].hz);
        const double a = 150.0 * std::pow (2.0, 4.0 / 12.0), b = 150.0 * std::pow (2.0, 7.0 / 12.0);
        const bool order = pk[0].hz < pk[1].hz;
        REQUIRE (nearHz (order ? pk[0].hz : pk[1].hz, a));
        REQUIRE (nearHz (order ? pk[1].hz : pk[0].hz, b));
    }
}

TEST_CASE ("Morph: a Quantize chord snaps every voice to the scale")
{
    auto p = morphP();
    p.mode = Morph::Mode::quantize;
    p.link = true;
    p.key = 0;
    p.scale = Morph::Scale::major;
    const auto out = withNotes (p, sineFs (96000, 282.0f, 0.3f, kSr), { { 0.0, 64, true }, { 0.0, 67, true } });
    const auto pk = spectralPeaks (out.l, at (0.5), at (1.5), kSr, 250.0f, 600.0f);
    REQUIRE (pk.size() >= 2);
    INFO ("peaks " << pk[0].hz << ", " << pk[1].hz);
    const bool order = pk[0].hz < pk[1].hz;
    REQUIRE (nearHz (order ? pk[0].hz : pk[1].hz, 349.23));
    REQUIRE (nearHz (order ? pk[1].hz : pk[0].hz, 440.00));
}

TEST_CASE ("Morph: chords keep the level and voices fade without clicks")
{
    const auto in = vowel (144000, 150.0f, kSr);
    auto p = morphP();
    const auto out = withNotes (p, in, { { 0.5, 64, true }, { 1.0, 67, true }, { 1.5, 71, true }, { 2.0, 71, false }, { 2.5, 67, false } });
    const float one = rms (out.l, at (0.7), at (0.95)), three = rms (out.l, at (1.7), at (1.95));
    INFO ("max step out " << maxStep (out.l) << " in " << maxStep (in.l) << "; rms 1 voice " << one << " 3 voices " << three << " = " << dB (three, one) << " dB; peak " << peak (out.l));
    REQUIRE (allFinite (out));
    REQUIRE (peak (out.l) < 4.0f);
    REQUIRE (maxStep (out.l) < 2.0f * maxStep (in.l) + 0.02f);
    REQUIRE (dB (three, one) < 4.8f);
}

TEST_CASE ("Morph: Robot with a held key is a vocoder with the carrier at that note")
{
    auto p = morphP();
    p.mode = Morph::Mode::robot;
    const auto in = vowel (96000, 150.0f, kSr);
    {
        const auto out = withNotes (p, in, { { 0.0, 57, true } });
        const float hz = yinHz (out.l, at (0.5), at (1.5), kSr);
        const float env = envelopePeakHz (out.l, 220.0f, at (0.5), at (1.5), kSr);
        INFO ("yin " << hz << " envelope peak " << env);
        CHECK (hz == Approx (220.0f).epsilon (0.01));
        CHECK (std::fabs (env / 700.0f - 1.0f) < 0.15f);
    }
    {
        const auto out = withNotes (p, in, { { 0.0, 57, true }, { 0.0, 64, true } });
        const auto pk = spectralPeaks (out.l, at (0.5), at (1.5), kSr, 150.0f, 400.0f);
        REQUIRE (pk.size() >= 2);
        INFO ("two-key peaks " << pk[0].hz << ", " << pk[1].hz);
        const bool order = pk[0].hz < pk[1].hz;
        CHECK (nearHz (order ? pk[0].hz : pk[1].hz, 220.00));
        CHECK (nearHz (order ? pk[1].hz : pk[0].hz, 329.63));
    }
}

TEST_CASE ("Morph: the vocoder is silent when the voice is silent")
{
    auto p = morphP();
    p.mode = Morph::Mode::robot;
    auto in = vowel (96000, 150.0f, kSr);
    for (size_t i = at (1.0); i < in.l.size(); ++i) in.l[i] = in.r[i] = 0.0f;
    const auto out = withNotes (p, in, { { 0.0, 57, true } });
    REQUIRE (rms (out.l, at (0.5), at (1.0)) > 0.01f); // it did sound while the voice was there
    REQUIRE (peak (out.l, at (1.5)) < 1e-6f);
}

TEST_CASE ("Morph: held notes are published as up to 4 bytes and the vocoder is active only for Robot with MIDI and a key")
{
    auto p = morphP();
    p.midi = true;
    Morph m;
    m.setParams (p);
    m.prepare (kSr, kBlock);
    REQUIRE (m.heldNotesPacked() == 0xFFFFFFFFu);
    for (int n : { 60, 64, 67, 71, 74 }) m.noteOn (n);
    const auto packed = m.heldNotesPacked();
    int got[4];
    for (int i = 0; i < 4; ++i) got[i] = (int) ((packed >> (8 * i)) & 0xFFu);
    INFO ("packed " << std::hex << packed);
    REQUIRE (got[0] == 64);
    REQUIRE (got[1] == 67);
    REQUIRE (got[2] == 71);
    REQUIRE (got[3] == 74); // the last 4 held keys (last-note priority)
    REQUIRE (m.currentNote() == 74);
    m.noteOff (74);
    REQUIRE (m.currentNote() == 71);
    m.allNotesOff();
    REQUIRE (m.heldNotesPacked() == 0xFFFFFFFFu);
    REQUIRE (m.currentNote() == -1);

    for (auto mode : { Morph::Mode::transpose, Morph::Mode::quantize, Morph::Mode::robot })
        for (bool midi : { false, true })
        {
            p.mode = mode;
            p.midi = midi;
            m.setParams (p);
            m.allNotesOff();
            REQUIRE (! m.vocoderActive());
            m.noteOn (60);
            INFO ("mode " << (int) mode << " midi " << midi);
            REQUIRE (m.vocoderActive() == (mode == Morph::Mode::robot && midi));
        }
}

TEST_CASE ("ChannelVocoder: 20 band centres rise and stay below 0.45 sample rate even with Formant +12 at 44.1, 48 and 96 kHz")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        ChannelVocoder v;
        v.prepare (sr);
        for (float alpha : { 0.5f, 1.0f, 2.0f })
        {
            v.setFormant (alpha);
            float prev = 0.0f;
            for (int b = 0; b < ChannelVocoder::kBands; ++b)
            {
                const float c = v.bandCentreHz (b);
                INFO ("sr " << sr << " alpha " << alpha << " band " << b << " centre " << c);
                REQUIRE (c > prev);
                REQUIRE (c < 0.45 * sr);
                prev = c;
            }
        }
    }
}

TEST_CASE ("Morph: four held keys in every mode process 1 s of 48 kHz stereo in under 250 ms")
{
    double worstMs = 0.0;
    for (auto mode : { Morph::Mode::transpose, Morph::Mode::quantize, Morph::Mode::robot })
        for (bool link : { false, true })
        {
            auto p = morphP();
            p.mode = mode;
            p.link = link;
            p.pitch = 12.0f;
            p.formant = -12.0f;
            p.drive = 1.0f;
            p.mix = 0.5f;
            p.midi = true;
            Morph m;
            m.setParams (p);
            m.prepare (kSr, kBlock);
            for (int n : { 60, 64, 67, 71 }) m.noteOn (n);
            auto s = vowel (48000, 150.0f, kSr);
            const auto t0 = std::chrono::steady_clock::now();
            run (m, s);
            const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
            worstMs = std::max (worstMs, ms);
            UNSCOPED_INFO ("mode " << (int) mode << " link " << link << ": " << ms << " ms, dropped " << m.droppedGrains());
            REQUIRE (allFinite (s));
            REQUIRE (ms < 250.0);
            REQUIRE (m.droppedGrains() == 0);
        }
    WARN ("Morph chord CPU worst case " << worstMs << " ms per 1 s");
}

TEST_CASE ("Morph: the PSOLA to vocoder cross-fade has no step and the vocoder holds its note at 44.1, 48 and 96 kHz")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        auto p = morphP();
        p.mode = Morph::Mode::robot;
        const auto in = vowel ((int) (3.0 * sr), 150.0f, sr);
        const auto out = withNotes (p, in, { { 0.8, 57, true }, { 1.6, 57, false } }, sr);
        INFO ("sr " << sr << " max step out " << maxStep (out.l) << " in " << maxStep (in.l));
        REQUIRE (allFinite (out));
        REQUIRE (peak (out.l) < 4.0f);
        REQUIRE (maxStep (out.l) < 2.0f * maxStep (in.l) + 0.02f);
        const auto held = withNotes (p, in, { { 0.0, 57, true } }, sr);
        REQUIRE (yinHz (held.l, at (1.0, sr), at (2.0, sr), sr) == Approx (220.0f).epsilon (0.01));
    }
}

// ---- v0.6 Task 3: VoiceCore extraction (Ruling 2) ----------------------------------------------------------------
#include "MorphGolden.h"
#include <cstdio>
#include <cstdlib>

namespace
{
/** One of the 12 golden settings: 0-5 = mode x link (no keys, +7 st, +3 st formant); 6-11 = mode x link (-7, -3) with the keys E4 + G4. */
Stereo goldenRun (int setting)
{
    auto p = morphP();
    p.mode = (Morph::Mode) (setting % 3);
    p.link = (setting / 3) % 2 == 1;
    const bool chord = setting >= 6;
    p.pitch = chord ? -7.0f : 7.0f;
    p.formant = chord ? -3.0f : 3.0f;
    p.mix = 0.5f;
    p.midi = chord;
    Speech sp (kSr);
    Morph m;
    m.setParams (p);
    m.prepare (kSr, kBlock);
    if (chord) { m.noteOn (64); m.noteOn (67); }
    run (m, sp.s);
    return sp.s;
}

constexpr int kGoldenFrame = 960; // 20 ms at 48 kHz

void goldenSummary (const Stereo& s, double& sumSq, std::vector<double>& frames)
{
    sumSq = 0.0;
    frames.clear();
    for (size_t f = 0; f + (size_t) kGoldenFrame <= s.l.size(); f += (size_t) kGoldenFrame)
    {
        double e = 0.0;
        for (size_t i = f; i < f + (size_t) kGoldenFrame; ++i) e += (double) s.l[i] * s.l[i];
        frames.push_back (std::sqrt (e / kGoldenFrame));
    }
    for (size_t i = 0; i < s.l.size(); ++i) sumSq += (double) s.l[i] * s.l[i] + (double) s.r[i] * s.r[i];
}
} // namespace

TEST_CASE ("VoiceCore: Voice Morph golden dump", "[.golden-dump]")
{
    const char* path = std::getenv ("PTFX_MORPH_GOLDEN_OUT");
    if (path == nullptr) return; // only runs when asked to write the file
    FILE* f = std::fopen (path, "w");
    REQUIRE (f != nullptr);
    std::fprintf (f, "// Generated by the [.golden-dump] test in MorphTests.cpp at the v0.6 foundation commit (before the VoiceCore extraction).\n#pragma once\n\nnamespace golden\n{\nstruct MorphRun { double sumSq; int nFrames; const double* frames; };\n");
    for (int s = 0; s < 12; ++s)
    {
        double ss;
        std::vector<double> fr;
        goldenSummary (goldenRun (s), ss, fr);
        std::fprintf (f, "inline const double kMorphFrames%d[] = {", s);
        for (size_t i = 0; i < fr.size(); ++i) std::fprintf (f, "%s%.17g", i ? ", " : " ", fr[i]);
        std::fprintf (f, " };\n");
    }
    std::fprintf (f, "inline const MorphRun kMorphRuns[12] = {\n");
    for (int s = 0; s < 12; ++s)
    {
        double ss;
        std::vector<double> fr;
        goldenSummary (goldenRun (s), ss, fr);
        std::fprintf (f, "    { %.17g, %d, kMorphFrames%d },\n", ss, (int) fr.size(), s);
    }
    std::fprintf (f, "};\n} // namespace golden\n");
    std::fclose (f);
}

TEST_CASE ("VoiceCore: Voice Morph output is unchanged by the extraction")
{
    for (int s = 0; s < 12; ++s)
    {
        INFO ("setting " << s);
        double ss;
        std::vector<double> fr;
        goldenSummary (goldenRun (s), ss, fr);
        const auto& g = golden::kMorphRuns[s];
        REQUIRE ((int) fr.size() == g.nFrames);
        REQUIRE (ss == Approx (g.sumSq).epsilon (1.0e-4).margin (1.0e-9));
        for (int i = 0; i < g.nFrames; ++i)
        {
            INFO ("frame " << i);
            REQUIRE (std::fabs (fr[(size_t) i] - g.frames[i]) < 1.0e-4);
        }
    }
}

TEST_CASE ("VoiceCore: two PsolaVoices on one analysis give the same output as one voice when their settings match")
{
    const double sr = kSr;
    const auto in = vowel (96000, 150.0f, sr);
    VoiceCore core;
    PsolaVoice a, b;
    core.prepare (sr, 2);
    a.prepare (sr, core);
    b.prepare (sr, core);
    OnePoleHP hp;
    hp.setCutoff (10.0f, sr);
    const float ratio = std::exp2 (5.0f / 12.0f); // +5 st
    std::vector<float> outA (in.l.size()), outB (in.l.size());
    for (size_t i = 0; i < in.l.size(); ++i)
    {
        if ((i & 31) == 0)
        {
            core.updateTargets();
            for (PsolaVoice* v : { &a, &b })
            {
                v->ratioIsOne = false;
                v->setTargets (std::log2 (core.period() / ratio), 0.0f, ! v->alive);
            }
        }
        core.analyse (hp.process (0.5f * (in.l[i] + in.r[i])), in.l[i], in.r[i], true);
        const double tOut = core.now() - (double) core.lookaheadSamples();
        const float Pout = core.nextPeriod();
        float al, ar, bl, br;
        if (! a.alive) a.start (tOut);
        if (! b.alive) b.start (tOut);
        a.synthesise (core, tOut, Pout, al, ar);
        b.synthesise (core, tOut, Pout, bl, br);
        core.advanceBypass (false);
        core.advance();
        outA[i] = al;
        outB[i] = bl;
        REQUIRE (ar == br);
    }
    // the voice actually sings the shifted note (a stub that returns silence must fail here)
    INFO ("voice A rms " << rms (outA, at (0.5), at (1.5)));
    REQUIRE (rms (outA, at (0.5), at (1.5)) > 0.02f);
    REQUIRE (yinHz (outA, at (0.5), at (1.5), sr) == Approx (150.0f * ratio).epsilon (0.01));
    REQUIRE (outA == outB);
    REQUIRE (a.droppedGrains() == 0);
}
