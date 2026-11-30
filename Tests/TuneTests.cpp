// Tests for the Tune effect and its voice-quality parts (v0.6 Tasks 4-10). No JUCE needed.
#include "../Source/DSP/Analog.h"
#include "../Source/DSP/Envelope.h"
#include "../Source/DSP/Morph.h"
#include "../Source/DSP/Tune.h"
#include "../Source/DSP/VoiceCore.h"
#include "TestSignals.h"
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace ptfx;
using namespace ptfx::test;
using Catch::Approx;

namespace
{
size_t at (double seconds, double sr = 48000.0) { return (size_t) (seconds * sr); }

/** `vowel` plus noise high-passed at 6 kHz at -30 dB re the vowel (deterministic LCG). */
Stereo vowelAir (int n, float f0, double sr)
{
    Stereo s = vowel (n, f0, sr);
    OnePoleHP hp;
    hp.setCutoff (6000.0f, sr);
    NoiseSource ns;
    std::vector<float> noise ((size_t) n);
    for (auto& x : noise) x = hp.process (ns.white());
    const float vr = rms (s.l, 0, (size_t) n), nr = rms (noise, 0, (size_t) n);
    const float g = vr * std::pow (10.0f, -30.0f / 20.0f) / std::max (nr, 1.0e-9f);
    for (int i = 0; i < n; ++i) s.l[(size_t) i] += g * noise[(size_t) i], s.r[(size_t) i] = s.l[(size_t) i];
    return s;
}

/** One PsolaVoice at ratio 1 on a VoiceCore, then a FormantFilter designed with `designWarp` (or the v0.5 `design` when
    uniform > 0). Returns the left channel; the output is delayed by lookahead + M. */
std::vector<float> warpRun (const Stereo& in, double sr, FormantFilter::Warp w, float uniform = 0.0f)
{
    VoiceCore core;
    PsolaVoice voice;
    FormantFilter fir;
    core.prepare (sr, 1);
    voice.prepare (sr, core);
    const int envN = VoiceCore::fftSizeFor (sr);
    fir.prepare (sr, envN);
    OnePoleHP hp;
    hp.setCutoff (10.0f, sr);
    std::vector<float> out (in.l.size());
    int since = 0;
    for (size_t i = 0; i < in.l.size(); ++i)
    {
        if ((i & 31) == 0)
        {
            core.updateTargets();
            voice.ratioIsOne = true;
            voice.setTargets (std::log2 (core.period()), 0.0f, ! voice.alive);
        }
        core.analyse (hp.process (0.5f * (in.l[i] + in.r[i])), in.l[i], in.r[i], true);
        const double tOut = core.now() - (double) core.lookaheadSamples();
        const float Pout = core.nextPeriod();
        if (! voice.alive) voice.start (tOut);
        float al, ar;
        voice.synthesise (core, tOut, Pout, al, ar);
        if (++since >= envN / 4)
        {
            since = 0;
            if (core.analyseEnvelope())
            {
                if (uniform > 0.0f) fir.design (core.envelope(), uniform);
                else fir.designWarp (core.envelope(), w);
            }
            else fir.design (core.envelope(), 1.0f);
        }
        core.advanceBypass (false);
        core.advance();
        fir.tick();
        out[i] = fir.process (0, al);
        (void) ar;
    }
    return out;
}

/** Level (dB) of the 6-12 kHz band, from a Hann-windowed DFT summed over 1/3-octave-ish bins. */
float airBandDb (const std::vector<float>& v, size_t from, size_t to, double sr)
{
    double sum = 0.0;
    for (float f = 6200.0f; f <= 12000.0f; f += 100.0f)
        { const double a = (double) level (v, f, from, to, sr); sum += a * a; }
    return (float) (10.0 * std::log10 (sum + 1.0e-20));
}
} // namespace

