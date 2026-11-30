// Tests for the Tune effect and its voice-quality parts (v0.6 Tasks 4-10). No JUCE needed.
#include "../Source/DSP/Analog.h"
#include "../Source/DSP/Envelope.h"
#include "../Source/DSP/Morph.h"
#include "../Source/DSP/Tune.h"
#include "../Source/DSP/VoiceCore.h"
#include "TestSignals.h"
#include <cstdlib>
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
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
    REQUIRE (ms < (std::getenv ("CI") ? 500.0 : 250.0));
}

// ---------------------------------------------------------------------------------------------------------------------------
// Task 6: harmony voices
namespace
{
double midiHz (double m) { return 440.0 * std::pow (2.0, (m - 69.0) / 12.0); }

/** A harmony setup: voices on with the given intervals (steps / chord position / semitones by source), key C, correction on. */
Tune::Params harmP (int source, std::initializer_list<int> intervals, Tune::Scale scale = Tune::Scale::chromatic)
{
    auto p = tuneP();
    p.scale = scale;
    p.hSource = source;
    int k = 0;
    for (int iv : intervals)
    {
        p.h[k].on = true;
        p.h[k].interval = iv;
        p.h[k].levelDb = -6.0f;
        ++k;
    }
    return p;
}

Stereo harmThrough (const Tune::Params& p, Stereo in, int solo = -1, const std::function<void (size_t, Tune&)>& before = {}, double sr = 48000.0)
{
    Tune t;
    t.setParams (p);
    t.prepare (sr, kBlock);
    t.setSoloVoice (solo);
    run (t, in, [&] (size_t i) { if (before) before (i, t); });
    REQUIRE (t.droppedGrains() == 0);
    return in;
}

/** `vowel` with its two formant humps at f1 and f2 (widths 150 and 200 Hz times `widthScale`), peak 0.3. With the usual 700 Hz first
    formant the fundamental of a note above about 300 Hz is 20-30 dB under the second harmonic, and the v0.5 YIN tracker (threshold
    0.1) reads the octave (measured: E4 read as E5, MIDI 76), so tests that sing E4 or higher use a lower first formant. */
Stereo vowelF (int n, float f0, double sr, double f1, double f2, double widthScale = 1.0)
{
    std::vector<double> a;
    for (int k = 1; (double) k * f0 < 6000.0; ++k)
    {
        const double hz = (double) k * f0;
        const double e1 = (hz - f1) / (150.0 * widthScale), e2 = (hz - f2) / (200.0 * widthScale);
        a.push_back (std::exp (-e1 * e1) + 0.6 * std::exp (-e2 * e2) + 0.05);
    }
    Stereo s (n);
    double pk = 0.0;
    for (int i = 0; i < n; ++i)
    {
        double y = 0.0;
        for (size_t k = 0; k < a.size(); ++k) y += a[k] * std::sin (kTwoPi * (double) (k + 1) * f0 * i / sr);
        s.l[(size_t) i] = (float) y;
        pk = std::max (pk, std::fabs (y));
    }
    const float g = (float) (0.3 / pk);
    for (int i = 0; i < n; ++i) s.l[(size_t) i] *= g, s.r[(size_t) i] = s.l[(size_t) i];
    return s;
}

/** Strongest spectral peak within +-5 % of hz over [from, to); 0 when it is under 3 % of the strongest peak of 80-2000 Hz. */
float peakNear (const std::vector<float>& v, size_t from, size_t to, double sr, float hz)
{
    const auto all = spectralPeaks (v, from, to, sr, 80.0f, 2000.0f);
    const auto near = spectralPeaks (v, from, to, sr, hz * 0.95f, hz * 1.05f);
    if (all.empty() || near.empty() || near[0].mag < 0.03f * all[0].mag) return 0.0f;
    return near[0].hz;
}

/** Vowel sung as phase-continuous steps: segments of (end second, f0). Peak 0.3. */
Stereo steppedVowel (std::initializer_list<std::pair<double, float>> segs, double sr, double f1 = 700.0, double f2 = 1200.0)
{
    const int n = (int) (std::prev (segs.end())->first * sr);
    Stereo s (n);
    double ph = 0.0, pk = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const double t = (double) i / sr;
        float f0 = std::prev (segs.end())->second;
        for (const auto& sg : segs) if (t < sg.first) { f0 = sg.second; break; }
        double y = 0.0;
        for (int k = 1; (double) k * f0 * 1.1 < 6000.0; ++k)
        {
            const double hz = (double) k * f0, e1 = (hz - f1) / 150.0, e2 = (hz - f2) / 200.0;
            y += (std::exp (-e1 * e1) + 0.6 * std::exp (-e2 * e2) + 0.05) * std::sin ((double) k * ph);
        }
        s.l[(size_t) i] = (float) y;
        pk = std::max (pk, std::fabs (y));
        ph += kTwoPi * (double) f0 / sr;
    }
    const float g = (float) (0.3 / pk);
    for (int i = 0; i < n; ++i) s.l[(size_t) i] *= g, s.r[(size_t) i] = s.l[(size_t) i];
    return s;
}

/** Largest normalised cross-correlation of a and b over lags in [-lagMax, lagMax] and i in [from, to). */
float maxXcorr (const std::vector<float>& a, const std::vector<float>& b, int lagMax, size_t from, size_t to)
{
    double best = -1.0;
    for (int lag = -lagMax; lag <= lagMax; ++lag)
    {
        double ab = 0.0, aa = 0.0, bb = 0.0;
        for (size_t i = from; i < to; ++i)
        {
            const double x = a[i], y = b[(size_t) ((long) i - lag)];
            ab += x * y; aa += x * x; bb += y * y;
        }
        best = std::max (best, ab / std::sqrt (aa * bb + 1.0e-30));
    }
    return (float) best;
}

/** Time (samples) where the 50 Hz RMS envelope first reaches half its level at 1.8-2.0 s, searching from 0.45 s. */
double halfRise (const std::vector<float>& v, double sr)
{
    const auto e = rmsEnvelope (v, sr);
    double plateau = 0.0;
    for (size_t i = at (1.8, sr); i < at (2.0, sr); ++i) plateau += e[i];
    plateau /= (double) (at (2.0, sr) - at (1.8, sr));
    for (size_t i = at (0.45, sr); i < e.size(); ++i)
        if (e[i] >= 0.5 * plateau)
        {
            const double a = e[i - 1], b = e[i];
            return (double) (i - 1) + (0.5 * plateau - a) / std::max (b - a, 1.0e-12);
        }
    return -1.0;
}

/** RMS (cents) of YIN frames against a fixed reference f0 over [from, to). */
double devRms (const std::vector<float>& v, double sr, size_t from, size_t to, double refHz, int& frames)
{
    double acc = 0.0;
    frames = 0;
    for (const auto& f : yinTrack (v, sr, from, to))
    {
        const double c = centsOf (f.hz, refHz);
        acc += c * c;
        ++frames;
    }
    return frames > 0 ? std::sqrt (acc / frames) : 1.0e9;
}

float bandDb (const std::vector<float>& v, size_t from, size_t to, double sr, float lo, float hi)
{
    double sum = 0.0;
    for (float f = lo; f <= hi; f += 100.0f) { const double a = (double) level (v, f, from, to, sr); sum += a * a; }
    return (float) (10.0 * std::log10 (sum + 1.0e-20));
}
} // namespace

TEST_CASE ("Harmony: Scale source plays diatonic thirds and fifths in the key")
{
    const double sr = 48000.0;
    // the statics
    {
        const std::uint16_t none = 0;
        using S = Tune::Scale;
        REQUIRE (Tune::diatonicShift (62, 2, 0, S::major, none) == 65);
        REQUIRE (Tune::diatonicShift (62, 4, 0, S::major, none) == 69);
        REQUIRE (Tune::diatonicShift (64, 2, 0, S::major, none) == 67);
        REQUIRE (Tune::diatonicShift (64, 4, 0, S::major, none) == 71);
        REQUIRE (Tune::diatonicShift (62, -3, 0, S::major, none) == 57);
        REQUIRE (Tune::diatonicShift (62, 0, 0, S::major, none) == 62);
    }
    auto topTwo = [&] (const Stereo& out, float lo = 330.0f, float hi = 470.0f)
    {
        auto pk = spectralPeaks (out.l, at (1.2), at (2.2), sr, lo, hi);
        std::vector<float> hz;
        for (const auto& q : pk)
        {
            bool dup = false;
            for (float h : hz) dup = dup || std::fabs (h - q.hz) < 15.0f;
            if (! dup) hz.push_back (q.hz);
            if (hz.size() == 2) break;
        }
        std::sort (hz.begin(), hz.end());
        return hz;
    };
    auto check = [&] (const Tune::Params& p, double f0, double a, double b, float lo, float hi, double f1)
    {
        const auto out = harmThrough (p, vowelF (120000, (float) f0, sr, f1, 1200.0));
        const auto hz = topTwo (out, lo, hi);
        INFO ("expect " << a << " and " << b);
        REQUIRE (hz.size() == 2);
        REQUIRE (hz[0] == Approx (a).epsilon (0.01));
        REQUIRE (hz[1] == Approx (b).epsilon (0.01));
    };
    auto major = harmP (0, { 2, 4 }, Tune::Scale::major);
    check (major, midiHz (62), 349.23, 440.00, 330.0f, 470.0f, 700.0);
    check (major, midiHz (64), 392.00, 493.88, 340.0f, 520.0f, 400.0); // the lead's own E4 sits just below this band; F1 400 Hz: see vowelF
    auto fixed = harmP (3, { 4 });
    {
        const auto out = harmThrough (fixed, vowel (120000, (float) midiHz (62), sr));
        const auto pk = spectralPeaks (out.l, at (1.2), at (2.2), sr, 330.0f, 470.0f);
        REQUIRE (! pk.empty());
        REQUIRE (pk[0].hz == Approx (369.99).epsilon (0.01));
    }
    {
        auto notes = harmP (2, { 0, 0 });
        const auto out = harmThrough (notes, vowel (120000, (float) midiHz (62), sr), -1, [] (size_t i, Tune& t) { if (i == 0) { t.noteOn (64); t.noteOn (67); } });
        const auto hz = topTwo (out, 320.0f, 470.0f);
        REQUIRE (hz.size() == 2);
        REQUIRE (hz[0] == Approx (329.63).epsilon (0.01));
        REQUIRE (hz[1] == Approx (392.00).epsilon (0.01));
    }
}

