// Tests for the creative effects (v0.6 Tasks 11-18): Echo engines first. No JUCE needed.
#include "../Source/DSP/Echo.h"
#include "../Source/DSP/Fft.h"
#include "../Source/DSP/Freeze.h"
#include "../Source/DSP/SpectralFreeze.h"
#include "../Source/DSP/SincReader.h"
#include "EchoGolden.h"
#include "TestSignals.h"
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace ptfx;
using namespace ptfx::test;
using Catch::Approx;

namespace
{
// ---------------------------------------------------------------- v0.5 Echo golden (engine 0 must not change)
constexpr int kGoldenSettings = 10;

Stereo goldenInput()
{
    Stereo s = vowel (48000, 150.0f, 48000.0);
    Stereo w = whiteFs (48000, 0.05f, 48000.0);
    for (size_t i = 0; i < s.l.size(); ++i) { s.l[i] += w.l[i]; s.r[i] = s.l[i] * 0.8f + w.r[i]; }
    s.l.resize (72000, 0.0f); s.r.resize (72000, 0.0f);
    return s;
}

Echo::Params goldenParams (int k)
{
    static const int styles[5] = { 0, 7, 11, 19, 29 };
    Echo::Params p;
    p.timeMode = Echo::timeMs; p.timeMs = 180.0f; p.feedback = 0.5f; p.mix = 0.6f; p.saturation = 0.3f;
    p.width = 1.0f; p.groove = 0.2f;
    Echo::applyStyle (p, styles[k % 5]);
    if (k >= 5) { p.mode = Echo::pingPong; p.timeMs = 130.0f; }
    if (k == 9) { p.mode = Echo::dual; p.time2Ms = 210.0f; }
    return p;
}

Stereo goldenRun (int k)
{
    Stereo s = goldenInput();
    Echo e; e.setParams (goldenParams (k)); e.prepare (48000.0, kBlock);
    run (e, s);
    return s;
}

// ---------------------------------------------------------------- measuring helpers
/** Amplitude of a sine at f in v[from, to): Hann-windowed single-frequency DFT, normalised by the window sum. */
double ampAt (const std::vector<float>& v, double f, size_t from, size_t to, double sr)
{
    double re = 0.0, im = 0.0, ws = 0.0;
    const size_t n = to - from;
    const double w = kTwoPi * f / sr;
    for (size_t i = 0; i < n; ++i)
    {
        const double h = 0.5 - 0.5 * std::cos (kTwoPi * (double) i / (double) n);
        const double x = h * (double) v[from + i];
        re += x * std::cos (w * (double) (from + i));
        im -= x * std::sin (w * (double) (from + i));
        ws += h;
    }
    return 2.0 * std::sqrt (re * re + im * im) / ws;
}

/** Frequency of the strongest sine in [lo, hi] by a fine search. */
double peakHz (const std::vector<float>& v, size_t from, size_t to, double sr, double lo, double hi, double step)
{
    double best = lo, bv = -1.0;
    for (double f = lo; f <= hi; f += step)
    {
        const double a = ampAt (v, f, from, to, sr);
        if (a > bv) { bv = a; best = f; }
    }
    return best;
}

/** Mean power over a grid of frequencies (Hann DFT): a smooth band-energy estimate of a noise burst. */
double bandPower (const std::vector<float>& v, size_t from, size_t to, double sr, double f0, double f1)
{
    double sum = 0.0;
    int n = 0;
    for (double f = f0; f <= f1; f += 50.0) { const double a = ampAt (v, f, from, to, sr); sum += a * a; ++n; }
    return sum / (double) n;
}

/** Tilt of a burst window: 8-12 kHz against 0.5-2 kHz, in dB. */
double tiltDb (const std::vector<float>& v, size_t from, double sr)
{
    const size_t len = (size_t) (0.040 * sr); // a symmetric window centred on the 20 ms burst: a reversed burst gets the same weights
    return 10.0 * std::log10 (bandPower (v, from, from + len, sr, 8000.0, 12000.0) / bandPower (v, from, from + len, sr, 500.0, 2000.0));
}

constexpr double kBurstStart = 0.1, kBurstLen = 0.02;

Stereo noiseBurst (int n, double sr)
{
    Stereo s (n);
    Stereo w = whiteFs (n, 0.2f, sr);
    for (int i = (int) (kBurstStart * sr); i < (int) ((kBurstStart + kBurstLen) * sr); ++i) s.l[(size_t) i] = s.r[(size_t) i] = w.l[(size_t) i];
    return s;
}

Echo::Params engineParams (int engine, float timeMs, float fb)
{
    Echo::Params p;
    p.mode = Echo::single; p.timeMode = Echo::timeMs; p.timeMs = timeMs; p.feedback = fb; p.mix = 1.0f;
    p.saturation = 0.0f; p.lowCutHz = 20.0f; p.highCutHz = 20000.0f; p.width = 1.0f; p.duck = 0.0f; p.freeze = false;
    p.engine = engine;
    return p;
}

void runEcho (const Echo::Params& p, Stereo& s, double sr)
{
    Echo e; e.setParams (p); e.prepare (sr, kBlock);
    run (e, s);
}

/** Start sample (minus 3 ms) of the burst's k-th repeat for each engine; Reverse and Ratio land elsewhere. */
std::vector<double> repeatStarts (int engine, double T, int count, float ratio = 1.5f)
{
    std::vector<double> t;
    if (engine == EchoEngines::reverse)
    {
        // the burst sits at 100..120 ms of its segment: reversed in odd segments (ends at T - 100 ms), forward in even ones
        for (int k = 1; k <= count; ++k) t.push_back (k * T + ((k & 1) ? T - (kBurstStart + kBurstLen) : kBurstStart));
        return t;
    }
    if (engine == EchoEngines::ratio)
    {
        const double loop = T * ratio * ratio * ratio;
        std::vector<double> all;
        for (int m = 0; m < 4; ++m) for (int i = 0; i < 4; ++i) all.push_back (m * loop + T * std::pow (ratio, i));
        std::sort (all.begin(), all.end());
        for (int k = 0; k < count; ++k) t.push_back (kBurstStart + all[(size_t) k]);
        return t;
    }
    for (int k = 1; k <= count; ++k) t.push_back (kBurstStart + k * T);
    return t;
}

/** Tilt drop in dB (burst tilt minus repeat tilt) for repeats 1..8. */
std::vector<double> tiltDrops (Echo::Params p, double sr)
{
    const double T = p.timeMs * 0.001;
    Stereo in = noiseBurst ((int) (sr * 9.5 * T + sr * 3.0), sr);
    const double t0 = tiltDb (in.l, (size_t) ((kBurstStart - 0.010) * sr), sr);
    Stereo s = in;
    runEcho (p, s, sr);
    std::vector<double> drops;
    for (double start : repeatStarts (p.engine, T, 8, EchoEngines::ratioValue (p.ratioIndex)))
        drops.push_back (t0 - tiltDb (s.l, (size_t) ((start - 0.010) * sr), sr));
    return drops;
}
} // namespace