TEST_CASE ("Throat: vtlnMap is continuous, monotonic, fixes 0 and Nyquist and is the identity at 100 %")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
        for (float tau : { 0.7f, 0.85f, 1.0f, 1.2f, 1.4f })
        {
            INFO ("sr " << sr << " tau " << tau);
            const double fN = 0.5 * sr;
            REQUIRE (FormantFilter::vtlnMap (0.0f, tau, sr) == 0.0f);
            REQUIRE (FormantFilter::vtlnMap ((float) fN, tau, sr) == Approx ((float) fN).epsilon (1.0e-6));
            float prev = -1.0f;
            for (int i = 0; i <= 1000; ++i)
            {
                const float f = (float) (fN * i / 1000.0);
                const float w = FormantFilter::vtlnMap (f, tau, sr);
                REQUIRE (w > prev);
                prev = w;
                if (tau == 1.0f) REQUIRE (w == f);
            }
            const double fk = std::min (4500.0, 0.8 * fN / std::max (1.0, 1.0 / (double) tau));
            REQUIRE (std::fabs ((double) FormantFilter::vtlnMap ((float) fk, tau, sr) - fk / (double) tau) < 1.0e-3);
            REQUIRE (std::fabs ((double) FormantFilter::vtlnMap (std::nextafter ((float) fk, 1.0e9f), tau, sr) - fk / (double) tau) < 2.0e-3);
            REQUIRE (FormantFilter::vtlnMap ((float) fk * 0.5f, tau, sr) == Approx (0.5 * fk / tau).epsilon (1.0e-5));
        }
}

TEST_CASE ("Throat: 120 % moves F1 and F2 down by 1/1.2 within 4 % and keeps pitch within 0.5 %")
{
    const double sr = 48000.0;
    const auto in = vowelAir (96000, 150.0f, sr);
    for (float tau : { 1.2f, 0.85f })
    {
        INFO ("tau " << tau);
        const auto out = warpRun (in, sr, { tau, 1.0f });
        const size_t a = at (1.0), b = at (1.9);
        // Ruling (Task 4): 4 % for 120 %; 8 % for 85 %. The 257-tap FIR cannot follow the 10 dB / 150 Hz skirt of this narrow vowel upward
        // (the v0.5 uniform shift of the same size gives the same 767-770 Hz); the true-envelope peak itself sits at 680 Hz, not 700.
        REQUIRE (envelopePeakHz (out, 150.0f, a, b, sr) == Approx (700.0f / tau).epsilon (tau > 1.0f ? 0.04 : 0.08));
        // second formant: the strongest peak of the smoothed harmonic envelope above F1's skirt (1.35 x the expected F1) up to 1.7 kHz
        float best = 0.0f, bestHz = 0.0f;
        for (float f = 1.35f * 700.0f / tau; f <= 1700.0f; f += 25.0f)
        {
            float e = 0.0f;
            for (int k = 1; k * 150.0f < 2400.0f; ++k)
            {
                const float h = level (out, 150.0f * (float) k, a, b, sr);
                const float d = (f - 150.0f * (float) k) / 120.0f;
                e += h * h * std::exp (-d * d);
            }
            if (e > best) best = e, bestHz = f;
        }
        REQUIRE (bestHz == Approx (1200.0f / tau).epsilon (tau > 1.0f ? 0.04 : 0.08));
        REQUIRE (yinHz (out, a, b, sr) == Approx (150.0f).epsilon (0.005));
    }
}

TEST_CASE ("Throat: the air band above 6 kHz stays within 1 dB while F1 moves")
{
    const double sr = 48000.0;
    const auto in = vowelAir (96000, 150.0f, sr);
    const size_t a = at (1.0), b = at (1.9);
    const size_t d = (size_t) (VoiceCore::lookaheadFor (sr) + VoiceCore::fftSizeFor (sr) / 8);
    const float ref = airBandDb (in.l, a - d, b - d, sr);
    for (float tau : { 1.2f, 0.85f })
    {
        const auto out = warpRun (in, sr, { tau, 1.0f });
        const float diff = airBandDb (out, a, b, sr) - ref;
        INFO ("tau " << tau << " air band change " << diff << " dB");
        REQUIRE (std::fabs (diff) < 1.0f);
    }
    // comparison only (no assertion): the v0.5 uniform Formant shift at +-3.2 st
    for (float st : { 3.2f, -3.2f })
    {
        const auto out = warpRun (in, sr, {}, std::exp2 (st / 12.0f));
        std::printf ("[Throat] v0.5 uniform formant %+.1f st: air band change %.2f dB\n", (double) st, (double) (airBandDb (out, a, b, sr) - ref));
    }
}