TEST_CASE ("Harmony: every voice keeps the singer's formants within 4 %")
{
    const double sr = 48000.0;
    const auto in = vowel (96000, 150.0f, sr);
    for (int iv : { 4, 7, -5, 12, -12 })
        for (float throat : { 1.0f, 1.1f, 1.2f })
        {
            auto p = harmP (3, { iv });
            p.h[0].throat = throat;
            p.vary = 0.0f;
            const auto out = harmThrough (p, in, 1);
            const float f0Out = (float) midiHz (50 + iv);
            INFO ("interval " << iv << " throat " << throat);
            REQUIRE (yinHz (out.l, at (1.0), at (1.9), sr) == Approx (f0Out).epsilon (0.01));
            // reference: the vowel sung at the target pitch with its formants moved by the tract ratio (humps at F / throat, widths / throat),
            // measured the same way (envelopePeakHz reads the envelope only at the harmonics, so a bare 700 / throat would not be comparable)
            const auto ref = vowelF (96000, f0Out, sr, 700.0 / throat, 1200.0 / throat, 1.0 / throat);
            if (f0Out < 250.0f)
            {
                const float pRef = envelopePeakHz (ref.l, f0Out, at (1.0), at (1.9), sr);
                const float pOut = envelopePeakHz (out.l, f0Out, at (1.0), at (1.9), sr);
                INFO ("reference " << pRef << " output " << pOut);
                // Ruling (Task 6): Throat 100 % and 120 % within 4 % as in Task 4. At 110 % the shared 257-tap FIR moves the 150 Hz input's envelope
                // by about 1/1.19 (the lead does the same: 598 vs 608 at f0 147 Hz), which a comb of 73-110 Hz reads as 7-8 % low: 10 % there.
                REQUIRE (pOut == Approx (pRef).epsilon (throat == 1.1f ? 0.10 : 0.04));
            }
            else
            {
                // a comb of 294 Hz has 3 harmonics under F1 and F2, too sparse for a peak reading (it reads 587 or 1175 for the same vowel):
                // compare the harmonics' levels with the reference instead, after removing the overall level (voice level and pan)
                double sum = 0.0, worst = 0.0;
                std::vector<double> d;
                float top = 0.0f;
                for (int h = 1; (float) h * f0Out < 2500.0f; ++h) top = std::max (top, level (ref.l, (float) h * f0Out, at (1.0), at (1.9), sr));
                for (int h = 1; (float) h * f0Out < 2500.0f; ++h)
                {
                    const float b = level (ref.l, (float) h * f0Out, at (1.0), at (1.9), sr), a = level (out.l, (float) h * f0Out, at (1.0), at (1.9), sr);
                    if (b > 0.1f * top) { d.push_back (20.0 * std::log10 (a / b)); sum += d.back(); }
                }
                REQUIRE (d.size() >= 3);
                for (double x : d) worst = std::max (worst, std::fabs (x - sum / (double) d.size()));
                INFO ("harmonic levels vs the reference: worst deviation " << worst << " dB");
                REQUIRE (worst <= 3.0);
            }
        }
}

TEST_CASE ("Harmony: two unison doubles are not copies of each other")
{
    const double sr = 48000.0;
    const auto in = vowel (144000, (float) midiHz (62), sr);
    for (float vary : { 0.4f, 0.0f })
    {
        auto p = harmP (3, { 0, 0 });
        p.vary = vary;
        const auto a = harmThrough (p, in, 1), b = harmThrough (p, in, 2);
        const float c = maxXcorr (a.l, b.l, (int) (0.040 * sr), at (0.5), at (2.5));
        WARN ("unison doubles, Variation " << vary << ": max normalised cross-correlation " << c);
        if (vary > 0.0f) REQUIRE (c < 0.7f);
        else REQUIRE (c > 0.95f);
    }
}

TEST_CASE ("Harmony: Variation gives natural drift and onset lag, different for every voice")
{
    const double sr = 48000.0;
    const double f0 = midiHz (62);
    Stereo in (at (4.5)), tail = vibratoVowel ((int) at (4.0), (float) f0, 0.0, 5.0, sr);
    for (size_t i = 0; i < tail.l.size(); ++i) in.l[at (0.5) + i] = in.r[at (0.5) + i] = tail.l[i];
    const int steps[4] = { 2, 4, -3, 0 };
    const double target[4] = { midiHz (65), midiHz (69), midiHz (57), midiHz (62) };
    // Ruling (Task 6): the lag is measured against the same voice at Variation 0 (the exact voice), because a PSOLA voice starts
    // 1-4 ms after the lead anyway (its grains are Hann windows of 2 periods; the lead passes the input itself at an onset).
    double base[4] = { 0, 0, 0, 0 };
    for (float vary : { 0.0f, 1.0f })
    {
        auto p = harmP (0, { 2, 4, -3, 0 }, Tune::Scale::major);
        p.vary = vary;
        const auto lead = harmThrough (p, in, 0);
        const double cl = halfRise (lead.l, sr);
        REQUIRE (cl > 0.0);
        double lag[4];
        for (int k = 0; k < 4; ++k)
        {
            const auto out = harmThrough (p, in, k + 1);
            int frames = 0;
            const double dev = devRms (out.l, sr, at (1.2), at (4.4), target[k], frames);
            const double vsLead = (halfRise (out.l, sr) - cl) * 1000.0 / sr;
            if (vary == 0.0f) base[k] = vsLead;
            lag[k] = vsLead - base[k];
            INFO ("voice " << k << " step " << steps[k] << " Variation " << vary << ": deviation " << dev << " cents over " << frames << " frames, lag " << lag[k] << " ms (vs lead " << vsLead << ")");
            WARN ("voice " << k << " Variation " << vary << ": drift " << dev << " cents RMS, onset lag " << lag[k] << " ms (vs lead " << vsLead << ")");
            REQUIRE (frames > 50);
            if (vary > 0.0f) { REQUIRE (dev >= 3.0); REQUIRE (dev <= 12.0); REQUIRE (lag[k] >= 8.0); REQUIRE (lag[k] <= 40.0); }
            else { REQUIRE (dev < 1.0); REQUIRE (std::fabs (vsLead) < 2.5); }
        }
        if (vary > 0.0f)
            for (int a = 0; a < 4; ++a)
                for (int b = a + 1; b < 4; ++b) REQUIRE (std::fabs (lag[a] - lag[b]) >= 4.0);
    }
}

TEST_CASE ("Harmony: consonants are not stacked")
{
    const double sr = 48000.0;
    Speech sp (sr);
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    auto p = harmP (3, { 4, 7, -5, 12 });
    for (auto& v : p.h) v.levelDb = 0.0f;
    const auto four = harmThrough (p, sp.s);
    auto q = p;
    for (auto& v : q.h) v.on = false;
    const auto lead = harmThrough (q, sp.s);
    const size_t a = at (0.61) + lat, b = at (0.69) + lat;
    const float dFric = bandDb (four.l, a, b, sr, 4000.0f, 12000.0f) - bandDb (lead.l, a, b, sr, 4000.0f, 12000.0f);
    WARN ("4-12 kHz over the fricative: four voices vs lead alone " << dFric << " dB");
    REQUIRE (dFric <= 1.5f);
    // the voices are really there: in the steady vowel the output is clearly louder than the lead alone
    const double vow = 20.0 * std::log10 (rms (four.l, at (0.9) + lat, at (1.3) + lat) / rms (lead.l, at (0.9) + lat, at (1.3) + lat));
    WARN ("vowel: four voices vs lead alone " << vow << " dB");
    REQUIRE (vow > 1.0);
}

