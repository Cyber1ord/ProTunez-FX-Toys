// Tests for the Tune effect and its voice-quality parts (v0.6 Tasks 4-10). No JUCE needed.
#include "../Source/DSP/Analog.h"
#include "../Source/DSP/Envelope.h"
#include "../Source/DSP/Morph.h"
#include "../Source/DSP/VoiceCore.h"
#include "TestSignals.h"
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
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