TEST_CASE ("Throat: 100 % is an exact delay of M samples")
{
    const double sr = 48000.0;
    const int envN = VoiceCore::fftSizeFor (sr);
    SpectralEnvelope env;
    env.prepare (envN, sr);
    const auto v = vowel (envN, 150.0f, sr);
    env.analyse (v.l.data(), (float) (sr / 150.0));
    FormantFilter ff;
    ff.prepare (sr, envN);
    ff.designWarp (env, { 1.0f, 1.0f });
    ff.snap();
    const int M = ff.latency();
    std::vector<float> h ((size_t) (2 * M + 8));
    for (size_t i = 0; i < h.size(); ++i)
    {
        ff.tick();
        h[i] = ff.process (0, i == 0 ? 1.0f : 0.0f);
    }
    for (size_t i = 0; i < h.size(); ++i)
        REQUIRE (h[i] == ((int) i == M ? 1.0f : 0.0f));
}

// ---------------------------------------------------------------------------------------------------------------------
// Task 5: Tune automatic correction
// ---------------------------------------------------------------------------------------------------------------------
namespace
{
constexpr double kD3 = 146.8324; // MIDI 50

Tune::Params tuneP()
{
    Tune::Params p;
    p.speedMs = 20.0f;
    p.natural = 0.0f;
    return p;
}

Stereo tuneThrough (const Tune::Params& p, Stereo in, double sr = 48000.0, const std::function<void (size_t, Tune&)>& before = {})
{
    Tune t;
    t.setParams (p);
    t.prepare (sr, kBlock);
    run (t, in, [&] (size_t i) { if (before) before (i, t); });
    return in;
}

double centsOf (double hz, double ref) { return 1200.0 * std::log2 (hz / ref); }

/** Silence for `lead` seconds, then a vowel (so a voice onset is known). */
Stereo vowelAfter (double lead, double total, float f0, double sr = 48000.0)
{
    const size_t l = (size_t) (lead * sr);
    Stereo v = vowel ((int) (total * sr) - (int) l, f0, sr);
    Stereo s ((int) (total * sr));
    for (size_t i = 0; i < v.l.size(); ++i) s.l[l + i] = s.r[l + i] = v.l[i];
    return s;
}

/** Mean and worst |cents - ref| of YIN frames whose whole span lies in [from, to). */
struct CentsStat { double mean = 0.0, worst = 0.0; int n = 0; };
CentsStat centsStat (const std::vector<float>& v, double sr, size_t from, size_t to, double refHz, int win = 1024)
{
    CentsStat st;
    for (const auto& f : yinTrack (v, sr, from, to, win))
    {
        const double c = centsOf (f.hz, refHz);
        st.mean += c;
        st.worst = std::max (st.worst, std::fabs (c));
        ++st.n;
    }
    if (st.n > 0) st.mean /= st.n;
    return st;
}
} // namespace

TEST_CASE ("Tune: a held note 30 cents sharp lands within 3 cents of the scale note")
{
    const double sr = 48000.0;
    const auto in = vowel (96000, (float) (kD3 * std::pow (2.0, 30.0 / 1200.0)), sr);
    const auto out = tuneThrough (tuneP(), in);
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    const auto st = centsStat (out.l, sr, at (0.3) + lat, at (1.9), kD3);
    INFO ("frames " << st.n << " mean " << st.mean << " worst " << st.worst);
    REQUIRE (st.n > 20);
    REQUIRE (std::fabs (st.mean) < 3.0);
    REQUIRE (st.worst < 6.0);
}