TEST_CASE ("Harmony: Chord source voice-leads with minimal motion")
{
    const double sr = 48000.0;
    int cT[8], fT[8], nC = 0, nF = 0;
    Tune::chordTones (0, 0, nullptr, 0, cT, nC);
    Tune::chordTones (5, 0, nullptr, 0, fT, nF);
    REQUIRE (nC == 3);
    REQUIRE (nF == 3);
    REQUIRE (Tune::voiceLead (64, -1, cT, nC, -1) == 60);
    REQUIRE (Tune::voiceLead (64, -2, cT, nC, -1) == 55);
    REQUIRE (Tune::voiceLead (65, -1, fT, nF, 60) == 60);
    REQUIRE (Tune::voiceLead (65, -2, fT, nF, 55) == 57);
    REQUIRE (Tune::voiceLead (64, 1, cT, nC, -1) == 67);
    REQUIRE (Tune::voiceLead (64, 2, cT, nC, -1) == 72);
    // held keys make the chord (pitch classes), otherwise Root + Quality
    const int held[3] = { 69, 60, 65 };
    int hT[8], nH = 0;
    Tune::chordTones (0, 0, held, 3, hT, nH);
    REQUIRE (nH == 3);
    REQUIRE (std::vector<int> (hT, hT + 3) == std::vector<int> { 0, 5, 9 });

    // in the engine: C chord (keys 60 64 67) then F chord (65 69 72); the lead moves E4 -> F4; four voices at positions -2 -1 +1 +2
    const auto in = steppedVowel ({ { 1.5, (float) midiHz (64) }, { 3.0, (float) midiHz (65) } }, sr, 400.0, 1200.0);
    auto p = harmP (1, { -2, -1, 1, 2 });
    p.vary = 0.0f;
    const double expect[4][2] = { { 55, 57 }, { 60, 60 }, { 67, 69 }, { 72, 72 } };
    for (int k = 0; k < 4; ++k)
    {
        const auto out = harmThrough (p, in, k + 1, [] (size_t i, Tune& t)
        {
            if (i == 0) { t.noteOn (60); t.noteOn (64); t.noteOn (67); }
            if (i >= at (1.5) && i < at (1.5) + kBlock) { t.allNotesOff(); t.noteOn (65); t.noteOn (69); t.noteOn (72); }
        });
        const double before = peakNear (out.l, at (1.0), at (1.4), sr, (float) midiHz (expect[k][0])), after = peakNear (out.l, at (2.2), at (2.9), sr, (float) midiHz (expect[k][1]));
        REQUIRE (before > 0.0);
        REQUIRE (after > 0.0);
        const double jump = std::fabs (12.0 * std::log2 (after / before));
        INFO ("voice " << k << " before " << before << " after " << after << " jump " << jump << " st");
        REQUIRE (jump <= 5.0);
        REQUIRE (before == Approx (midiHz (expect[k][0])).epsilon (0.01));
        REQUIRE (after == Approx (midiHz (expect[k][1])).epsilon (0.01));
    }
}

TEST_CASE ("Harmony: voices glide between notes without clicks and the mix stays bounded")
{
    const double sr = 48000.0;
    const auto in = steppedVowel ({ { 1.0, (float) midiHz (62) }, { 2.0, (float) midiHz (64) }, { 3.0, (float) midiHz (67) } }, sr, 400.0, 1200.0);
    auto p = harmP (0, { 2, 4, -3, 0 }, Tune::Scale::major);
    const auto four = harmThrough (p, in);
    auto q = p;
    for (auto& v : q.h) v.on = false;
    const auto lead = harmThrough (q, in);
    const float stepIn = maxStep (in.l), stepOut = maxStep (four.l);
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    const double db = 20.0 * std::log10 (rms (four.l, at (0.3) + lat, at (2.9)) / rms (lead.l, at (0.3) + lat, at (2.9)));
    WARN ("max step in " << stepIn << " out " << stepOut << " peak " << peak (four.l) << ", four voices vs lead " << db << " dB");
    REQUIRE (stepOut < 2.0f * stepIn + 0.02f);
    REQUIRE (peak (four.l) < 4.0f);
    REQUIRE (db <= 6.0);
    REQUIRE (db > 0.5); // the voices are there
}

TEST_CASE ("Tune: correction plus 4 voices at the worst setting processes 1 s of 48 kHz stereo in under 250 ms")
{
    auto p = tuneP();
    p.speedMs = 0.0f;
    p.natural = 0.5f;
    p.hSource = 1;
    p.vary = 1.0f;
    p.chordRoot = 0;
    p.chordQuality = 6;
    const float th[4] = { 0.8f, 0.95f, 1.08f, 1.25f };
    const int iv[4] = { -2, -1, 1, 2 };
    for (int k = 0; k < 4; ++k) { p.h[k].on = true; p.h[k].interval = iv[k]; p.h[k].throat = th[k]; }
    p.throat = 1.2f;
    Tune t;
    t.setParams (p);
    t.prepare (48000.0, kBlock);
    auto s = vowel (48000, (float) (kD3 * std::pow (2.0, 30.0 / 1200.0)), 48000.0);
    const auto t0 = std::chrono::steady_clock::now();
    run (t, s);
    const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
    WARN ("Tune CPU (lead + 4 voices, worst) " << ms << " ms per 1 s (target <= 200, guard 250)");
    REQUIRE (t.droppedGrains() == 0);
    REQUIRE (ms < (std::getenv ("CI") ? 500.0 : 250.0));
}

// ---------------------------------------------------------------- v0.6 Task 8: Graph capture and note splitting
#include "../Source/DSP/TuneGraph.h"

namespace
{
struct SpecNote { double start, end, midi, scoopMs; }; // seconds; scoopMs > 0: the first scoopMs rise from 1.5 st below
struct GraphTrack { std::vector<PitchPoint> pts; std::vector<SpecNote> truth; };

/** A synthetic pitch-tracker output (one entry per 256-sample hop at 48 kHz) of the notes in `spec`: 5 Hz vibrato of +-30 cents
    (note-local phase), 40 ms linear glides across touching notes, silence (hz 0) elsewhere, +-4 cent deterministic jitter, and
    two one-hop octave-up outliers. */
GraphTrack makeTrack (const std::vector<SpecNote>& spec, std::int64_t base, double tailS = 0.2)
{
    constexpr double sr = 48000.0, hop = 256.0;
    GraphTrack g;
    g.truth = spec;
    const double endAll = spec.back().end + tailS;
    unsigned lcg = 12345u;
    int k = 0;
    for (double t = 0.0; t < endAll; t += hop / sr, ++k)
    {
        double midi = -1.0;
        for (size_t i = 0; i < spec.size(); ++i)
        {
            const SpecNote& s = spec[i];
            if (t < s.start || t >= s.end) continue;
            double c = s.midi;
            if (s.scoopMs > 0.0 && t - s.start < s.scoopMs * 1.0e-3) c -= 1.5 * (1.0 - (t - s.start) / (s.scoopMs * 1.0e-3));
            const double vib = 0.3 * std::sin (6.283185307179586 * 5.0 * (t - s.start));
            midi = c + vib;
            // glide across a touching boundary: +-20 ms around it
            if (i + 1 < spec.size() && std::fabs (spec[i + 1].start - s.end) < 1.0e-9 && t > s.end - 0.020)
            {
                const double u = (t - (s.end - 0.020)) / 0.040;
                midi = (1.0 - u) * (s.midi + vib) + u * (spec[i + 1].midi + 0.3 * std::sin (6.283185307179586 * 5.0 * (t - spec[i + 1].start)));
            }
            if (i > 0 && std::fabs (spec[i - 1].end - s.start) < 1.0e-9 && t < s.start + 0.020)
            {
                const double u = (t - (s.start - 0.020)) / 0.040;
                midi = (1.0 - u) * (spec[i - 1].midi + 0.3 * std::sin (6.283185307179586 * 5.0 * (t - spec[i - 1].start))) + u * (s.midi + vib);
            }
            break;
        }
        PitchPoint p { base + (std::int64_t) std::llround (t * sr), 0.0f, 0.0f };
        if (midi >= 0.0)
        {
            lcg = lcg * 1664525u + 1013904223u;
            const double jit = ((double) (lcg >> 16) / 65535.0 - 0.5) * 0.08; // +-4 cents
            double m = midi + jit;
            if (k == 160 || k == 520) m += 12.0; // single-hop octave errors
            p.hz = (float) (440.0 * std::pow (2.0, (m - 69.0) / 12.0));
            p.conf = 0.9f;
        }
        g.pts.push_back (p);
    }
    return g;
}

std::vector<SpecNote> eightNotes()
{
    return { { 0.10, 0.70, 60, 0 },  { 0.70, 1.30, 64, 0 },  { 1.30, 1.90, 62, 0 },  { 1.95, 2.55, 67, 0 },
             { 2.55, 3.15, 65, 0 },  { 3.15, 3.75, 69, 0 },  { 3.80, 4.40, 62, 30 }, { 4.40, 5.00, 71, 0 } };
}
} // namespace