TEST_CASE ("Echo golden dump", "[.echo-golden-dump]")
{
    const char* path = std::getenv ("PTFX_ECHO_GOLDEN_OUT");
    if (path == nullptr) return;
    FILE* f = std::fopen (path, "w");
    REQUIRE (f != nullptr);
    std::fprintf (f, "// Generated by the [.echo-golden-dump] test in CreativeTests.cpp at v0.6 HEAD eb02e6c (before the Echo engines).\n#pragma once\n\nnamespace golden\n{\nstruct EchoRun { double sumSq; double samples[8]; };\ninline const EchoRun kEchoRuns[%d] = {\n", kGoldenSettings);
    for (int k = 0; k < kGoldenSettings; ++k)
    {
        const Stereo s = goldenRun (k);
        double ss = 0.0;
        for (size_t i = 0; i < s.l.size(); ++i) ss += (double) s.l[i] * s.l[i] + (double) s.r[i] * s.r[i];
        std::fprintf (f, "    { %.17g, {", ss);
        for (int j = 0; j < 8; ++j) std::fprintf (f, "%s%.17g", j ? ", " : " ", (double) s.l[(size_t) (9000 + j * 7919)]);
        std::fprintf (f, " } },\n");
    }
    std::fprintf (f, "};\n} // namespace golden\n");
    std::fclose (f);
}

// ======================================================================== Task 11 tests
TEST_CASE ("Echo engines: repeats keep their highs over 8 repeats")
{
    constexpr double sr = 48000.0;
    struct Row { const char* name; int engine; };
    const Row rows[] = { { "Clear Tape", EchoEngines::clearTape }, { "Clear Analog", EchoEngines::clearAnalog }, { "Pitch 0 st Loop", EchoEngines::pitch },
                         { "Reverse", EchoEngines::reverse }, { "Ghost 0 Hz", EchoEngines::ghostEngine }, { "Ratio", EchoEngines::ratio } };
    for (const auto& row : rows)
    {
        auto p = engineParams (row.engine, 250.0f, 0.9f);
        p.enginePitch = 0.0f; p.pitchLoop = true; p.ghostShift = 0.0f; p.ratioIndex = 1;
        const auto d = tiltDrops (p, sr);
        std::printf ("tilt drop dB %-16s:", row.name);
        for (double x : d) std::printf (" %.2f", x);
        std::printf ("\n");
        INFO (row.name);
        double prev = 0.0;
        for (size_t k = 0; k < d.size(); ++k)
        {
            INFO ("repeat " << k + 1 << " drop " << d[k] << " dB, step " << d[k] - prev);
            REQUIRE (d[k] - prev <= 0.3);
            prev = d[k];
        }
        INFO ("total at repeat 8: " << d.back());
        REQUIRE (d.back() <= 2.0);
    }
    // Baseline (not asserted): the v0.5 styles at the same settings.
    for (const char* name : { "Studio Tape", "Bucket Analog", "Clean Digital" })
    {
        auto p = engineParams (0, 250.0f, 0.9f);
        Echo::applyStyle (p, Echo::styleIndex (name));
        const auto d = tiltDrops (p, sr);
        std::printf ("tilt drop dB baseline %-14s:", name);
        for (double x : d) std::printf (" %.2f", x);
        std::printf ("\n");
    }
}