TEST_CASE ("Tune: Speed sets how long the glide takes")
{
    const double sr = 48000.0;
    const float f0 = (float) (kD3 * std::pow (2.0, 30.0 / 1200.0));
    const auto in = vowelAfter (0.3, 1.5, f0);
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    const size_t t0 = at (0.3) + lat; // voice onset in the output
    {
        auto p = tuneP();
        p.speedMs = 200.0f;
        const auto out = tuneThrough (p, in);
        const auto fr = yinTrack (out.l, sr, t0, at (1.4));
        REQUIRE_FALSE (fr.empty());
        const YinFrame* best = &fr[0];
        for (const auto& f : fr) if (std::fabs (f.centre - (double) (t0 + at (0.1))) < std::fabs (best->centre - (double) (t0 + at (0.1)))) best = &f;
        const double err = centsOf (best->hz, kD3);
        INFO ("remaining error at +100 ms: " << err << " cents");
        REQUIRE (err > 0.35 * 30.0);
        REQUIRE (err < 0.75 * 30.0);
    }
    {
        auto p = tuneP();
        p.speedMs = 0.0f;
        const auto out = tuneThrough (p, in);
        const auto fr = yinTrack (out.l, sr, t0, at (1.4));
        // Ruling (Task 5): the detector needs ~22 ms of voice before it reports a pitch, so "10 ms" is counted from the first frame
        // that lies wholly after the onset + 40 ms (the plan's literal 10 ms after the onset is before the pitch is known).
        const YinFrame* first = nullptr;
        for (const auto& f : fr) if (f.centre - f.halfSpan >= (double) (t0 + at (0.04))) { first = &f; break; }
        REQUIRE (first != nullptr);
        INFO ("error 40 ms after the onset: " << centsOf (first->hz, kD3) << " cents");
        REQUIRE (std::fabs (centsOf (first->hz, kD3)) < 3.0);
    }
}

TEST_CASE ("Tune: Natural keeps the singer's vibrato and still centres the note")
{
    const double sr = 48000.0;
    const auto in = vibratoVowel (96000, (float) (kD3 * std::pow (2.0, 30.0 / 1200.0)), 40.0, 5.5, sr);
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    auto depthOf = [&] (const Stereo& out, double& mean)
    {
        std::vector<double> c;
        for (const auto& f : yinTrack (out.l, sr, at (0.6) + lat, at (1.9), 512)) c.push_back (centsOf (f.hz, kD3));
        mean = 0.0;
        for (double x : c) mean += x;
        mean /= (double) c.size();
        double var = 0.0;
        for (double x : c) var += (x - mean) * (x - mean);
        return std::sqrt (2.0) * std::sqrt (var / (double) c.size());
    };
    {
        auto p = tuneP();
        p.natural = 1.0f;
        double mean;
        const double depth = depthOf (tuneThrough (p, in), mean);
        INFO ("Natural 100 %: mean " << mean << " depth " << depth);
        REQUIRE (std::fabs (mean) < 3.0);
        REQUIRE (std::fabs (depth - 40.0) < 6.0);
    }
    {
        auto p = tuneP();
        p.natural = 0.0f;
        p.speedMs = 0.0f;
        double mean;
        const double depth = depthOf (tuneThrough (p, in), mean);
        INFO ("Natural 0 %, Speed 0: depth " << depth);
        REQUIRE (depth < 10.0);
    }
}