TEST_CASE ("PitchLog: records pitch against host time within one hop and never blocks")
{
    constexpr std::int64_t base = 1000000;
    constexpr double sr = 48000.0;
    constexpr int n = 48000;
    auto capture = [&] (const Stereo& in, std::vector<PitchPoint>& got)
    {
        Tune t;
        t.prepare (sr, 512);
        t.setCapture (true);
        Stereo s = in;
        for (int i = 0; i < n; i += 512)
        {
            Transport tr;
            tr.playing = true;
            tr.timeInSamples = base + i;
            t.setTransport (tr);
            t.process (s.l.data() + i, s.r.data() + i, std::min (512, n - i));
        }
        got.assign (2000, PitchPoint {});
        got.resize ((size_t) t.pitchLog().drain (got.data(), 2000));
    };

    // 1. a steady vowel: entries in host order, one per hop, pitch within 0.5 %
    std::vector<PitchPoint> got;
    capture (vowel (n, 150.0f, sr), got);
    const int m = (int) got.size();
    INFO ("entries " << m);
    REQUIRE (m >= 180);
    REQUIRE (m <= 190);
    // the window-centre lag depends on the period (and is longer while unvoiced), so the spacing is 256 except where voicing changes
    int regular = 0;
    for (int i = 1; i < m; ++i)
    {
        const auto dh = got[(size_t) i].host - got[(size_t) i - 1].host;
        REQUIRE (dh >= 1);
        REQUIRE (dh <= 640);
        regular += dh == 256;
    }
    REQUIRE (regular >= m - 8);
    int voiced = 0;
    for (const auto& p : got)
        if (p.hz > 0.0f)
        {
            ++voiced;
            REQUIRE (p.hz == Approx (150.0f).epsilon (0.005));
            REQUIRE (p.host >= base - 1024);
            REQUIRE (p.host <= base + n);
        }
    REQUIRE (voiced > 150);

    // 2. time accuracy: a one-octave-per-second glide (f = 150 * 2^t), so a time error of one hop (5.3 ms) is a 0.37 % pitch error
    Stereo g (n);
    {
        double ph = 0.0;
        for (int i = 0; i < n; ++i)
        {
            const double f = 150.0 * std::pow (2.0, (double) i / sr);
            ph += f / sr;
            double y = 0.0;
            for (int k = 1; (double) k * f < 6000.0; ++k)
            {
                const double hz = (double) k * f, e1 = (hz - 700.0) / 150.0, e2 = (hz - 1200.0) / 200.0;
                y += (std::exp (-e1 * e1) + 0.6 * std::exp (-e2 * e2) + 0.05) * std::sin (6.283185307179586 * (double) k * ph);
            }
            g.l[(size_t) i] = g.r[(size_t) i] = (float) (0.1 * y);
        }
    }
    capture (g, got);
    int checked = 0;
    double worst = 0.0, sumDt = 0.0, worstDt = 0.0;
    for (const auto& p : got)
    {
        if (p.hz <= 0.0f) continue;
        const double tSec = (double) (p.host - base) / sr;
        if (tSec < 0.05 || tSec > 0.95) continue;
        const double f = 150.0 * std::pow (2.0, tSec);
        const double err = std::fabs (p.hz / f - 1.0);
        worst = std::max (worst, err);
        // the time at which the glide had this pitch, minus the logged host time (samples)
        const double dt = (std::log2 ((double) p.hz / 150.0) - tSec) * sr;
        sumDt += dt;
        worstDt = std::max (worstDt, std::fabs (dt));
        ++checked;
    }
    WARN ("glide: worst pitch error vs the host-time truth " << worst * 100.0 << " % over " << checked << " entries (one hop = 0.37 %); mean time offset "
          << sumDt / std::max (1, checked) << " samples, worst " << worstDt);
    REQUIRE (checked > 120);
    REQUIRE (std::fabs (sumDt / checked) <= 256.0); // within one hop on average
    REQUIRE (worst < 0.01);

    // overflow drops the oldest and counts them
    PitchLog lg;
    lg.prepare (1024);
    for (int i = 0; i < 1324; ++i) lg.push ({ (std::int64_t) i, 100.0f, 0.5f });
    REQUIRE (lg.dropped() == 300);
    std::vector<PitchPoint> o (2000);
    const int c = lg.drain (o.data(), 2000);
    REQUIRE (c == 1024);
    REQUIRE (o[0].host == 300);
    REQUIRE (o[1023].host == 1323);
    REQUIRE (lg.dropped() == 300);
    REQUIRE (lg.drain (o.data(), 2000) == 0);
}

TEST_CASE ("NoteSegmenter: a sung melody splits into the right notes")
{
    constexpr std::int64_t base = 7000000;
    constexpr double sr = 48000.0;
    const auto g = makeTrack (eightNotes(), base);
    const auto notes = segmentNotes (g.pts.data(), (int) g.pts.size(), sr);
    REQUIRE (notes.size() == 8);
    const auto sp = eightNotes();
    for (size_t i = 0; i < 8; ++i)
    {
        INFO ("note " << i);
        const double tStart = (double) (notes[i].start - base) / sr, tEnd = (double) (notes[i].end - base) / sr;
        REQUIRE (std::fabs (tStart - sp[i].start) <= 0.020);
        REQUIRE (std::fabs (tEnd - sp[i].end) <= 0.020);
        REQUIRE (std::fabs (notes[i].detectedMidi - (float) sp[i].midi) * 100.0f <= 5.0f);
        REQUIRE (notes[i].targetMidi == notes[i].detectedMidi);
        REQUIRE (notes[i].speedMs == 25.0f);
        REQUIRE (notes[i].keepVibrato == 1.0f);
        if (i > 0) REQUIRE (notes[i].start >= notes[i - 1].end);
    }
}

TEST_CASE ("GraphNote text round-trips exactly and converts sample rates")
{
    std::vector<GraphNote> in;
    for (int i = 0; i < 20; ++i)
        in.push_back ({ 1000000 + 44100 * i, 1000000 + 44100 * i + 30000 + 7 * i, 60.0f + 0.1f * (float) i + 0.013f, 61.0f + 0.37f * (float) i, 5.0f + (float) i, 0.05f * (float) i });
    in.push_back ({ 9000000000LL, 9000001234LL, 71.123456f, 69.0f, 0.0f, 0.0f });
    const std::string txt = serialise (in, 44100.0);
    REQUIRE (! txt.empty());
    std::vector<GraphNote> out;
    double sr = 0.0;
    REQUIRE (parse (txt, out, sr));
    REQUIRE (sr == 44100.0);
    REQUIRE (out.size() == in.size());
    for (size_t i = 0; i < in.size(); ++i)
    {
        REQUIRE (out[i].start == in[i].start);
        REQUIRE (out[i].end == in[i].end);
        REQUIRE (std::memcmp (&out[i].detectedMidi, &in[i].detectedMidi, 4) == 0);
        REQUIRE (std::memcmp (&out[i].targetMidi, &in[i].targetMidi, 4) == 0);
        REQUIRE (std::memcmp (&out[i].speedMs, &in[i].speedMs, 4) == 0);
        REQUIRE (std::memcmp (&out[i].keepVibrato, &in[i].keepVibrato, 4) == 0);
    }
    REQUIRE (serialise (out, sr) == txt);

    auto conv = out;
    rescale (conv, 44100.0, 48000.0);
    for (size_t i = 0; i < in.size(); ++i)
    {
        REQUIRE (std::llabs (conv[i].start - (std::int64_t) std::llround ((double) in[i].start * 48000.0 / 44100.0)) <= 1);
        REQUIRE (std::llabs (conv[i].end - (std::int64_t) std::llround ((double) in[i].end * 48000.0 / 44100.0)) <= 1);
        REQUIRE (conv[i].targetMidi == in[i].targetMidi);
    }

    std::vector<GraphNote> junk;
    double s2 = 0.0;
    REQUIRE (! parse ("", junk, s2));
    REQUIRE (! parse ("nonsense 1 2 3", junk, s2));
    REQUIRE (! parse (txt.substr (0, txt.size() / 2 + 3), junk, s2)); // truncated mid-line
    std::vector<GraphNote> none;
    REQUIRE (parse (serialise (none, 48000.0), junk, s2));
    REQUIRE (junk.empty());
    REQUIRE (s2 == 48000.0);
}