TEST_CASE ("SincReader: flat within 0.1 dB to 0.45*sr at any fractional delay")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        std::vector<double> freqs;
        for (double f = 100.0; f < 0.45 * sr; f *= 1.45) freqs.push_back (f);
        freqs.push_back (0.45 * sr);
        for (double f : freqs)
            for (double frac : { 0.0, 0.25, 0.5, 0.75 })
            {
                Ring ring;
                ring.allocate (256);
                std::vector<float> out (12288, 0.0f);
                for (size_t i = 0; i < out.size(); ++i)
                {
                    out[i] = SincReader::read (ring, 40.0 + frac);
                    ring.push ((float) std::sin (kTwoPi * f * (double) i / sr));
                }
                const double a = ampAt (out, f, 2048, 2048 + 8192, sr);
                INFO ("sr " << sr << " f " << f << " frac " << frac << " gain " << 20.0 * std::log10 (a) << " dB");
                REQUIRE (std::fabs (20.0 * std::log10 (a)) <= 0.1);
            }
    }
}

TEST_CASE ("Echo Pitch: repeats are shifted by the set interval and up-shifts do not alias")
{
    {   // +7 st on the output
        constexpr double sr = 48000.0;
        Stereo s = sineFs (96000, 440.0f, 0.3f, sr);
        auto p = engineParams (EchoEngines::pitch, 300.0f, 0.0f);
        p.enginePitch = 7.0f; p.pitchLoop = false; p.engineWindowMs = 250.0f;
        runEcho (p, s, sr);
        const double hz = peakHz (s.l, 36000, 84000, sr, 640.0, 680.0, 0.05);
        std::printf ("Echo Pitch +7 st output (window 250 ms): %.2f Hz\n", hz);
        INFO ("output placement: " << hz << " Hz");
        REQUIRE (hz == Approx (440.0 * std::pow (2.0, 7.0 / 12.0)).epsilon (0.005));
    }
    {   // Loop: repeat k at 440 * 2^(7k/12)
        constexpr double sr = 48000.0;
        Stereo s (144000);
        for (int i = 0; i < 14400; ++i) s.l[(size_t) (2400 + i)] = s.r[(size_t) (2400 + i)] = 0.3f * (float) std::sin (kTwoPi * 440.0 * i / sr);
        auto p = engineParams (EchoEngines::pitch, 500.0f, 0.8f);
        p.enginePitch = 7.0f; p.pitchLoop = true; p.engineWindowMs = 250.0f;
        runEcho (p, s, sr);
        for (int k = 1; k <= 2; ++k)
        {
            const size_t from = (size_t) ((0.05 + k * 0.5 + 0.06) * sr), to = from + (size_t) (0.18 * sr);
            const double hz = peakHz (s.l, from, to, sr, 400.0 * std::pow (2.0, 7.0 * k / 12.0), 480.0 * std::pow (2.0, 7.0 * k / 12.0), 0.25);
            std::printf ("Echo Pitch loop repeat %d: %.2f Hz\n", k, hz);
            INFO ("loop repeat " << k << ": " << hz << " Hz");
            REQUIRE (hz == Approx (440.0 * std::pow (2.0, 7.0 * k / 12.0)).epsilon (0.005));
        }
    }
    {   // alias: a 15 kHz sine +7 st at 44.1 kHz (would fold to 21.6 kHz) leaves nothing
        constexpr double sr = 44100.0;
        Stereo s = sineFs (88200, 15000.0f, 0.3f, sr);
        Stereo ref = s;
        auto p = engineParams (EchoEngines::pitch, 300.0f, 0.0f);
        p.enginePitch = 7.0f; p.pitchLoop = false;
        runEcho (p, s, sr);
        const double db = 20.0 * std::log10 (rms (s.l, 30000, 80000) / rms (ref.l, 30000, 80000));
 std::printf ("Echo Pitch 15 kHz +7 st at 44.1 kHz: %.1f dB re input\n", db);
        INFO ("15 kHz up-shift output: " << db << " dB re input");
        REQUIRE (db < -60.0);
    }
}

TEST_CASE ("Echo Voice Pitch: repeats keep the singer's formants within 4 % and the echo time is exact")
{
    constexpr double sr = 48000.0;
    const Stereo v = vowel (96000, 150.0f, sr);
    auto onset = [] (const std::vector<float>& x) { for (size_t i = 0; i < x.size(); ++i) if (std::fabs (x[i]) > 0.05f) return (double) i; return -1.0; };
    for (float st : { 7.0f, -7.0f })
    {
        Stereo s (120000);
        std::copy (v.l.begin(), v.l.end(), s.l.begin());
        std::copy (v.r.begin(), v.r.end(), s.r.begin());
        auto p = engineParams (EchoEngines::voicePitch, 300.0f, 0.0f);
        p.enginePitch = st;
        runEcho (p, s, sr);
        const float f0 = 150.0f * (float) std::pow (2.0, st / 12.0);
        const float inPeak = envelopePeakHz (vowel (96000, f0, sr).l, f0, 14400, 86400, sr); // the same vowel sung at the target pitch (Task 5 ruling: the peak depends on the harmonic grid)
        const float rawPeak = envelopePeakHz (v.l, 150.0f, 14400, 86400, sr);
        const float outPeak = envelopePeakHz (s.l, f0, 14400 + 14400, 86400 + 14400, sr);
        const float hz = yinHz (s.l, 28800, 100800, sr);
        const double dt = (onset (s.l) - onset (v.l)) / sr * 1000.0;
        std::printf ("Echo Voice Pitch %+.0f st: formant ref %.0f out %.0f, pitch %.2f vs %.2f, onset %.3f ms\n", st, inPeak, outPeak, hz, f0, dt);
        INFO ("st " << st << ": raw input peak " << rawPeak << ", formant ref " << inPeak << " out " << outPeak << ", pitch " << hz << " vs " << f0 << ", echo onset " << dt << " ms");
        REQUIRE (std::fabs (outPeak / inPeak - 1.0f) <= 0.04f);
        REQUIRE (hz == Approx (f0).epsilon (0.005));
        REQUIRE (std::fabs (dt - 300.0) <= 1.0);
    }
}