TEST_CASE ("Tune: a pitch hovering on a note boundary does not flip notes")
{
    const double sr = 48000.0;
    const auto in = vibratoVowel (144000, (float) (kD3 * std::pow (2.0, 50.0 / 1200.0)), 15.0, 1.0, sr);
    int changes = 0, last = -1, seen = 0;
    bool onlyDorDsharp = true;
    const auto out = tuneThrough (tuneP(), in, sr, [&] (size_t i, Tune& t)
    {
        if (i < at (0.4)) return;
        const int n = t.targetMidi();
        if (n < 0) return;
        ++seen;
        onlyDorDsharp = onlyDorDsharp && (n == 50 || n == 51);
        if (last >= 0 && n != last) ++changes;
        last = n;
    });
    INFO ("blocks with a target " << seen << ", changes " << changes);
    REQUIRE (seen > 100);
    REQUIRE (onlyDorDsharp);
    REQUIRE (changes <= 1);
    REQUIRE (maxStep (out.l) < 1.5f * maxStep (in.l) + 0.005f);
}

TEST_CASE ("Tune: within Tolerance the voice passes untouched")
{
    const double sr = 48000.0;
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    {
        const auto in = vowel (96000, (float) (kD3 * std::pow (2.0, 10.0 / 1200.0)), sr);
        auto p = tuneP();
        p.tolCents = 15.0f;
        const auto out = tuneThrough (p, in);
        float worst = 0.0f;
        for (size_t i = lat; i < in.l.size(); ++i) worst = std::max (worst, std::fabs (out.l[i] - in.l[i - lat]));
        INFO ("worst difference " << worst);
        REQUIRE (worst < 1.0e-6f);
    }
    {
        const auto in = vowel (96000, (float) (kD3 * std::pow (2.0, 20.0 / 1200.0)), sr);
        auto p = tuneP();
        p.tolCents = 15.0f;
        const auto st = centsStat (tuneThrough (p, in).l, sr, at (0.5) + lat, at (1.9), kD3);
        INFO ("20 cents sharp, Tolerance 15: mean " << st.mean);
        REQUIRE (st.n > 10);
        REQUIRE (std::fabs (st.mean) < 3.0);
    }
}

TEST_CASE ("Tune: Key, Scale and the Custom note set choose the target")
{
    using S = Tune::Scale;
    const std::uint16_t none = 0x0FFF;
    REQUIRE (Tune::targetNote (61.3f, -1, 0, S::major, none, 0.0f) == 62);
    REQUIRE (Tune::targetNote (63.4f, -1, 0, S::harmonicMinor, none, 0.0f) == 63);
    REQUIRE (Tune::targetNote (60.4f, -1, 0, S::chromatic, none, 0.0f) == 60);
    REQUIRE (Tune::targetNote (60.6f, -1, 0, S::chromatic, none, 0.0f) == 61);
    REQUIRE (Tune::targetNote (61.5f, -1, 0, S::chromatic, none, 0.0f) == 62);   // a tie goes up (v0.4 Ruling A7)
    REQUIRE (Tune::targetNote (61.0f, -1, 0, S::major, none, 0.0f) == 62);       // tie between C and D goes up
    REQUIRE (Tune::targetNote (61.3f, -1, 2, S::major, none, 0.0f) == 61);       // D major has C#
    REQUIRE (Tune::targetNote (61.3f, -1, 0, S::blues, none, 0.0f) == 60);
    REQUIRE (Tune::targetNote (63.3f, -1, 0, S::wholeTone, none, 0.0f) == 64);
    const std::uint16_t ceg = (1u << 0) | (1u << 4) | (1u << 7);
    REQUIRE (Tune::targetNote (62.9f, -1, 0, S::custom, ceg, 0.0f) == 64);
    REQUIRE (Tune::targetNote (61.9f, -1, 0, S::custom, ceg, 0.0f) == 60);
    REQUIRE (Tune::targetNote (62.0f, -1, 0, S::custom, ceg, 0.0f) == 64);
    REQUIRE (Tune::targetNote (74.6f, -1, 5, S::custom, ceg, 0.0f) == 76);        // a Custom set is absolute: the key does not move it
    REQUIRE (Tune::targetNote (62.6f, -1, 0, S::custom, 0, 0.0f) == -1);          // an empty set means no correction
    REQUIRE (Tune::targetNote (62.6f, 62, 0, S::custom, 0, 20.0f) == -1);
    // hysteresis: the old note is kept until the pitch is past the boundary by h
    REQUIRE (Tune::targetNote (62.6f, 62, 0, S::chromatic, none, 20.0f) == 62);   // 10 cents past the 62.5 boundary < 20
    REQUIRE (Tune::targetNote (62.6f, -1, 0, S::chromatic, none, 20.0f) == 63);   // no old note: the nearest
    REQUIRE (Tune::targetNote (62.75f, 62, 0, S::chromatic, none, 20.0f) == 63);  // 25 cents past
    REQUIRE (Tune::targetNote (61.4f, 62, 0, S::chromatic, none, 20.0f) == 62);   // below: 62 -> 61 boundary 61.5, 10 past
    REQUIRE (Tune::targetNote (61.2f, 62, 0, S::chromatic, none, 20.0f) == 61);
    REQUIRE (Tune::targetNote (63.0f, 62, 0, S::major, none, 20.0f) == 62);       // C major: 62 to 64, boundary 63, so 63.0 stays 62
    REQUIRE (Tune::targetNote (63.3f, 62, 0, S::major, none, 20.0f) == 64);       // 30 cents past the boundary 63: moves
}