TEST_CASE ("Tune graph: re-tracking a range replaces only the notes inside it")
{
    constexpr std::int64_t base = 3000000;
    constexpr double sr = 48000.0;
    auto sp = eightNotes();
    sp.resize (6);
    const auto g = makeTrack (sp, base);
    auto notes = segmentNotes (g.pts.data(), (int) g.pts.size(), sr);
    REQUIRE (notes.size() == 6);
    notes[2].targetMidi += 1.0f; notes[2].speedMs = 80.0f; // notes 3 and 4 are edited
    notes[3].targetMidi -= 0.5f; notes[3].keepVibrato = 0.2f;
    const auto before = notes;
    const std::int64_t from = notes[1].start, to = notes[2].end; // notes 2 and 3
    std::vector<PitchPoint> part;
    for (const auto& p : g.pts) if (p.host >= from && p.host < to) part.push_back (p);
    const auto fresh = segmentNotes (part.data(), (int) part.size(), sr);
    replaceNotesInRange (notes, fresh, from, to);
    REQUIRE (notes.size() == 6);
    for (size_t i : { (size_t) 0, (size_t) 3, (size_t) 4, (size_t) 5 })
    {
        REQUIRE (notes[i].start == before[i].start);
        REQUIRE (notes[i].end == before[i].end);
        REQUIRE (notes[i].targetMidi == before[i].targetMidi);
        REQUIRE (notes[i].detectedMidi == before[i].detectedMidi);
        REQUIRE (notes[i].speedMs == before[i].speedMs);
        REQUIRE (notes[i].keepVibrato == before[i].keepVibrato);
    }
    for (size_t i : { (size_t) 1, (size_t) 2 })
    {
        REQUIRE (notes[i].targetMidi == notes[i].detectedMidi); // edits gone: new detections
        REQUIRE (notes[i].speedMs == 25.0f);
        REQUIRE (notes[i].keepVibrato == 1.0f);
        REQUIRE (notes[i].start >= from - 512);
        REQUIRE (notes[i].end <= to + 512);
    }
    REQUIRE (notes[2].detectedMidi != before[2].targetMidi);
    for (size_t i = 1; i < notes.size(); ++i) REQUIRE (notes[i].start >= notes[i - 1].end);
}

TEST_CASE ("Tune graph: the note list is capped at 4096 and the capture ring at 2^18 hops without blocking")
{
    REQUIRE (GraphSnapshot::kMaxNotes == 4096);
    REQUIRE (PitchLog::kDefaultCapacity == (1 << 18));
    std::vector<GraphNote> many;
    for (int i = 0; i < 5000; ++i) many.push_back ({ (std::int64_t) i * 1000, (std::int64_t) i * 1000 + 500, 60.0f, 60.0f });
    GraphSnapshot snap;
    snap.set (many);
    REQUIRE (snap.size() == 4096);
    REQUIRE (snap.targetMidiAt (4095 * 1000 + 10, 50.0f) == 60.0f);
    REQUIRE (snap.targetMidiAt (4096 * 1000 + 10, 50.0f) == 50.0f); // beyond the cap: not a note

    PitchLog lg;
    lg.prepare();
    const auto t0 = std::chrono::steady_clock::now();
    const std::uint64_t total = (1u << 18) + 5000u;
    for (std::uint64_t i = 0; i < total; ++i) lg.push ({ (std::int64_t) i, 200.0f, 0.9f });
    const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
    REQUIRE (lg.dropped() == 5000);
    REQUIRE (lg.pushed() == total);
    REQUIRE (ms < 100.0);
    std::vector<PitchPoint> out (1 << 18);
    REQUIRE (lg.drain (out.data(), 1 << 18) == (1 << 18));
    REQUIRE (out[0].host == 5000);
}

// ---------------------------------------------------------------------------------------------------------------------
// Task 9: Graph mode playback of edited notes
// ---------------------------------------------------------------------------------------------------------------------
namespace
{
constexpr std::int64_t kGBase = 1000000;

/** Runs `in` through a Tune (512-sample blocks, the transport moving with the audio from `base`). */
Stereo graphRun (Tune::Params p, const Stereo& in, const GraphSnapshot* snap, std::int64_t base, bool playing, bool capture, std::vector<PitchPoint>* log = nullptr)
{
    constexpr double sr = 48000.0;
    Tune t;
    t.setParams (p);
    t.prepare (sr, 512);
    t.setGraph (snap);
    t.setCapture (capture);
    Stereo s = in;
    const int n = (int) s.l.size();
    for (int i = 0; i < n; i += 512)
    {
        Transport tr;
        tr.playing = playing;
        tr.timeInSamples = base + i;
        t.setTransport (tr);
        t.process (s.l.data() + i, s.r.data() + i, std::min (512, n - i));
    }
    if (log != nullptr)
    {
        log->assign (4000, PitchPoint {});
        log->resize ((size_t) t.pitchLog().drain (log->data(), 4000));
    }
    return s;
}

std::vector<GraphNote> trackTake (const Stereo& in)
{
    std::vector<PitchPoint> log;
    graphRun (Tune::Params {}, in, nullptr, kGBase, true, true, &log);
    return segmentNotes (log.data(), (int) log.size(), 48000.0);
}

Stereo graphPlay (const Stereo& in, const std::vector<GraphNote>& notes, bool playing = true, std::int64_t base = kGBase, Tune::Params p = {})
{
    GraphSnapshot snap;
    snap.set (notes);
    p.mode = 1;
    return graphRun (p, in, &snap, base, playing, false);
}

float worstVsDelayed (const Stereo& out, const Stereo& in, size_t from, size_t to, size_t lat)
{
    float w = 0.0f;
    for (size_t i = from; i < to; ++i) w = std::max (w, std::fabs (out.l[i + lat] - in.l[i]));
    return w;
}

double midiHzG (double m) { return 440.0 * std::pow (2.0, (m - 69.0) / 12.0); }

Stereo threeNotes() { return steppedVowel ({ { 1.0, (float) midiHzG (57) }, { 2.0, (float) midiHzG (60) }, { 3.0, (float) midiHzG (55) } }, 48000.0, 400.0, 1200.0); }
} // namespace

TEST_CASE ("Tune graph: a note dragged up 1 semitone plays 1 semitone higher in that note only")
{
    const double sr = 48000.0;
    const auto in = threeNotes();
    auto notes = trackTake (in);
    REQUIRE (notes.size() == 3);
    notes[1].targetMidi += 1.0f;
    const auto out = graphPlay (in, notes);
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    const size_t s1 = (size_t) (notes[1].start - kGBase), e1 = (size_t) (notes[1].end - kGBase);
    const auto st = centsStat (out.l, sr, s1 + at (0.35) + lat, e1 - at (0.1) + lat, midiHzG (61));
    const float w1 = worstVsDelayed (out, in, at (0.3), s1 - at (0.1), lat);
    const float w3 = worstVsDelayed (out, in, e1 + at (0.55), at (2.9), lat); // Ruling (Task 9): the release of an edit takes ~0.45 s to be exact again
    INFO ("note 2: frames " << st.n << " mean " << st.mean << " worst " << st.worst << " cents; untouched worst " << w1 << " / " << w3);
    REQUIRE (st.n > 10);
    REQUIRE (std::fabs (st.mean) < 3.0);
    REQUIRE (w1 < 1.0e-6f);
    REQUIRE (w3 < 1.0e-6f);
}

TEST_CASE ("Tune graph: per-note Speed and Keep vibrato apply")
{
    const double sr = 48000.0;
    const auto in = vibratoVowel (96000, (float) midiHzG (57), 30.0, 5.5, sr);
    auto notes = trackTake (in);
    REQUIRE (notes.size() == 1);
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    auto depthOf = [&] (float keep)
    {
        auto n = notes;
        n[0].targetMidi += 0.3f;
        n[0].speedMs = 0.0f;
        n[0].keepVibrato = keep;
        const auto out = graphPlay (in, n);
        std::vector<double> c;
        for (const auto& f : yinTrack (out.l, sr, at (0.6) + lat, at (1.9), 512)) c.push_back (centsOf (f.hz, midiHzG (57)));
        double mean = 0.0;
        for (double x : c) mean += x;
        mean /= (double) c.size();
        double var = 0.0;
        for (double x : c) var += (x - mean) * (x - mean);
        return std::sqrt (2.0) * std::sqrt (var / (double) c.size());
    };
    const double kept = depthOf (1.0f), gone = depthOf (0.0f);
    INFO ("input depth 30 cents; Keep 100 %: " << kept << ", Keep 0 %: " << gone);
    REQUIRE (std::fabs (kept - 30.0) < 4.5);
    REQUIRE (gone < 10.0);
}

TEST_CASE ("Tune graph: transitions between edited notes glide without clicks")
{
    const double sr = 48000.0;
    const auto in = threeNotes();
    auto notes = trackTake (in);
    REQUIRE (notes.size() == 3);
    notes[0].targetMidi += 2.0f;
    notes[1].targetMidi -= 3.0f;
    notes[2].targetMidi += 1.0f;
    const auto out = graphPlay (in, notes);
    const float stepIn = maxStep (in.l), stepOut = maxStep (out.l);
    const size_t lat = (size_t) VoiceCore::latencyFor (48000.0);
    const auto up2 = centsStat (out.l, sr, at (0.4) + lat, at (0.8) + lat, midiHzG (59)); // the edits really happened (note 1 is +2 st)
    INFO ("max step in " << stepIn << " out " << stepOut << " peak " << peak (out.l) << "; note 1 mean " << up2.mean << " cents re +2 st");
    REQUIRE (up2.n > 5);
    REQUIRE (std::fabs (up2.mean) < 6.0);
    REQUIRE (stepOut < 2.0f * stepIn + 0.02f);
    REQUIRE (peak (out.l) < 1.0f);
    REQUIRE (allFinite (out));
}