TEST_CASE ("Echo Reverse: each segment plays backwards with smooth joins")
{
    constexpr double sr = 48000.0;
    const int a = (int) (kBurstStart * sr), b = (int) ((kBurstStart + 0.04) * sr);
    Stereo s (96000);
    for (int i = a; i < b; ++i)
    {
        const double t = (double) (i - a) / sr, w = 0.5 - 0.5 * std::cos (kTwoPi * (double) (i - a) / (double) (b - a));
        s.l[(size_t) i] = s.r[(size_t) i] = 0.4f * (float) (w * std::sin (kTwoPi * (500.0 * t + 0.5 * (3500.0 / 0.04) * t * t)));
    }
    const Stereo in = s;
    auto p = engineParams (EchoEngines::reverse, 250.0f, 0.0f);
    runEcho (p, s, sr);
    // out[n] = x[2 * 250 ms - 1 - n]: reversed burst starts at n = 24000 - b
    double best = -1.0;
    for (int lag = -3; lag <= 3; ++lag)
    {
        double ab = 0, aa = 0, bb = 0;
        for (int i = 0; i < b - a; ++i)
        {
            const double x = in.l[(size_t) (b - 1 - i)], y = s.l[(size_t) (24000 - b + i + lag)];
            ab += x * y; aa += x * x; bb += y * y;
        }
        best = std::max (best, ab / std::sqrt (aa * bb + 1e-30));
    }
    std::printf ("Echo Reverse: correlation %.3f, maxStep %.4f vs input %.4f\n", best, maxStep (s.l), maxStep (in.l));
    INFO ("correlation with the reversed burst " << best << ", max step " << maxStep (s.l) << " vs input " << maxStep (in.l));
    REQUIRE (best > 0.9);
    REQUIRE (maxStep (s.l) < 1.5f * maxStep (in.l) + 0.005f);
}

TEST_CASE ("Echo Ghost: each repeat moves by the shift and the mirror image is 40 dB down")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        Stereo s ((int) (sr * 1.8));
        for (int i = 0; i < (int) (0.3 * sr); ++i) s.l[(size_t) i] = s.r[(size_t) i] = 0.3f * (float) std::sin (kTwoPi * 1000.0 * i / sr);
        auto p = engineParams (EchoEngines::ghostEngine, 500.0f, 0.7f);
        p.ghostShift = 100.0f;
        runEcho (p, s, sr);
        for (int k = 1; k <= 2; ++k)
        {
            const size_t from = (size_t) ((k * 0.5 + 0.05) * sr), to = from + (size_t) (0.2 * sr);
            const double hz = peakHz (s.l, from, to, sr, 1000.0 + 100.0 * k - 20.0, 1000.0 + 100.0 * k + 20.0, 0.25);
            const double mirror = ampAt (s.l, 1000.0 - 100.0 * k, from, to, sr), main = ampAt (s.l, 1000.0 + 100.0 * k, from, to, sr);
            std::printf ("Echo Ghost sr %.0f repeat %d: %.2f Hz, image %.1f dB\n", sr, k, hz, 20.0 * std::log10 (mirror / main));
            INFO ("sr " << sr << " repeat " << k << ": " << hz << " Hz, image " << 20.0 * std::log10 (mirror / main) << " dB");
            REQUIRE (std::fabs (hz - (1000.0 + 100.0 * k)) <= 1.0);
            REQUIRE (20.0 * std::log10 (mirror / main) <= -40.0);
        }
    }
}

TEST_CASE ("Echo Ratio: taps land at the ratio times within 1 sample")
{
    constexpr double sr = 48000.0;
    Stereo s (96000);
    s.l[0] = s.r[0] = 0.5f;
    auto p = engineParams (EchoEngines::ratio, 400.0f, 0.0f);
    p.ratioIndex = 1;
    runEcho (p, s, sr);
    const double ms[4] = { 400.0, 600.0, 900.0, 1350.0 };
    for (double t : ms)
    {
        const size_t want = (size_t) std::lround (t * 0.001 * sr);
        size_t at = want - 40;
        for (size_t i = want - 40; i < want + 40; ++i) if (std::fabs (s.l[i]) > std::fabs (s.l[at])) at = i;
        std::printf ("Echo Ratio tap %.0f ms: peak at %zu, want %zu\n", t, at, want);
        INFO ("tap " << t << " ms: peak at " << at << ", want " << want);
        REQUIRE (std::fabs ((double) at - (double) want) <= 1.0);
        REQUIRE (std::fabs (s.l[at]) > 0.2f);
    }
}

TEST_CASE ("Echo Style engine is the v0.5 Echo")
{
    for (int k = 0; k < kGoldenSettings; ++k)
    {
        const Stereo s = goldenRun (k);
        double ss = 0.0;
        for (size_t i = 0; i < s.l.size(); ++i) ss += (double) s.l[i] * s.l[i] + (double) s.r[i] * s.r[i];
        INFO ("golden setting " << k);
        REQUIRE (ss == Approx (golden::kEchoRuns[k].sumSq).epsilon (1.0e-3));
        for (int j = 0; j < 8; ++j) REQUIRE ((double) s.l[(size_t) (9000 + j * 7919)] == Approx (golden::kEchoRuns[k].samples[j]).margin (1.0e-3));
    }
}