TEST_CASE ("Tune: correction keeps the formants within 4 %")
{
    const double sr = 48000.0;
    const auto in = vowel (96000, 150.0f, sr);
    auto p = tuneP();
    p.scale = Tune::Scale::custom;
    p.customMask = 1u << 1; // C# only: 150 Hz (MIDI 50.5) goes to C#3 = 138.59 Hz
    const auto out = tuneThrough (p, in);
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    const float f0Out = (float) (440.0 * std::pow (2.0, (49.0 - 69.0) / 12.0));
    REQUIRE (yinHz (out.l, at (1.0), at (1.9), sr) == Approx (f0Out).epsilon (0.01));
    // envelopePeakHz samples the envelope only at the harmonics, so its reading depends on f0; the input's formants are the fixed 700 Hz
    // and 1.2 kHz humps, so the reference is the same vowel sung at the target pitch (what a singer on that note would give).
    const auto ref = vowel (96000, f0Out, sr);
    const float pRef = envelopePeakHz (ref.l, f0Out, at (1.0), at (1.9), sr);
    const float pIn = envelopePeakHz (in.l, 150.0f, at (1.0) - lat, at (1.9) - lat, sr);
    const float pOut = envelopePeakHz (out.l, f0Out, at (1.0), at (1.9), sr);
    INFO ("envelope peak: input " << pIn << ", vowel sung at the target " << pRef << ", output " << pOut);
    REQUIRE (pOut == Approx (pRef).epsilon (0.04));
    REQUIRE (pOut == Approx (pIn).epsilon (0.08));
}

TEST_CASE ("Tune: noise and breaths pass unshifted and do not warble")
{
    const double sr = 48000.0;
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    {
        const auto in = whiteFs (96000, 0.2f, sr);
        const auto out = tuneThrough (tuneP(), in);
        REQUIRE (xcorrLag (out.l, in.l, (int) lat - 8, (int) lat + 8, at (0.5), at (1.5)) == (int) lat);
        REQUIRE (autocorrMax (out.l, at (0.5), at (1.5), 20, 800) < 0.1f);
        const float dbDiff = gainToDb (rms (out.l, at (0.5), at (1.5)) / rms (in.l, at (0.5) - lat, at (1.5) - lat));
        INFO ("noise level change " << dbDiff << " dB");
        REQUIRE (std::fabs (dbDiff) < 1.0f);
    }
    {
        Speech sp (sr);
        const auto out = tuneThrough (tuneP(), sp.s);
        const size_t a = at (0.62), b = at (0.68);
        REQUIRE (autocorrMax (out.l, a + lat, b + lat, 40, 600) < 0.1f);
        const float dbDiff = gainToDb (rms (out.l, a + lat, b + lat) / rms (sp.s.l, a, b));
        INFO ("fricative level change " << dbDiff << " dB");
        REQUIRE (std::fabs (dbDiff) < 1.0f);
    }
}