TEST_CASE ("Tune graph: with the transport stopped or outside every note the voice passes unchanged")
{
    const double sr = 48000.0;
    const auto in = vowel (96000, (float) (kD3 * std::pow (2.0, 30.0 / 1200.0)), sr); // 30 cents sharp: Auto would correct it
    auto notes = trackTake (in);
    REQUIRE (notes.size() == 1);
    notes[0].targetMidi += 1.0f;
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    const auto stopped = graphPlay (in, notes, false);
    const auto elsewhere = graphPlay (in, notes, true, kGBase + 20 * 48000);
    const auto autoOut = tuneThrough (tuneP(), in);
    const float ws = worstVsDelayed (stopped, in, 0, in.l.size() - lat, lat), we = worstVsDelayed (elsewhere, in, 0, in.l.size() - lat, lat);
    const float wa = worstVsDelayed (autoOut, in, at (0.5), in.l.size() - lat, lat);
    INFO ("stopped " << ws << ", outside every note " << we << "; the Auto path would differ by " << wa);
    REQUIRE (ws < 1.0e-6f);
    REQUIRE (we < 1.0e-6f);
    REQUIRE (wa > 1.0e-3f);
}

TEST_CASE ("Tune graph: GraphEditor edits, 32-step undo and SNAP ALL")
{
    std::vector<GraphNote> v;
    for (int i = 0; i < 3; ++i) v.push_back ({ 1000 + 5000LL * i, 5000 + 5000LL * i, 60.3f + (float) i, 60.3f + (float) i, 25.0f, 1.0f });
    GraphEditor ed;
    ed.load (v);
    REQUIRE (ed.notes().size() == 3);
    REQUIRE_FALSE (ed.canUndo());
    // split: two notes whose union is the original; join: back to the original
    REQUIRE (ed.split (2500));
    REQUIRE (ed.notes().size() == 4);
    REQUIRE (ed.notes()[0].start == 1000);
    REQUIRE (ed.notes()[0].end == 2500);
    REQUIRE (ed.notes()[1].start == 2500);
    REQUIRE (ed.notes()[1].end == 5000);
    REQUIRE_FALSE (ed.split (999999));
    REQUIRE (ed.join (0));
    REQUIRE (ed.notes().size() == 3);
    for (size_t i = 0; i < 3; ++i)
    {
        REQUIRE (ed.notes()[i].start == v[i].start);
        REQUIRE (ed.notes()[i].end == v[i].end);
        REQUIRE (ed.notes()[i].targetMidi == v[i].targetMidi);
    }
    // snap in D minor: D E F G A Bb C
    const unsigned dMinor = Tune::scaleMask (2, Tune::Scale::minor, 0);
    ed.snapAll (dMinor);
    for (const auto& n : ed.notes())
    {
        REQUIRE (n.targetMidi == std::round (n.targetMidi));
        REQUIRE ((dMinor & (1u << (((int) n.targetMidi % 12 + 12) % 12))) != 0);
    }
    REQUIRE (ed.notes()[0].targetMidi == 60.0f); // 60.3 -> C
    // 33 edits, then 32 undos give the state after edit 1
    GraphEditor e2;
    e2.load (v);
    std::vector<GraphNote> afterFirst;
    for (int k = 1; k <= 33; ++k)
    {
        e2.beginEdit();
        e2.setTarget (0, 40.0f + (float) k);
        if (k == 1) afterFirst = e2.notes();
    }
    for (int k = 0; k < 32; ++k) REQUIRE (e2.undo());
    REQUIRE_FALSE (e2.undo());
    REQUIRE (e2.notes()[0].targetMidi == afterFirst[0].targetMidi);
    REQUIRE (e2.canRedo());
    for (int k = 0; k < 32; ++k) REQUIRE (e2.redo());
    REQUIRE (e2.notes()[0].targetMidi == 73.0f);
    e2.undo();
    e2.beginEdit(); // a new edit after an undo clears the redo list
    REQUIRE_FALSE (e2.canRedo());
}

TEST_CASE ("Tune graph: the snapshot hand-over frees old lists only when the audio thread has moved on")
{
    SnapshotHandover h;
    std::vector<GraphNote> a { { 0, 100, 60, 60 } }, b { { 0, 100, 61, 61 } }, c { { 0, 100, 62, 62 } };
    h.publish (a);
    const GraphSnapshot* inUse = h.begin(); // the audio thread is in a block holding list a
    REQUIRE (inUse != nullptr);
    REQUIRE (inUse->targetMidiAt (50, 0.0f) == 60.0f);
    h.publish (b);
    REQUIRE (h.retiredCount() == 1); // a is still in use: kept
    REQUIRE (inUse->targetMidiAt (50, 0.0f) == 60.0f);
    h.end();
    h.publish (c); // between blocks: everything retired is freed
    REQUIRE (h.retiredCount() == 0);
    REQUIRE (h.begin()->targetMidiAt (50, 0.0f) == 62.0f);
    h.end();
}

// ---------------------------------------------------------------------------------------------------------------------
// Task 10: freehand drawing of the pitch curve
// ---------------------------------------------------------------------------------------------------------------------
namespace
{
constexpr std::int64_t kDrawBase = 1000000;

/** 7 irregular mouse points over 103 ms (4944 samples at 48 kHz), MIDI between 60.37 and 61.62. */
std::vector<StrokePoint> irregularStroke()
{
    const std::int64_t off[7] = { 0, 500, 1300, 2000, 3100, 4100, 4944 };
    const float midi[7] = { 60.37f, 60.9f, 61.2f, 60.8f, 61.62f, 61.1f, 61.4f };
    std::vector<StrokePoint> v;
    for (int i = 0; i < 7; ++i) v.push_back ({ kDrawBase + off[i], midi[i] });
    return v;
}

/** Linear interpolation of a polyline at `host` (points in time order). */
double polyAt (const std::vector<StrokePoint>& p, std::int64_t host)
{
    for (size_t i = 1; i < p.size(); ++i)
        if (host <= p[i].host)
        {
            const double w = (double) (host - p[i - 1].host) / (double) (p[i].host - p[i - 1].host);
            return (double) p[i - 1].midi + w * ((double) p[i].midi - (double) p[i - 1].midi);
        }
    return (double) p.back().midi;
}

/** One YIN estimate over a 20 ms integration window centred (with its lag) on output sample `centre`. */
double yinAtCentre (const std::vector<float>& v, double sr, double centre, double expectHz)
{
    const int win = (int) std::lround (0.02 * sr), tmax = (int) (sr / 70.0);
    const double lag = sr / expectHz;
    const size_t s0 = (size_t) std::max (0.0, centre - 0.5 * ((double) win + lag));
    const auto f = yinTrack (v, sr, s0, s0 + (size_t) (win + tmax + 1), win);
    return f.empty() ? 0.0 : f.front().hz;
}

Stereo padded (Stereo s, int extra)
{
    s.l.resize (s.l.size() + (size_t) extra, 0.0f);
    s.r.resize (s.r.size() + (size_t) extra, 0.0f);
    return s;
}

Stereo graphPlayCurves (const Stereo& in, const std::vector<GraphNote>& notes, const std::vector<DrawnCurve>& curves)
{
    GraphSnapshot snap;
    snap.set (notes, curves);
    Tune::Params p;
    p.mode = 1;
    return graphRun (p, in, &snap, kGBase, true, false);
}

DrawnCurve flatStroke (std::int64_t from, std::int64_t to, float midi)
{
    const StrokePoint pts[2] = { { from, midi }, { to, midi } };
    return resampleStroke (pts, 2, 48000.0, false);
}
} // namespace

TEST_CASE ("Tune draw: a stroke is resampled to the 5 ms grid at 1-cent resolution")
{
    const auto pts = irregularStroke();
    const auto c = resampleStroke (pts.data(), (int) pts.size(), 48000.0, false);
    REQUIRE (c.stepSamples == 240);
    REQUIRE (c.start == kDrawBase);
    REQUIRE (c.midi.size() == 21);
    for (size_t i = 0; i < c.midi.size(); ++i)
    {
        const float v = c.midi[i];
        REQUIRE (std::abs (v * 100 - std::round (v * 100)) < 1e-3);
        REQUIRE (std::fabs ((double) v - polyAt (pts, c.start + (std::int64_t) i * 240)) < 0.01 + 1e-6);
    }
    REQUIRE (resampleStroke (pts.data(), (int) pts.size(), 44100.0, false).stepSamples == 221); // round (0.005 * 44100)
    REQUIRE (resampleStroke (pts.data(), (int) pts.size(), 96000.0, false).stepSamples == 480);

    // a point earlier in time than the last one overwrites the grid values it covers and never adds grid points
    auto back = pts;
    back.insert (back.begin() + 5, { kDrawBase + 2600, 60.5f }); // after (3100, 61.62), before (4100, 61.1)
    const auto b = resampleStroke (back.data(), (int) back.size(), 48000.0, false);
    REQUIRE (b.midi.size() == c.midi.size());
    REQUIRE (b.start == c.start);
    for (size_t i = 0; i < b.midi.size(); ++i)
    {
        const std::int64_t h = b.start + (std::int64_t) i * 240;
        if (h < 2600) REQUIRE (b.midi[i] == c.midi[i]); // before the back-tracking point: untouched
        else if (h <= 4100)
        {
            const double want = 60.5 + (61.1 - 60.5) * (double) (h - 2600) / 1500.0; // the line from the back-tracking point to the next one
            REQUIRE (std::fabs ((double) b.midi[i] - want) < 0.01 + 1e-6);
        }
    }
    bool differs = false;
    for (size_t i = 0; i < b.midi.size(); ++i) differs |= std::fabs (b.midi[i] - c.midi[i]) > 0.05f;
    REQUIRE (differs);
}