TEST_CASE ("Echo engines: every engine is silent, finite, lets go and stays under 250 ms per second")
{
    for (int engine = 1; engine < (int) EchoEngines::numEngines; ++engine)
    {
        // CPU: 1 s of stereo at 48 kHz, saturation on, 250 ms
        {
            constexpr double sr = 48000.0;
            Stereo s = vowel (48000, 150.0f, sr);
            auto p = engineParams (engine, 250.0f, 0.5f);
            p.saturation = 0.3f; p.enginePitch = 12.0f; p.ghostShift = 50.0f;
            Echo e; e.setParams (p); e.prepare (sr, kBlock);
            const auto t0 = std::chrono::steady_clock::now();
            run (e, s);
            const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
            std::printf ("Echo engine %d (%s): %.1f ms per second\n", engine, EchoEngines::engineName (engine), ms);
            INFO ("engine " << engine << " took " << ms << " ms");
            REQUIRE (ms < 250.0);
            REQUIRE (allFinite (s));
        }
        for (double sr : { 44100.0, 48000.0, 96000.0 })
        {
            const int total = (int) (sr * 5.5);
            Stereo s (total);
            Stereo v = vowel ((int) sr, 150.0f, sr);
            std::copy (v.l.begin(), v.l.end(), s.l.begin());
            std::copy (v.r.begin(), v.r.end(), s.r.begin());
            auto p = engineParams (engine, 30.0f, 0.5f);
            p.enginePitch = 7.0f; p.ghostShift = 80.0f;
            runEcho (p, s, sr);
            INFO ("engine " << engine << " sr " << sr);
            REQUIRE (allFinite (s));
            REQUIRE (peak (s.l, 0) > 0.01f); // it did sound
            float tailL = 0.0f, tailR = 0.0f;
            for (size_t i = (size_t) (total - (int) sr); i < (size_t) total; ++i) { tailL = std::max (tailL, std::fabs (s.l[i])); tailR = std::max (tailR, std::fabs (s.r[i])); }
            INFO ("last second peak " << tailL << " / " << tailR);
            REQUIRE (tailL == 0.0f);
            REQUIRE (tailR == 0.0f);
        }
    }
}

// ================================================================ v0.6 Task 13: spectral freeze
namespace
{
constexpr size_t kNone = (size_t) -1;
const double kBandCentres[26] = { 50, 63, 80, 100, 125, 160, 200, 250, 315, 400, 500, 630, 800, 1000, 1250, 1600, 2000, 2500, 3150, 4000, 5000, 6300, 8000, 10000, 12500, 16000 };

int bandOf (double fc) { for (int i = 0; i < 26; ++i) if (kBandCentres[i] == fc) return i; return -1; }

/** Mean |X|^2 per bin of periodic-Hann frames (N = 4096) ending at the given sample indices; summed into the 26 third-octave bands, in dB. */
std::vector<double> bandsDb (const std::vector<float>& v, const std::vector<size_t>& ends, double sr)
{
    constexpr int N = 4096;
    Fft fft; fft.prepare (N);
    std::vector<double> pw (N / 2 + 1, 0.0);
    std::vector<float> re (N), im (N);
    for (size_t e : ends)
    {
        for (int n = 0; n < N; ++n) { re[(size_t) n] = (float) (0.5 - 0.5 * std::cos (kTwoPi * n / N)) * v[e - N + (size_t) n]; im[(size_t) n] = 0.0f; }
        fft.forward (re.data(), im.data());
        for (int k = 0; k <= N / 2; ++k) pw[(size_t) k] += (double) re[(size_t) k] * re[(size_t) k] + (double) im[(size_t) k] * im[(size_t) k];
    }
    std::vector<double> db (26, -200.0);
    const double edge = std::pow (2.0, 1.0 / 6.0);
    for (int b = 0; b < 26; ++b)
    {
        double sum = 0.0;
        for (int k = 1; k <= N / 2; ++k)
        {
            const double f = (double) k * sr / N;
            if (f >= kBandCentres[b] / edge && f < kBandCentres[b] * edge) sum += pw[(size_t) k];
        }
        db[(size_t) b] = 10.0 * std::log10 (sum / (double) ends.size() + 1.0e-30);
    }
    return db;
}

/** Third-octave band levels (dB) of v[from, to): frames of 4096 every 1024. */
std::vector<double> thirdOctaveDb (const std::vector<float>& v, size_t from, size_t to, double sr)
{
    std::vector<size_t> ends;
    for (size_t e = from + 4096; e <= to; e += 1024) ends.push_back (e);
    return bandsDb (v, ends, sr);
}

Stereo pinkFs (int n, float amp)
{
    Stereo s (n);
    NoiseSource ns;
    for (int i = 0; i < n; ++i) s.l[(size_t) i] = s.r[(size_t) i] = amp * ns.pink();
    return s;
}

/** Runs a SpectralFreeze over `in` in 256-sample blocks; hold goes on at engageAt and off at releaseAt (block-aligned). Output = the frozen layer. */
Stereo runSf (SpectralFreeze& sf, const Stereo& in, size_t engageAt, size_t releaseAt = kNone)
{
    Stereo out ((int) in.l.size());
    for (size_t i = 0; i < in.l.size(); i += kBlock)
    {
        const int n = (int) std::min ((size_t) kBlock, in.l.size() - i);
        if (i == engageAt) sf.setHold (true);
        if (i == releaseAt) sf.setHold (false);
        sf.process (in.l.data() + i, in.r.data() + i, out.l.data() + i, out.r.data() + i, n);
    }
    return out;
}

SpectralFreeze::Params sfParams (float captureMs, float drift, float attackMs = 20.0f, float releaseMs = 200.0f, float tone = 0.0f)
{
    SpectralFreeze::Params p;
    p.captureMs = captureMs; p.drift = drift; p.attackMs = attackMs; p.releaseMs = releaseMs; p.toneDbPerOct = tone; p.levelDb = 0.0f;
    return p;
}

/** Decimates by box-averaging `by` samples. */
std::vector<float> decimate (const std::vector<float>& v, size_t from, size_t to, int by)
{
    std::vector<float> o;
    for (size_t i = from; i + (size_t) by <= to; i += (size_t) by)
    {
        float a = 0.0f;
        for (int j = 0; j < by; ++j) a += v[i + (size_t) j];
        o.push_back (a / (float) by);
    }
    return o;
}

/** Runs a Freeze effect over `in`; Params::hold goes on at engageAt and off at releaseAt (block-aligned). */
Stereo runFz (const Freeze::Params& p0, Stereo in, double sr, size_t engageAt, size_t releaseAt = kNone)
{
    Freeze fz;
    Freeze::Params p = p0; p.hold = false;
    fz.setParams (p);
    fz.prepare (sr, kBlock);
    run (fz, in, [&] (size_t i)
    {
        if (i == engageAt) { p.hold = true; fz.setParams (p); }
        if (i == releaseAt) { p.hold = false; fz.setParams (p); }
    });
    return in;
}

Freeze::Params fzParams (float attackMs, float releaseMs, float live, float drift = 0.0f, float tone = 0.0f)
{
    Freeze::Params p;
    p.captureMs = 250.0f; p.drift = drift; p.toneDbPerOct = tone; p.attackMs = attackMs; p.releaseMs = releaseMs; p.levelDb = 0.0f; p.live = live; p.mix = 1.0f;
    return p;
}
} // namespace