TEST_CASE ("Tune: latency() equals the shared latency and Mix 0 is the input delayed exactly")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        Tune t;
        t.setParams (tuneP());
        t.prepare (sr, kBlock);
        REQUIRE (t.latency() == Morph::latencyFor (sr));
        if (sr == 48000.0) REQUIRE (t.latency() == 1088);
        auto p = tuneP();
        p.mix = 0.0f;
        const auto in = vowel ((int) sr, 150.0f, sr);
        const auto out = tuneThrough (p, in, sr);
        const size_t lat = (size_t) t.latency();
        float worst = 0.0f;
        for (size_t i = 0; i < in.l.size(); ++i)
        {
            const float ref = i < lat ? 0.0f : in.l[i - lat];
            worst = std::max ({ worst, std::fabs (out.l[i] - ref), std::fabs (out.r[i] - ref) });
        }
        INFO ("sr " << sr);
        REQUIRE (worst == 0.0f);
    }
}

TEST_CASE ("Tune: a held MIDI key becomes the target")
{
    const double sr = 48000.0;
    const auto in = vowel (96000, 155.0f, sr);
    auto p = tuneP();
    p.midiTarget = true;
    const auto out = tuneThrough (p, in, sr, [] (size_t i, Tune& t) { if (i == 0) t.noteOn (50); });
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    const auto st = centsStat (out.l, sr, at (0.5) + lat, at (1.9), kD3);
    INFO ("mean " << st.mean << " worst " << st.worst);
    REQUIRE (st.n > 10);
    REQUIRE (std::fabs (st.mean) < 3.0);
}

TEST_CASE ("Tune: silent, DC-free, finite and lets go at 44.1, 48 and 96 kHz")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
        for (int setting = 0; setting < 2; ++setting)
        {
            auto p = tuneP();
            p.throat = setting == 0 ? 1.2f : 0.85f;
            p.natural = setting == 0 ? 0.0f : 1.0f;
            p.speedMs = setting == 0 ? 0.0f : 80.0f;
            INFO ("sr " << sr << " setting " << setting);
            Tune t;
            t.setParams (p);
            t.prepare (sr, kBlock);
            const int s1 = (int) sr;
            auto a = Stereo (s1);
            run (t, a);
            REQUIRE (peak (a.l) < 1e-6f);
            REQUIRE (peak (a.r) < 1e-6f);
            auto b = squareFs (s1, sr);
            run (t, b);
            REQUIRE (allFinite (b));
            REQUIRE (peak (b.l) < 4.0f);
            auto c = dcFs (2 * s1, 0.5f);
            run (t, c);
            REQUIRE (allFinite (c));
            double mean = 0.0;
            for (int i = s1; i < 2 * s1; ++i) mean += c.l[(size_t) i];
            // Ruling (Task 5): the Tolerance identity path is the raw delayed input (test 5, 1e-6), so a DC offset passes like it does at
            // Mix 0; the check is that DC is not amplified and nothing else is added.
            REQUIRE (std::fabs (mean / s1) < 0.5 + 1e-3);
            auto d = Stereo (s1);
            run (t, d);
            REQUIRE (peak (d.l, (size_t) s1 / 2) < 1e-6f);
            REQUIRE (peak (d.r, (size_t) s1 / 2) < 1e-6f);
        }
}

TEST_CASE ("Tune: correction with Throat 120 % processes 1 s of 48 kHz stereo in under 250 ms")
{
    auto p = tuneP();
    p.throat = 1.2f;
    p.natural = 0.5f;
    Tune t;
    t.setParams (p);
    t.prepare (48000.0, kBlock);
    auto s = vowel (48000, (float) (kD3 * std::pow (2.0, 30.0 / 1200.0)), 48000.0);
    const auto t0 = std::chrono::steady_clock::now();
    run (t, s);
    const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
    WARN ("Tune CPU (lead, Throat 120 %) " << ms << " ms per 1 s");
    REQUIRE (ms < 250.0);
}