TEST_CASE ("Tune draw: SNAP rounds to whole semitones and Shift inverts it")
{
    const auto pts = irregularStroke();
    const auto snapped = resampleStroke (pts.data(), (int) pts.size(), 48000.0, true);
    REQUIRE (snapped.midi.size() == 21);
    for (float v : snapped.midi) REQUIRE ((v == 60.0f || v == 61.0f || v == 62.0f));
    bool all60 = true, any62 = false;
    for (float v : snapped.midi) { all60 &= v == 60.0f; any62 |= v == 62.0f; }
    REQUIRE_FALSE (all60);
    REQUIRE (any62);
    // SNAP on + Shift = SNAP off: the caller passes snapSemitone = false and gets test 1's values
    const auto free1 = resampleStroke (pts.data(), (int) pts.size(), 48000.0, false);
    bool nonWhole = false;
    for (float v : free1.midi) nonWhole |= std::fabs (v - std::round (v)) > 0.05f;
    REQUIRE (nonWhole);
}

TEST_CASE ("Tune draw: the curve model follows the drawn line, wins over note blocks and falls back outside the span")
{
    const StrokePoint ramp[2] = { { kDrawBase + 24000, 60.0f }, { kDrawBase + 72000, 72.0f } };
    const auto c = resampleStroke (ramp, 2, 48000.0, false);
    std::vector<GraphNote> notes { { kDrawBase, kDrawBase + 100000, 60.0f, 63.0f, 25.0f, 1.0f } };
    GraphSnapshot snap;
    snap.set (notes, { c });
    for (int k = 0; k < 10; ++k)
    {
        const std::int64_t h = kDrawBase + 24000 + (std::int64_t) std::llround ((k + 0.5) * 4800.0);
        REQUIRE (std::fabs (snap.targetMidiAt (h, 50.0f) - (60.0f + 1.2f * (float) (k + 0.5))) < 0.0001f); // 0.01 cent
    }
    REQUIRE (snap.targetMidiAt (kDrawBase + 5000, 50.0f) == 63.0f);     // outside the span: the block applies
    REQUIRE (snap.targetMidiAt (kDrawBase + 90000, 50.0f) == 63.0f);
    REQUIRE (snap.targetMidiAt (kDrawBase + 200000, 50.0f) == 50.0f);   // outside both: the sung pitch
}

TEST_CASE ("Tune draw: a drawn ramp from C4 to C5 over 1 s plays within 10 cents of the drawn pitch at 10 points")
{
    const double sr = 48000.0;
    const auto in = vowel (96000, 261.63f, sr);
    const StrokePoint ramp[2] = { { kGBase + 24000, 60.0f }, { kGBase + 72000, 72.0f } };
    const auto curve = resampleStroke (ramp, 2, sr, false);
    const auto out = graphPlayCurves (in, {}, { curve });
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    double worst = 0.0;
    for (int k = 0; k < 10; ++k)
    {
        const double tk = 24000.0 + (k + 0.5) * 4800.0;
        const double wantMidi = 60.0 + 1.2 * (k + 0.5), wantHz = midiHzG (wantMidi);
        const double hz = yinAtCentre (out.l, sr, tk + (double) lat, wantHz);
        const double err = hz > 0.0 ? centsOf (hz, wantHz) : 1.0e9;
        INFO ("k " << k << " want " << wantHz << " Hz, got " << hz << " Hz, error " << err << " cents");
        worst = std::max (worst, std::fabs (err));
        REQUIRE (std::fabs (err) < 10.0);
    }
    WARN ("Tune draw ramp: worst error " << worst << " cents (bound 10)");
}

TEST_CASE ("Tune draw: outside every drawn span the Task 9 results are unchanged")
{
    const double sr = 48000.0;
    const auto in = threeNotes();
    auto notes = trackTake (in);
    REQUIRE (notes.size() == 3);
    notes[1].targetMidi += 1.0f;
    const auto longIn = padded (in, 48000);
    const auto plain = graphPlayCurves (longIn, notes, {});
    const auto withStroke = graphPlayCurves (longIn, notes, { flatStroke (kGBase + at (3.3), kGBase + at (3.6), 65.0f) }); // after note 3
    float diff = 0.0f;
    for (size_t i = 0; i < at (3.0); ++i) diff = std::max (diff, std::fabs (plain.l[i] - withStroke.l[i]));
    REQUIRE (diff < 1.0e-6f);
    // the Task 9 numbers hold with the stroke present
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    const size_t s1 = (size_t) (notes[1].start - kGBase), e1 = (size_t) (notes[1].end - kGBase);
    const auto st = centsStat (withStroke.l, sr, s1 + at (0.35) + lat, e1 - at (0.1) + lat, midiHzG (61));
    REQUIRE (st.n > 10);
    REQUIRE (std::fabs (st.mean) < 3.0);
    REQUIRE (worstVsDelayed (withStroke, longIn, at (0.3), s1 - at (0.1), lat) < 1.0e-6f);
    REQUIRE (worstVsDelayed (withStroke, longIn, e1 + at (0.55), at (2.9), lat) < 1.0e-6f);
}

TEST_CASE ("Tune draw: a stroke over a note block wins inside its span and erasing it restores the block")
{
    const double sr = 48000.0;
    const auto in = threeNotes();
    auto notes = trackTake (in);
    REQUIRE (notes.size() == 3);
    notes[1].targetMidi += 1.0f; // note 2: block at +1 st (MIDI 61)
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    const std::int64_t s1 = notes[1].start - kGBase, e1 = notes[1].end - kGBase;
    const std::int64_t a = kGBase + s1 + (std::int64_t) at (0.45), b = kGBase + s1 + (std::int64_t) at (0.65);
    std::vector<DrawnCurve> curves;
    REQUIRE (applyStroke (curves, flatStroke (a, b, 62.0f)));
    const auto out = graphPlayCurves (in, notes, curves);
    const auto mid = centsStat (out.l, sr, (size_t) s1 + at (0.5) + lat, (size_t) s1 + at (0.65) + lat, midiHzG (62));    // the stroke: +2 st
    const auto before = centsStat (out.l, sr, (size_t) s1 + at (0.3) + lat, (size_t) s1 + at (0.45) + lat, midiHzG (61)); // the block before it
    const auto after = centsStat (out.l, sr, (size_t) s1 + at (0.8) + lat, (size_t) e1 - at (0.02) + lat, midiHzG (61));  // the block after it
    INFO ("note 2: stroke mean " << mid.mean << " (n " << mid.n << "), block before " << before.mean << " (n " << before.n << "), after " << after.mean << " (n " << after.n << ")");
    REQUIRE (mid.n >= 2);
    REQUIRE (std::fabs (mid.mean) < 10.0);
    REQUIRE (before.n >= 2);
    REQUIRE (std::fabs (before.mean) < 3.0);
    REQUIRE (after.n >= 2);
    REQUIRE (std::fabs (after.mean) < 3.0);
    // ERASE over the span: the curve list is empty again and the render equals the no-stroke render
    eraseRange (curves, a - 1000, b + 1000);
    REQUIRE (curves.empty());
    const auto restored = graphPlayCurves (in, notes, curves), plain = graphPlayCurves (in, notes, {});
    float diff = 0.0f;
    for (size_t i = 0; i < plain.l.size(); ++i) diff = std::max (diff, std::fabs (plain.l[i] - restored.l[i]));
    REQUIRE (diff < 1.0e-6f);
}