TEST_CASE ("Fft: sizes up to 65536 are built and round-trip")
{
    Fft fft; fft.prepare (65536);
    REQUIRE (fft.size() == 65536);
    NoiseSource ns;
    std::vector<float> re (65536), im (65536, 0.0f), ref;
    for (auto& x : re) x = ns.white();
    ref = re;
    fft.forward (re.data(), im.data());
    fft.inverse (re.data(), im.data());
    double worst = 0.0;
    for (size_t i = 0; i < ref.size(); ++i) worst = std::max (worst, (double) std::fabs (re[i] - ref[i]));
    REQUIRE (worst < 1.0e-4);
}

TEST_CASE ("SpectralFreeze: the hold keeps the captured spectrum up to 16 kHz")
{
    constexpr double sr = 48000.0;
    Stereo in = pinkFs (5 * 48000, 0.5f);
    const size_t c0 = 1024 * 94;
    SpectralFreeze sf; sf.setParams (sfParams (250.0f, 0.0f)); sf.prepare (sr, kBlock);
    Stereo out = runSf (sf, in, c0);
    std::vector<size_t> ends;
    for (size_t j = 0; (double) (j * 1024) < 0.250 * sr; ++j) ends.push_back (c0 - j * 1024);
    const auto ref = bandsDb (in.l, ends, sr);
    const size_t from = c0 + (size_t) ((0.020 + 0.5) * sr);
    const auto got = thirdOctaveDb (out.l, from, from + (size_t) (2.0 * sr), sr);
    double worst = 0.0;
    for (int b = 0; b < 26; ++b)
    {
        const double d = got[(size_t) b] - ref[(size_t) b];
        std::printf ("band %6.0f Hz: ref %7.2f dB, frozen %7.2f dB, diff %+5.2f\n", kBandCentres[b], ref[(size_t) b], got[(size_t) b], d);
        worst = std::max (worst, std::fabs (d));
    }
    INFO ("worst band deviation " << worst << " dB");
    REQUIRE (worst <= 1.0);
}

TEST_CASE ("SpectralFreeze: no loop seam")
{
    constexpr double sr = 48000.0;
    Stereo in = pinkFs (6 * 48000, 0.5f);
    const size_t c0 = 1024 * 94;
    SpectralFreeze sf; sf.setParams (sfParams (250.0f, 0.2f)); sf.prepare (sr, kBlock);
    Stereo out = runSf (sf, in, c0);
    const size_t from = c0 + (size_t) (0.3 * sr);
    REQUIRE (rms (out.l, from, from + (size_t) (3.0 * sr)) > 0.02f); // it sounds
    const auto d = decimate (out.l, from, from + (size_t) (3.0 * sr), 8); // 6 kHz: the full 48 kHz search would take 18 G multiply-adds
    const float ac = autocorrMax (d, 0, d.size(), (int) (0.050 * sr / 8.0), (int) (2.0 * sr / 8.0));
    std::printf ("frozen pink noise, Drift 20 %%: autocorrelation max %.3f (lags 50 ms - 2 s)\n", ac);
    REQUIRE (ac < 0.2f);
}