TEST_CASE ("Tune draw: applyStroke lets the later stroke win and eraseRange splits curves")
{
    std::vector<DrawnCurve> curves;
    REQUIRE (applyStroke (curves, flatStroke (1000, 5000, 60.0f)));
    REQUIRE (applyStroke (curves, flatStroke (3000, 7000, 64.0f))); // overlaps the tail of the first
    REQUIRE (curves.size() >= 2);
    GraphSnapshot snap;
    snap.set ({}, curves);
    REQUIRE (snap.targetMidiAt (2000, 0.0f) == 60.0f);
    REQUIRE (snap.targetMidiAt (4000, 0.0f) == 64.0f); // later wins where the spans overlap
    REQUIRE (snap.targetMidiAt (6500, 0.0f) == 64.0f);
    for (size_t i = 1; i < curves.size(); ++i) REQUIRE (curves[i].start > curves[i - 1].end()); // non-overlapping after the merge
    eraseRange (curves, 2000, 4000);
    snap.set ({}, curves);
    REQUIRE (snap.targetMidiAt (1500, 0.0f) == 60.0f);
    REQUIRE (snap.targetMidiAt (3000, 7.0f) == 7.0f);   // erased: back to the sung pitch
    REQUIRE (snap.targetMidiAt (6500, 0.0f) == 64.0f);
}

TEST_CASE ("Tune draw: entering and leaving a drawn span glides without clicks")
{
    const double sr = 48000.0;
    const auto in = threeNotes();
    auto notes = trackTake (in);
    REQUIRE (notes.size() == 3);
    const size_t lat = (size_t) VoiceCore::latencyFor (sr);
    const std::int64_t s1 = notes[1].start - kGBase;
    const std::int64_t a = kGBase + s1 + (std::int64_t) at (0.4), b = kGBase + s1 + (std::int64_t) at (0.7);
    const auto out = graphPlayCurves (in, notes, { flatStroke (a, b, 62.0f) });
    const auto mid = centsStat (out.l, sr, (size_t) s1 + at (0.5) + lat, (size_t) s1 + at (0.7) + lat, midiHzG (62));
    const float stepIn = maxStep (in.l), stepOut = maxStep (out.l);
    INFO ("max step in " << stepIn << " out " << stepOut << "; inside the stroke " << mid.mean << " cents re +2 st");
    REQUIRE (mid.n >= 2); // the stroke is really played (+2 st over the sung note)
    REQUIRE (std::fabs (mid.mean) < 10.0);
    REQUIRE (stepOut < 1.5f * stepIn + 0.005f);
    REQUIRE (peak (out.l) < 1.0f);
    REQUIRE (allFinite (out));
}

TEST_CASE ("Tune draw: curve text v2 round-trips bit-exactly, v1 text still loads and a 44.1 kHz graph rescales")
{
    std::vector<GraphNote> notes { { 1000, 5000, 60.25f, 61.0f, 20.0f, 0.5f }, { 6000, 9000, 62.0f, 62.0f, 25.0f, 1.0f } };
    const auto pts = irregularStroke();
    std::vector<DrawnCurve> curves;
    REQUIRE (applyStroke (curves, resampleStroke (pts.data(), (int) pts.size(), 48000.0, false)));
    REQUIRE (applyStroke (curves, flatStroke (kDrawBase + 100000, kDrawBase + 110000, 55.37f)));
    const std::string text = serialise (notes, curves, 48000.0);
    std::vector<GraphNote> n2;
    std::vector<DrawnCurve> c2;
    double sr2 = 0.0;
    REQUIRE (parse (text, n2, c2, sr2));
    REQUIRE (sr2 == 48000.0);
    REQUIRE (n2.size() == 2);
    REQUIRE (c2.size() == curves.size());
    for (size_t i = 0; i < curves.size(); ++i)
    {
        REQUIRE (c2[i].start == curves[i].start);
        REQUIRE (c2[i].stepSamples == curves[i].stepSamples);
        REQUIRE (c2[i].midi.size() == curves[i].midi.size());
        for (size_t k = 0; k < curves[i].midi.size(); ++k) REQUIRE (std::memcmp (&c2[i].midi[k], &curves[i].midi[k], 4) == 0);
    }
    // a v1 text (notes only) parses to the same notes and no curves, by both parsers
    const std::string v1 = serialise (notes, 48000.0);
    REQUIRE (v1.rfind ("PTG1", 0) == 0);
    std::vector<GraphNote> n3;
    std::vector<DrawnCurve> c3 { DrawnCurve {} };
    double sr3 = 0.0;
    REQUIRE (parse (v1, n3, c3, sr3));
    REQUIRE (c3.empty());
    REQUIRE (n3.size() == 2);
    REQUIRE (n3[0].targetMidi == 61.0f);
    // malformed v2 is refused
    REQUIRE_FALSE (parse (text.substr (0, text.size() / 2), n3, c3, sr3));
    REQUIRE (c3.empty());
    // 44.1 kHz -> 48 kHz: the start is within 1 sample and the grid is the 5 ms grid of the new rate
    const auto at441 = resampleStroke (pts.data(), (int) pts.size(), 44100.0, false);
    std::vector<DrawnCurve> v441 { at441 };
    rescale (v441, 44100.0, 48000.0);
    REQUIRE (v441.size() == 1);
    REQUIRE (std::llabs (v441[0].start - (std::int64_t) std::llround ((double) at441.start * 48000.0 / 44100.0)) <= 1);
    REQUIRE (v441[0].stepSamples == 240);
    const double endOld = (double) at441.end() * 48000.0 / 44100.0;
    REQUIRE (std::fabs ((double) v441[0].end() - endOld) <= 240.0); // the span ends within one grid step
    REQUIRE (std::fabs (v441[0].midi.front() - at441.midi.front()) < 0.0101f);
}

TEST_CASE ("Tune draw: the curve buffer is capped at 2^18 points")
{
    REQUIRE (GraphSnapshot::kMaxCurvePoints == (1 << 18));
    std::vector<DrawnCurve> curves;
    DrawnCurve big;
    big.start = 0;
    big.stepSamples = 240;
    big.midi.assign ((size_t) GraphSnapshot::kMaxCurvePoints - 100, 60.0f);
    REQUIRE (applyStroke (curves, big));
    DrawnCurve more;
    more.start = 240LL * 1000000;
    more.stepSamples = 240;
    more.midi.assign (200, 61.0f);
    REQUIRE_FALSE (applyStroke (curves, more)); // would pass the cap: refused, nothing changes
    REQUIRE (curves.size() == 1);
    // the editor counts refused strokes and keeps its list
    GraphEditor ed;
    ed.load ({}, curves);
    REQUIRE_FALSE (ed.addStroke (more));
    REQUIRE (ed.refusedStrokes() == 1);
    REQUIRE (ed.curves().size() == 1);
    REQUIRE_FALSE (ed.canUndo()); // a refused stroke makes no undo step
    DrawnCurve small;
    small.start = 240LL * 1000000;
    small.stepSamples = 240;
    small.midi.assign (50, 61.0f);
    REQUIRE (ed.addStroke (small));
    REQUIRE (ed.curves().size() == 2);
    // a snapshot that is handed too much keeps whole curves up to the cap
    GraphSnapshot snap;
    snap.set ({}, { big, more });
    REQUIRE (snap.curvePoints() == (int) big.midi.size());
}

TEST_CASE ("Tune draw: GraphEditor strokes, erase, undo and redo share the 32-step stack with block edits")
{
    std::vector<GraphNote> v { { 1000, 5000, 60.0f, 60.0f, 25.0f, 1.0f } };
    GraphEditor ed;
    ed.load (v, {});
    REQUIRE (ed.addStroke (flatStroke (10000, 12000, 61.0f)));
    REQUIRE (ed.addStroke (flatStroke (20000, 22000, 62.0f)));
    REQUIRE (ed.addStroke (flatStroke (30000, 32000, 63.0f)));
    REQUIRE (ed.curves().size() == 3);
    REQUIRE (ed.undo());
    REQUIRE (ed.undo());
    REQUIRE (ed.curves().size() == 1);
    REQUIRE (ed.redo());
    REQUIRE (ed.curves().size() == 2);
    REQUIRE (ed.addStroke (flatStroke (40000, 42000, 64.0f))); // a new edit clears redo
    REQUIRE_FALSE (ed.canRedo());
    REQUIRE (ed.curves().size() == 3);
    REQUIRE (ed.eraseCurves (19000, 23000));
    REQUIRE (ed.curves().size() == 2);
    REQUIRE_FALSE (ed.eraseCurves (500000, 600000)); // nothing there: no step
    REQUIRE (ed.undo());
    REQUIRE (ed.curves().size() == 3);
    // 33 mixed edits then 32 undos: the state after edit 1
    GraphEditor e2;
    e2.load (v, {});
    std::vector<GraphNote> n1;
    std::vector<DrawnCurve> c1;
    for (int k = 1; k <= 33; ++k)
    {
        if (k % 2 == 0) { e2.beginEdit(); e2.setTarget (0, 40.0f + (float) k); }
        else REQUIRE (e2.addStroke (flatStroke (10000 + 3000LL * k, 11000 + 3000LL * k, 50.0f + (float) k)));
        if (k == 1) { n1 = e2.notes(); c1 = e2.curves(); }
    }
    for (int k = 0; k < 32; ++k) REQUIRE (e2.undo());
    REQUIRE_FALSE (e2.undo());
    REQUIRE (e2.notes()[0].targetMidi == n1[0].targetMidi);
    REQUIRE (e2.curves().size() == c1.size());
    REQUIRE (e2.curves()[0].midi == c1[0].midi);
}