TEST_CASE ("SpectralFreeze: a frozen sine stays a steady sine")
{
    constexpr double sr = 48000.0;
    for (float f : { 1000.0f, 220.0f })
    {
        Stereo in = sineFs ((int) (6.7 * sr), f, 0.3f, sr);
        const size_t c0 = 1024 * 47;
        SpectralFreeze sf; sf.setParams (sfParams (250.0f, 0.0f)); sf.prepare (sr, kBlock);
        Stereo out = runSf (sf, in, c0);
        const size_t from = c0 + (size_t) (0.5 * sr), to = from + (size_t) (5.0 * sr);
        // level: 10 ms RMS frames (a whole number of periods, so the measurement itself does not ripple)
        const int win = (int) std::lround (std::max (1.0, std::round (0.010 * f)) * sr / f);
        std::vector<double> db;
        for (size_t i = from; i + (size_t) win <= to; i += (size_t) win) db.push_back (20.0 * std::log10 (rms (out.l, i, i + (size_t) win) + 1.0e-12));
        double mean = 0.0, var = 0.0;
        for (double x : db) mean += x;
        mean /= (double) db.size();
        for (double x : db) var += (x - mean) * (x - mean);
        const double sd = std::sqrt (var / (double) db.size());
        const double hz = zeroCrossHz (out.l, from, to, sr);
        const double cents = 1200.0 * std::log2 (hz / (double) f);
        // THD+N over 0.5 s: remove the best sine at the measured frequency
        const size_t a = from + (size_t) sr, b = a + (size_t) (0.5 * sr);
        double sc = 0.0, ss = 0.0, cc = 0.0, ssn = 0.0, cx = 0.0, sx = 0.0;
        for (size_t i = a; i < b; ++i)
        {
            const double ph = kTwoPi * hz * (double) i / sr, c = std::cos (ph), s = std::sin (ph), x = out.l[i];
            cc += c * c; ssn += s * s; sc += s * c; cx += c * x; sx += s * x;
        }
        (void) ss;
        const double det = cc * ssn - sc * sc, ac = (cx * ssn - sx * sc) / det, as = (sx * cc - cx * sc) / det;
        double resid = 0.0, sig = 0.0;
        for (size_t i = a; i < b; ++i)
        {
            const double ph = kTwoPi * hz * (double) i / sr, y = ac * std::cos (ph) + as * std::sin (ph), x = out.l[i];
            resid += (x - y) * (x - y); sig += y * y;
        }
        const double thdn = 10.0 * std::log10 (resid / sig + 1.0e-30);
        std::printf ("frozen %.0f Hz: level std %.4f dB, %.3f Hz (%+.3f cents), THD+N %.1f dB, amplitude %.4f\n", (double) f, sd, hz, cents, thdn, std::sqrt (ac * ac + as * as));
        INFO ("f " << f);
        REQUIRE (sd < 0.1);
        REQUIRE (std::fabs (cents) < 1.0);
        REQUIRE (thdn < -40.0);
    }
}

TEST_CASE ("Freeze: engaging and releasing do not click and follow Attack and Release")
{
    constexpr double sr = 48000.0;
    const size_t c0 = 1024 * 47, c1 = c0 + 1024 * 47; // c0 = 376 periods of 375 Hz: the input stops at a zero crossing
    Stereo in = sineFs ((int) (c1 + (size_t) sr), 375.0f, 0.3f, sr);
    for (size_t i = c0; i < in.l.size(); ++i) in.l[i] = in.r[i] = 0.0f;
    const float attack = 100.0f, release = 300.0f;
    Stereo out = runFz (fzParams (attack, release, 1.0f), in, sr, c0, c1);
    const float natural = 0.3f * (float) (kTwoPi * 375.0 / sr);
    INFO ("max step " << maxStep (out.l) << " natural " << natural);
    REQUIRE (maxStep (out.l) < 1.5f * natural);
    const size_t win = 128; // one period of 375 Hz: an RMS window without ripple
    const float fin = rms (out.l, c0 + (size_t) (0.4 * sr), c0 + (size_t) (0.9 * sr));
    REQUIRE (fin > 0.15f);
    double ta = -1.0, tr = -1.0;
    for (size_t i = c0; i + win <= c1 && ta < 0.0; i += 8) if (rms (out.l, i, i + win) >= 0.8913f * fin) ta = ((double) (i + win / 2) - (double) c0) / sr;
    for (size_t i = c1; i + win <= out.l.size(); i += 8) if (rms (out.l, i, i + win) >= 0.01f * fin) tr = ((double) (i + win / 2) - (double) c1) / sr;
    std::printf ("attack -1 dB at %.4f s (Attack %.3f), release -40 dB at %.4f s (Release %.3f)\n", ta, attack * 0.001, tr, release * 0.001);
    REQUIRE (ta >= 0.9 * attack * 0.001);
    REQUIRE (ta <= 1.1 * attack * 0.001);
    REQUIRE (tr >= 0.9 * release * 0.001);
    REQUIRE (tr <= 1.1 * release * 0.001);
}

TEST_CASE ("Freeze: Live sets the dry layer and Tone tilts the hold")
{
    constexpr double sr = 48000.0;
    const size_t c0 = 1024 * 47;
    {
        Stereo in = sineFs ((int) (3.0 * sr), 500.0f, 0.3f, sr);
        Stereo hi = sineFs ((int) (3.0 * sr), 3000.0f, 0.3f, sr);
        for (size_t i = c0; i < in.l.size(); ++i) in.l[i] = in.r[i] = hi.l[i]; // after the engage the live input is a 3 kHz tone
        Stereo out = runFz (fzParams (20.0f, 200.0f, 0.0f), in, sr, c0);
        const size_t a = c0 + (size_t) (0.2 * sr), b = a + (size_t) sr;
        const float held = level (out.l, 500.0f, a, b, sr), live = level (out.l, 3000.0f, a, b, sr);
        std::printf ("Live 0: frozen 500 Hz %.4f, live 3 kHz %.7f (%.1f dB below the input)\n", held, live, 20.0 * std::log10 (live / 0.3 + 1e-12));
        REQUIRE (held > 0.25f);
        REQUIRE (live < 0.3f * 1.0e-3f);
        // Live 100: both
        Stereo out2 = runFz (fzParams (20.0f, 200.0f, 1.0f), in, sr, c0);
        REQUIRE (level (out2.l, 3000.0f, a, b, sr) > 0.25f);
        REQUIRE (level (out2.l, 500.0f, a, b, sr) > 0.25f);
    }
    {
        Stereo in = whiteFs ((int) (3.0 * sr), 0.2f, sr);
        const size_t from = c0 + (size_t) (0.3 * sr), to = from + (size_t) (1.5 * sr);
        Stereo flat = runFz (fzParams (20.0f, 200.0f, 0.0f, 0.0f, 0.0f), in, sr, c0);
        Stereo tilt = runFz (fzParams (20.0f, 200.0f, 0.0f, 0.0f, 6.0f), in, sr, c0);
        const auto bf = thirdOctaveDb (flat.l, from, to, sr), bt = thirdOctaveDb (tilt.l, from, to, sr);
        const int k1 = bandOf (1000.0), k4 = bandOf (4000.0);
        const double rise = (bt[(size_t) k4] - bt[(size_t) k1]) - (bf[(size_t) k4] - bf[(size_t) k1]);
        std::printf ("Tone +6 dB/oct: 4 kHz against 1 kHz %+.2f dB (want +12)\n", rise);
        REQUIRE (std::fabs (rise - 12.0) <= 1.0);
    }
}

TEST_CASE ("Freeze: latency is 0, silent after release, finite at 44.1/48/96, CPU < 250 ms")
{
    {
        Freeze fz; fz.prepare (48000.0, kBlock);
        REQUIRE (fz.latency() == 0);
    }
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        const size_t c0 = (size_t) (sr) / 256 * 256, c1 = c0 + 256 * 188;
        Stereo in = whiteFs ((int) (5.0 * sr), 0.3f, sr);
        for (size_t i = c0; i < in.l.size(); ++i) in.l[i] = in.r[i] = 0.0f;
        Stereo out = runFz (fzParams (50.0f, 200.0f, 1.0f, 0.5f), in, sr, c0, c1);
        INFO ("sr " << sr);
        REQUIRE (allFinite (out));
        REQUIRE (rms (out.l, c0 + (size_t) (0.3 * sr), c0 + (size_t) (0.9 * sr)) > 0.05f); // the hold sounds with the input gone
        float tail = 0.0f;
        for (size_t i = c1 + (size_t) (0.4 * sr); i < out.l.size(); ++i) tail = std::max (tail, std::max (std::fabs (out.l[i]), std::fabs (out.r[i])));
        REQUIRE (tail < 1.0e-6f);
    }
    {
        // Mix 0 is the input, exactly, even while held
        Stereo in = whiteFs (48000, 0.3f, 48000.0);
        Freeze::Params p = fzParams (50.0f, 200.0f, 1.0f); p.mix = 0.0f;
        Stereo out = runFz (p, in, 48000.0, 1024);
        REQUIRE (out.l == in.l);
    }
    {
        // CPU: 1 s of stereo at 48 kHz with the hold on (after 1.5 s of capture, so the engage cost is inside the second), Capture 2 s, Drift 100 %
        constexpr double sr = 48000.0;
        Stereo in = pinkFs (48000 + 72000, 0.3f);
        Freeze::Params p = fzParams (50.0f, 200.0f, 1.0f, 1.0f); p.captureMs = 2000.0f;
        Freeze fz; fz.setParams (p); fz.prepare (sr, kBlock);
        Stereo head (72000), body (48000);
        std::copy (in.l.begin(), in.l.begin() + 72000, head.l.begin()); std::copy (in.r.begin(), in.r.begin() + 72000, head.r.begin());
        std::copy (in.l.begin() + 72000, in.l.end(), body.l.begin()); std::copy (in.r.begin() + 72000, in.r.end(), body.r.begin());
        run (fz, head);
        p.hold = true; fz.setParams (p);
        const auto t0 = std::chrono::steady_clock::now();
        run (fz, body);
        const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
        std::printf ("Freeze spectral hold, Drift 100 %%, Capture 2 s: %.1f ms per second\n", ms);
        INFO ("took " << ms << " ms");
        REQUIRE (ms < (std::getenv ("CI") ? 500.0 : 250.0));
        REQUIRE (allFinite (body));
        REQUIRE (rms (body.l, 24000, 48000) > 0.05f);
    }
}
