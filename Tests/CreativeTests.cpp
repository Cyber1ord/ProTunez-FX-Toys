// Tests for the creative effects (v0.6 Tasks 11-18): Echo engines first. No JUCE needed.
#include "../Source/DSP/BundledIrs.h"
#include "../Source/DSP/Convolver.h"
#include "../Source/DSP/Echo.h"
#include "../Source/DSP/FdnRoom.h"
#include "../Source/DSP/Fft.h"
#include "../Source/DSP/Freeze.h"
#include "../Source/DSP/Grains.h"
#include "../Source/DSP/IrTools.h"
#include "../Source/DSP/SpectralFreeze.h"
#include "../Source/DSP/SincReader.h"
#include "../Source/DSP/Space.h"
#include "../Source/DSP/Stutter.h"
#include "EchoGolden.h"
#include "TestSignals.h"
#include <algorithm>
#include <atomic>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <new>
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

// ================================================================ Stutter (v0.6 Task 14)
namespace
{
struct StRun
{
    double bpm = 120.0, ppq0 = 0.0, sr = 48000.0;
    bool playing = true;
    size_t pressAt = kNone, releaseAt = kNone;
    size_t jumpAt = kNone; double jumpPpq = 0.0, jumpBpm = 0.0;   // at this sample ppq is set to jumpPpq and bpm to jumpBpm
};

/** Runs a Stutter over `s` in 256-sample blocks with a transport that advances sample-accurately. */
void runStutter (Stutter& st, Stereo& s, StRun cfg)
{
    st.prepare (cfg.sr, kBlock);
    double ppq = cfg.ppq0, bpm = cfg.bpm;
    for (size_t i = 0; i < s.l.size(); i += kBlock)
    {
        const int n = (int) std::min ((size_t) kBlock, s.l.size() - i);
        if (i == cfg.jumpAt) { ppq = cfg.jumpPpq; bpm = cfg.jumpBpm; }
        Transport t; t.bpm = bpm; t.ppq = ppq; t.timeInSamples = (std::int64_t) i; t.playing = cfg.playing;
        st.setTransport (t);
        if (i == cfg.pressAt) st.press();
        if (i == cfg.releaseAt) st.release();
        st.process (s.l.data() + i, s.r.data() + i, n);
        ppq += (double) n * bpm / (60.0 * cfg.sr);
    }
}

double maxAbsDiff (const std::vector<float>& a, size_t ia, const std::vector<float>& b, size_t ib, size_t n)
{
    double m = 0.0;
    for (size_t i = 0; i < n; ++i) m = std::max (m, (double) std::fabs (a[ia + i] - b[ib + i]));
    return m;
}
} // namespace

TEST_CASE ("Stutter: slices start on the host grid to the sample and repeat N times")
{
    constexpr double sr = 48000.0;
    Stereo in = whiteFs (60000, 0.3f, sr);
    Stereo out = in;
    Stutter::Params p; p.on = true; p.note = 3; p.trig = Stutter::Trigger::everyBar; p.repeats = 4; p.gate = 1.0f;
    Stutter st; st.setParams (p);
    StRun cfg; cfg.ppq0 = 3.9;
    runStutter (st, out, cfg);
    const size_t t0 = 2400, S = 6000, edge = 96 + 4;   // ppq 4.0 is 0.1 beat = 50 ms after the start; 1/16 at 120 BPM = 125 ms
    // live until the grid point, exactly
    REQUIRE (maxAbsDiff (out.l, 0, in.l, 0, t0) == 0.0);
    // repeats 1..3 are copies of the slice that starts at t0
    for (size_t k = 1; k < 4; ++k)
    {
        INFO ("repeat " << k);
        REQUIRE (maxAbsDiff (out.l, t0 + k * S + edge, in.l, t0 + edge, S - 2 * edge) < 1.0e-4);
        // one sample off the grid is not a copy
        REQUIRE (maxAbsDiff (out.l, t0 + k * S + edge + 1, in.l, t0 + edge, S - 2 * edge) > 0.01);
        REQUIRE (maxAbsDiff (out.l, t0 + k * S + edge - 1, in.l, t0 + edge, S - 2 * edge) > 0.01);
    }
    // then live again
    REQUIRE (maxAbsDiff (out.l, t0 + 4 * S + 2 * edge, in.l, t0 + 4 * S + 2 * edge, 60000 - (t0 + 4 * S + 2 * edge)) == 0.0);
}

TEST_CASE ("Stutter: note values give the right slice length at any tempo")
{
    const double beats[7] = { 1.0, 0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125, 0.0625 };   // 1/4 1/8 1/8T 1/16 1/16T 1/32 1/64
    for (double sr : { 44100.0, 48000.0, 96000.0 })
        for (double bpm : { 90.0, 120.0, 174.0 })
            for (int note = 0; note < 7; ++note)
            {
                const double want = beats[note] * 60.0 / bpm * sr;
                INFO ("note " << note << " bpm " << bpm << " sr " << sr);
                REQUIRE (std::fabs (Stutter::sliceSamples (note, bpm, sr) - want) <= 1.0);
            }
    REQUIRE (Stutter::sliceSamples (0, 30.0, 48000.0) == Approx (96000.0).margin (1.0));   // the longest slice: 1/4 at 30 BPM = 2 s
    REQUIRE (Stutter::sliceSamples (2, 120.0, 48000.0) == Approx (8000.0).margin (1.0));    // 1/8T is 2/3 of a 1/8
}

TEST_CASE ("Stutter: edges are faded, decay and pitch glide apply")
{
    constexpr double sr = 48000.0;
    const size_t S = 12000;   // 1/8 at 120 BPM
    {
        Stereo in = sineFs (4096 + 5 * (int) S, 440.0f, 0.3f, sr);
        Stereo out = in;
        Stutter::Params p; p.on = true; p.note = 1; p.repeats = 4; p.gate = 1.0f; p.decayDb = 6.0f;
        Stutter st; st.setParams (p);
        StRun cfg; cfg.pressAt = 4096;
        runStutter (st, out, cfg);
        const float natural = 0.3f * (float) (kTwoPi * 440.0 / sr);
        INFO ("max step " << maxStep (out.l) << " natural " << natural);
        REQUIRE (maxStep (out.l) < 1.5f * natural + 0.005f);
        const float r0 = rms (out.l, 4096 + 2000, 4096 + 10000);
        REQUIRE (r0 == Approx (0.3f / std::sqrt (2.0f)).epsilon (0.02));
        for (size_t k = 1; k < 4; ++k)
        {
            const float rk = rms (out.l, 4096 + k * S + 2000, 4096 + k * S + 10000);
            const double db = 20.0 * std::log10 ((double) rk / (double) r0);
            std::printf ("decay: repeat %zu at %.2f dB (want %.1f)\n", k, db, -6.0 * (double) k);
            REQUIRE (std::fabs (db + 6.0 * (double) k) <= 0.5);
        }
    }
    {
        Stereo in = sineFs (4096 + 5 * (int) S, 1000.0f, 0.3f, sr);
        Stereo out = in;
        Stutter::Params p; p.on = true; p.note = 1; p.repeats = 4; p.gate = 1.0f; p.glideSt = -12.0f;
        Stutter st; st.setParams (p);
        StRun cfg; cfg.pressAt = 4096;
        runStutter (st, out, cfg);
        const float want = 1000.0f * std::pow (2.0f, -9.0f / 12.0f);   // repeat 3 of 4: k / N of the glide
        const float hz = zeroCrossHz (out.l, 4096 + 3 * S + 1500, 4096 + 3 * S + 6500, sr);
        const float hz1 = zeroCrossHz (out.l, 4096 + S + 1500, 4096 + S + 6500, sr);
        std::printf ("glide -12 st over 4 repeats: repeat 1 %.1f Hz, last repeat %.1f Hz (want %.1f)\n", (double) hz1, (double) hz, (double) want);
        REQUIRE (hz == Approx (want).epsilon (0.01));
        REQUIRE (hz1 == Approx (1000.0f * std::pow (2.0f, -3.0f / 12.0f)).epsilon (0.01));
    }
}

TEST_CASE ("Stutter: Gate shortens each repeat and Reverse plays it backwards")
{
    constexpr double sr = 48000.0;
    const size_t S = 6000, t0 = 4096;   // 1/16 at 120 BPM
    {
        Stereo in = whiteFs (4096 + 6 * (int) S, 0.3f, sr);
        Stereo out = in;
        Stutter::Params p; p.on = true; p.note = 3; p.repeats = 4; p.gate = 0.5f;
        Stutter st; st.setParams (p);
        StRun cfg; cfg.pressAt = t0;
        runStutter (st, out, cfg);
        for (size_t k = 0; k < 4; ++k)
        {
            const size_t a = t0 + k * S + 3000 + 96 + 2, b = t0 + (k + 1) * S - 2;
            const float pk = peak (std::vector<float> (out.l.begin() + (long) a, out.l.begin() + (long) b));
            INFO ("repeat " << k << " tail peak " << pk);
            REQUIRE (pk < 3.0e-5f);   // -80 dB re 0.3
            REQUIRE (rms (out.l, t0 + k * S + 200, t0 + k * S + 2800) > 0.1f);   // the first half sounds
        }
    }
    {
        // a chirp, so the reversed slice is not like the forward one
        Stereo in (4096 + 6 * (int) S);
        for (size_t i = 0; i < in.l.size(); ++i)
        {
            const double u = std::max (0.0, (double) i - (double) t0) / sr;
            in.l[i] = in.r[i] = 0.3f * (float) std::sin (kTwoPi * (300.0 * u + 0.5 * 12000.0 * u * u));
        }
        Stereo out = in;
        Stutter::Params p; p.on = true; p.note = 3; p.repeats = 3; p.gate = 1.0f; p.reverse = true;
        Stutter st; st.setParams (p);
        StRun cfg; cfg.pressAt = t0;
        runStutter (st, out, cfg);
        double sxy = 0.0, sxx = 0.0, syy = 0.0, fxy = 0.0, fyy = 0.0;
        for (size_t k = 150; k < S - 150; ++k)
        {
            const double y = out.l[t0 + S + k], x = in.l[t0 + S - 1 - k], f = in.l[t0 + k];
            sxy += x * y; sxx += x * x; syy += y * y; fxy += f * y; fyy += f * f;
        }
        const double cr = sxy / std::sqrt (sxx * syy), cf = fxy / std::sqrt (fyy * syy);
        std::printf ("reverse: correlation with the reversed slice %.4f, with the forward slice %.4f\n", cr, cf);
        REQUIRE (cr > 0.9);
        REQUIRE (std::fabs (cf) < 0.5);
    }
}

TEST_CASE ("Stutter: Hold works with the transport stopped, bar triggers wait for play")
{
    constexpr double sr = 48000.0;
    const size_t t0 = 5120, S = 6000, edge = 100;
    {
        Stereo in = whiteFs (30000, 0.3f, sr);
        Stereo out = in;
        Stutter::Params p; p.on = true; p.note = 3; p.repeats = 3; p.gate = 1.0f; p.trig = Stutter::Trigger::hold;
        Stutter st; st.setParams (p);
        StRun cfg; cfg.playing = false; cfg.pressAt = t0;
        runStutter (st, out, cfg);
        REQUIRE (maxAbsDiff (out.l, 0, in.l, 0, t0) == 0.0);
        for (size_t k = 1; k < 3; ++k)
        {
            INFO ("repeat " << k);
            REQUIRE (maxAbsDiff (out.l, t0 + k * S + edge, in.l, t0 + edge, S - 2 * edge) < 1.0e-4);
            REQUIRE (maxAbsDiff (out.l, t0 + k * S + edge + 1, in.l, t0 + edge, S - 2 * edge) > 0.01);
        }
    }
    {
        Stereo in = whiteFs (200000, 0.3f, sr);
        Stereo out = in;
        Stutter::Params p; p.on = true; p.note = 3; p.repeats = 4; p.trig = Stutter::Trigger::everyBar;
        Stutter st; st.setParams (p);
        StRun cfg; cfg.playing = false; cfg.ppq0 = 3.9;
        runStutter (st, out, cfg);
        REQUIRE (out.l == in.l);
        REQUIRE (out.r == in.r);
        REQUIRE (st.repeatIndex() == -1);
    }
    {
        // the same transport playing does trigger
        Stereo in = whiteFs (20000, 0.3f, sr);
        Stereo out = in;
        Stutter::Params p; p.on = true; p.note = 3; p.repeats = 4; p.trig = Stutter::Trigger::everyBar;
        Stutter st; st.setParams (p);
        StRun cfg; cfg.playing = true; cfg.ppq0 = 3.9;
        runStutter (st, out, cfg);
        REQUIRE (out.l != in.l);
    }
}

TEST_CASE ("Stutter: a loop jump or tempo change mid-stutter does not click or read outside the slice")
{
    constexpr double sr = 48000.0;
    Stereo in = sineFs (120000, 700.0f, 0.3f, sr);
    Stereo out = in;
    Stutter::Params p; p.on = true; p.note = 3; p.repeats = 4; p.gate = 1.0f; p.trig = Stutter::Trigger::everyBar; p.glideSt = 5.0f;
    Stutter st; st.setParams (p);
    StRun cfg; cfg.ppq0 = 3.5;
    cfg.jumpAt = 20224;                         // inside repeat 2 (the slice starts at sample 12000, 6000 long)
    // ppq at the jump would be 3.5 + 20224 * 2 / 48000 = 4.34...; jump back 4 beats and go to 140 BPM
    const double ppqAtJump = 3.5 + 20224.0 * 120.0 / (60.0 * sr);
    cfg.jumpPpq = ppqAtJump - 4.0; cfg.jumpBpm = 140.0;
    runStutter (st, out, cfg);
    const float natural = 0.3f * (float) (kTwoPi * 700.0 / sr);
    INFO ("max step " << maxStep (out.l) << " natural " << natural);
    REQUIRE (maxStep (out.l) < 1.5f * natural + 0.005f);
    REQUIRE (st.outOfSliceReads() == 0);
    // the next slice starts on the new grid: ppq 4.0 after the jump, 140 BPM, a slice of 1/16 at 140 BPM
    const double bps = 140.0 / (60.0 * sr);
    const size_t t1 = (size_t) (cfg.jumpAt + (size_t) std::ceil ((4.0 - cfg.jumpPpq) / bps - 1.0e-6));
    const size_t S2 = (size_t) std::llround (0.25 * 60.0 / 140.0 * sr), edge = 100;
    REQUIRE (t1 + 2 * S2 < 120000);
    REQUIRE (maxAbsDiff (out.l, t1 + edge, in.l, t1 + edge, S2 - 2 * edge) < 1.0e-4);   // repeat 0 of the new slice is live and starts at t1
    REQUIRE (maxAbsDiff (out.l, t1 - 50, in.l, t1 - 50, 50) == 0.0);                     // live right up to t1
    // the slice length is the new one: repeat 0 ends (a window edge) at t1 + S2, repeat 1 starts there
    float edgeLevel = 1.0f;
    for (size_t i = t1 + S2 - 1; i <= t1 + S2 + 1; ++i) edgeLevel = std::min (edgeLevel, std::fabs (out.l[i]));
    REQUIRE (edgeLevel < 0.02f);
}

namespace
{
Stereo runFzSt (Freeze::Params p, Stereo in, double sr, size_t pressAt, size_t releaseAt = kNone, size_t holdAt = kNone)
{
    Freeze fz;
    fz.setParams (p);
    fz.prepare (sr, kBlock);
    const double bps = p.stutter.on ? 120.0 / (60.0 * sr) : 0.0;
    run (fz, in, [&] (size_t i)
    {
        Transport t; t.bpm = 120.0; t.ppq = (double) i * bps; t.timeInSamples = (std::int64_t) i; t.playing = true;
        fz.setTransport (t);
        if (i == holdAt) { p.hold = true; fz.setParams (p); }
        if (i == pressAt) fz.stutterPress();
        if (i == releaseAt) { fz.stutterRelease(); p.hold = false; fz.setParams (p); }
    });
    return in;
}
} // namespace

TEST_CASE ("Freeze with stutter: latency 0, silent after release, finite at 44.1/48/96, worst setting under 250 ms per second")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        Freeze::Params p = fzParams (50.0f, 200.0f, 1.0f, 0.5f);
        p.mix = 1.0f;
        p.stutter.on = true; p.stutter.note = 3; p.stutter.repeats = 16; p.stutter.gate = 0.9f; p.stutter.trig = Stutter::Trigger::hold;
        const size_t c0 = (size_t) (sr) / 256 * 256, c1 = c0 + (size_t) (sr) / 256 * 256;   // released 1 s after the press
        Stereo in = whiteFs ((int) (6.0 * sr), 0.3f, sr);
        for (size_t i = c0 + (size_t) (0.3 * sr); i < in.l.size(); ++i) in.l[i] = in.r[i] = 0.0f;   // the input stops soon after the press
        Freeze fz; fz.setParams (p); fz.prepare (sr, kBlock);
        REQUIRE (fz.latency() == 0);
        Stereo out = runFzSt (p, in, sr, c0, c1);
        INFO ("sr " << sr);
        REQUIRE (allFinite (out));
        // the repeats keep sounding with the input gone (slice 125 ms, 16 repeats = 2 s)
        REQUIRE (rms (out.l, c0 + (size_t) (0.5 * sr), c0 + (size_t) (0.9 * sr)) > 0.05f);
        float tail = 0.0f;
        for (size_t i = c1 + (size_t) (0.4 * sr); i < out.l.size(); ++i) tail = std::max (tail, std::max (std::fabs (out.l[i]), std::fabs (out.r[i])));
        REQUIRE (tail < 1.0e-6f);
    }
    {
        // CPU: 1 s of 48 kHz stereo, hold + stutter 1/64 (32 repeats fill the second), glide -24, Drift 100 %
        constexpr double sr = 48000.0;
        Stereo in = pinkFs (48000 + 72000, 0.3f);
        Freeze::Params p = fzParams (50.0f, 200.0f, 1.0f, 1.0f); p.captureMs = 2000.0f;
        p.stutter.on = true; p.stutter.note = 6; p.stutter.repeats = 32; p.stutter.glideSt = -24.0f; p.stutter.gate = 0.9f;
        Freeze fz; fz.setParams (p); fz.prepare (sr, kBlock);
        Transport tp; tp.bpm = 120.0; tp.playing = true; fz.setTransport (tp);
        Stereo head (72000), body (48000);
        std::copy (in.l.begin(), in.l.begin() + 72000, head.l.begin()); std::copy (in.r.begin(), in.r.begin() + 72000, head.r.begin());
        std::copy (in.l.begin() + 72000, in.l.end(), body.l.begin()); std::copy (in.r.begin() + 72000, in.r.end(), body.r.begin());
        run (fz, head);
        p.hold = true; fz.setParams (p); fz.stutterPress();
        const auto t0 = std::chrono::steady_clock::now();
        run (fz, body);
        const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
        std::printf ("Freeze hold + stutter 1/64 x32, glide -24, Drift 100 %%: %.1f ms per second\n", ms);
        INFO ("took " << ms << " ms");
        REQUIRE (ms < (std::getenv ("CI") ? 500.0 : 250.0));
        REQUIRE (allFinite (body));
        REQUIRE (fz.stutter().outOfSliceReads() == 0);
        REQUIRE (rms (body.l, 24000, 48000) > 0.05f);
    }
}

// ================================================================ Crystal Echo granular engine (v0.6 Task 16)
namespace
{
CrystalEcho::Params crParams()
{
    CrystalEcho::Params p;
    p.pitchCents = 0.0f; p.spliceMs = 100.0f; p.delayMs = 0.0f; p.recycle = 0.0f; p.mix = 1.0f; p.thresholdDb = -60.0f; p.gateDuck = 0.0f;
    p.direction = CrystalEcho::forward; p.density = 2.0f; p.sprayMs = 0.0f; p.pitchSprayCents = 0.0f; p.quantize = false;
    p.spread = 0.0f; p.hold = false; p.recycleMode = CrystalEcho::stack;
    return p;
}

Stereo runCr (const CrystalEcho::Params& p, Stereo s, double sr, CrystalEcho* keep = nullptr)
{
    CrystalEcho local;
    CrystalEcho& e = keep ? *keep : local;
    e.setParams (p); e.prepare (sr, kBlock);
    run (e, s);
    return s;
}

/** Frequency of the strongest line near f0 (+-4 %) in v[from, from + n): Hann DFT on a 0.25 Hz grid. */
double lineHz (const std::vector<float>& v, size_t from, size_t n, double sr, double f0)
{
    auto pk = spectralPeaks (v, from, from + n, sr, (float) (f0 * 0.96), (float) (f0 * 1.04));
    return pk.empty() ? 0.0 : (double) pk[0].hz;
}

/** Largest bin amplitude of a Hann-windowed 65536-point FFT of v[from, from + 65536), as a fraction of `ref`. */
double fftMaxAmp (const std::vector<float>& v, size_t from, double ref, double* atHz = nullptr, double sr = 48000.0)
{
    static Fft fft; static bool ready = false;
    if (! ready) { fft.prepare (65536); ready = true; }
    std::vector<float> re (65536), im (65536, 0.0f);
    double ws = 0.0;
    for (int i = 0; i < 65536; ++i) { const double h = 0.5 - 0.5 * std::cos (kTwoPi * i / 65536.0); re[(size_t) i] = (float) (h * v[from + (size_t) i]); ws += h; }
    fft.forward (re.data(), im.data());
    double best = 0.0; int bk = 0;
    for (int k = 1; k < 32768; ++k) { const double m = std::sqrt ((double) re[(size_t) k] * re[(size_t) k] + (double) im[(size_t) k] * im[(size_t) k]); if (m > best) { best = m; bk = k; } }
    if (atHz) *atHz = bk * sr / 65536.0;
    return 2.0 * best / ws / ref;
}

/** Local maxima above `floorDb` re the strongest of a Blackman-Harris windowed, zero-padded 65536-point FFT of v[from, from + n); frequencies refined by a parabola on the dB values. */
std::vector<double> bhPeaks (const std::vector<float>& v, size_t from, size_t n, double sr, double floorDb, double loHz = 60.0, double hiHz = 9000.0)
{
    static Fft fft; static bool ready = false;
    if (! ready) { fft.prepare (65536); ready = true; }
    std::vector<float> re (65536, 0.0f), im (65536, 0.0f);
    for (size_t i = 0; i < n; ++i)
    {
        const double x = kTwoPi * (double) i / (double) (n - 1);
        const double w = 0.35875 - 0.48829 * std::cos (x) + 0.14128 * std::cos (2 * x) - 0.01168 * std::cos (3 * x);
        re[i] = (float) (w * v[from + i]);
    }
    fft.forward (re.data(), im.data());
    std::vector<double> db (32768);
    double mx = 1.0e-30;
    for (int k = 0; k < 32768; ++k) { db[(size_t) k] = std::sqrt ((double) re[(size_t) k] * re[(size_t) k] + (double) im[(size_t) k] * im[(size_t) k]); mx = std::max (mx, db[(size_t) k]); }
    for (auto& d : db) d = 20.0 * std::log10 (d / mx + 1.0e-12);
    std::vector<double> hz;
    const int lo = (int) (loHz * 65536.0 / sr), hi = std::min (32766, (int) (hiHz * 65536.0 / sr));
    for (int k = std::max (1, lo); k <= hi; ++k)
        if (db[(size_t) k] > floorDb && db[(size_t) k] > db[(size_t) k - 1] && db[(size_t) k] >= db[(size_t) k + 1])
        {
            const double a = db[(size_t) k - 1], b = db[(size_t) k], c = db[(size_t) k + 1];
            const double off = 0.5 * (a - c) / (a - 2 * b + c);
            hz.push_back (((double) k + off) * sr / 65536.0);
        }
    return hz;
}

bool onCMajor (double hz, double tol)
{
    static const int deg[7] = { 0, 2, 4, 5, 7, 9, 11 };
    for (int m = 24; m < 120; ++m)
    {
        bool in = false;
        for (int d : deg) in = in || (m % 12) == d;
        if (! in) continue;
        const double f = 440.0 * std::pow (2.0, (m - 69) / 12.0);
        if (std::fabs (hz / f - 1.0) <= tol) return true;
    }
    return false;
}
} // namespace

TEST_CASE ("Grains: Pitch moves a sine by the set cents")
{
    constexpr double sr = 48000.0;
    Stereo in = sineFs (4 * 48000, 1000.0f, 0.5f, sr);
    for (float cents : { 1200.0f, -700.0f, 2400.0f, 1900.0f, -2400.0f })
    {
        CrystalEcho::Params p = crParams(); p.pitchCents = cents;
        Stereo out = runCr (p, in, sr);
        const double want = 1000.0 * std::pow (2.0, (double) cents / 1200.0);
        const double got = lineHz (out.l, 2 * 48000, 48000, sr, want);
        std::printf ("Crystal pitch %+.0f cents: %.2f Hz (want %.2f)\n", (double) cents, got, want);
        INFO ("cents " << cents << " got " << got << " want " << want);
        REQUIRE (std::fabs (got / want - 1.0) < 0.005);
        REQUIRE (peak (out.l, 2 * 48000) > 0.3f);
    }
}

TEST_CASE ("Grains: the window sum is constant, so a steady tone has no grain buzz")
{
    constexpr double sr = 48000.0;
    const size_t onset = 24000;
    Stereo in (4 * 48000);
    {
        Stereo t = sineFs (4 * 48000, 440.0f, 0.5f, sr);
        for (size_t i = onset; i < in.l.size(); ++i) in.l[i] = in.r[i] = t.l[i];
    }
    struct Case { int window; float density; };
    std::vector<Case> cases;
    for (float d : { 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f, 1.5f, 2.5f, 3.7f }) cases.push_back ({ CrystalEcho::smooth, d });
    for (float d : { 3.0f, 4.0f, 8.0f }) cases.push_back ({ CrystalEcho::square, d });
    for (float d : { 4.0f, 8.0f }) cases.push_back ({ CrystalEcho::pluck, d });
    for (const Case& c : cases)
    {
        CrystalEcho::Params p = crParams(); p.density = c.density; p.window = c.window;
        Stereo out = runCr (p, in, sr);
        INFO ("window " << c.window << " density " << c.density);
        // the wet is a delayed copy of the input: first sound at least the interpolator half-width after the onset
        size_t first = onset;
        while (first < out.l.size() && std::fabs (out.l[first]) < 1.0e-4f) ++first;
        const int d0 = (int) first - (int) onset - 1;
        REQUIRE (d0 >= 20);
        // 5 ms RMS envelope over 1.5 s .. 3.5 s
        const size_t blk = (size_t) (0.005 * sr);
        double lo = 1.0e9, hi = 0.0;
        for (size_t a = (size_t) (1.5 * sr); a + blk <= (size_t) (3.5 * sr); a += blk)
        {
            const double r = rms (out.l, a, a + blk);
            lo = std::min (lo, r); hi = std::max (hi, r);
        }
        const double varDb = 20.0 * std::log10 (hi / std::max (lo, 1.0e-9));
        std::printf ("Crystal window %d density %.1f: envelope variation %.3f dB, delay %d\n", c.window, (double) c.density, varDb, d0);
        REQUIRE (varDb < 1.0);
    }
}

TEST_CASE ("Grains: Quantize puts every grain on a scale note")
{
    constexpr double sr = 48000.0;
    const size_t S = 19200; // 400 ms
    Stereo in = sineFs (26 * (int) S, 300.0f, 0.5f, sr);
    CrystalEcho::Params p = crParams();
    p.spliceMs = 400.0f; p.density = 1.0f; p.pitchSprayCents = 1200.0f; p.quantize = true; p.key = 0; p.scale = CrystalEcho::major;
    Stereo out = runCr (p, in, sr);
    int worst = 0;
    std::vector<int> notes;
    for (size_t k = 2; k < 25; ++k)
    {
        const size_t from = k * S + 2400, n = S - 4800;
        const auto pk = bhPeaks (out.l, from, n, sr, -40.0);
        INFO ("grain " << k << " peaks " << pk.size());
        REQUIRE (! pk.empty());
        for (double hz : pk)
        {
            INFO ("grain " << k << " peak " << hz << " Hz");
            REQUIRE (onCMajor (hz, 0.005));
            notes.push_back ((int) std::lround (69.0 + 12.0 * std::log2 (hz / 440.0)));
        }
        worst = std::max (worst, (int) pk.size());
    }
    std::sort (notes.begin(), notes.end());
    notes.erase (std::unique (notes.begin(), notes.end()), notes.end());
    std::printf ("Crystal quantize: %zu different notes over 23 grains, most peaks in a grain %d\n", notes.size(), worst);
    REQUIRE (notes.size() >= 6);
}

TEST_CASE ("Grains: Reverse plays each splice backwards")
{
    constexpr double sr = 48000.0;
    const size_t S = 4800;
    const int n = 6 * 48000;
    Stereo in (n);
    for (int i = 0; i < n; ++i)
    {
        const double t = (double) i / sr;
        in.l[(size_t) i] = in.r[(size_t) i] = 0.5f * (float) std::sin (kTwoPi * (300.0 * t + 0.5 * (5700.0 / 6.0) * t * t));
    }
    CrystalEcho::Params p = crParams(); p.direction = CrystalEcho::reverse; p.density = 1.0f;
    Stereo out = runCr (p, in, sr);
    for (size_t k = 3; k < 50; k += 4)
    {
        double best = -1.0; int bd = -1;
        for (int d = 0; d <= 300; ++d)
        {
            double sxy = 0, sxx = 0, syy = 0;
            for (size_t t = S / 10; t < S - S / 10; ++t)
            {
                const double a = out.l[k * S + t], b = in.l[k * S - (size_t) d - t];
                sxy += a * b; sxx += a * a; syy += b * b;
            }
            const double c = sxy / std::sqrt (sxx * syy + 1.0e-30);
            if (c > best) { best = c; bd = d; }
        }
        INFO ("grain " << k << " best delay " << bd);
        REQUIRE (best > 0.9);
    }
}

TEST_CASE ("Grains: Recycle keeps the highs over 8 passes")
{
    constexpr double sr = 48000.0;
    const double T = (12000.0 + 21.0) / sr; // Delay 250 ms plus the interpolator's minimum delay
    CrystalEcho::Params p = crParams(); p.delayMs = 250.0f; p.spliceMs = 100.0f; p.recycle = 0.8f; p.recycleMode = CrystalEcho::clean;
    Stereo in = noiseBurst ((int) (sr * 9.5 * T + sr * 2.0), sr);
    const double t0 = tiltDb (in.l, (size_t) ((kBurstStart - 0.010) * sr), sr);
    Stereo out = runCr (p, in, sr);
    const size_t blk = (size_t) (kBurstLen * sr);
    const double first = rms (out.l, (size_t) ((kBurstStart + T) * sr), (size_t) ((kBurstStart + T) * sr) + blk);
    REQUIRE (first > 0.01);
    for (int k = 1; k <= 8; ++k)
    {
        const size_t a = (size_t) ((kBurstStart + k * T) * sr);
        const double lvl = rms (out.l, a, a + blk);
        const double drop = t0 - tiltDb (out.l, (size_t) ((kBurstStart + k * T - 0.010) * sr), sr);
        std::printf ("Crystal recycle pass %d: level %.2f dB re pass 1 (want %.2f), tilt drop %.3f dB\n", k, 20.0 * std::log10 (lvl / first), 20.0 * std::log10 (std::pow (0.8, k - 1)), drop);
        INFO ("pass " << k);
        REQUIRE (lvl > 0.0f);
        REQUIRE (std::fabs (20.0 * std::log10 (lvl / first) - 20.0 * std::log10 (std::pow (0.8, k - 1))) < 1.0);
        REQUIRE (drop <= 0.5 * k);
    }
}

TEST_CASE ("Grains: up-shifted grains do not alias and never read the future")
{
    {
        // 44.1 kHz: 15 kHz at +700 cents would land at 22.5 kHz, above Nyquist; the anti-alias filter removes it
        constexpr double sr = 44100.0;
        Stereo in = sineFs (3 * 44100, 15000.0f, 0.5f, sr);
        CrystalEcho::Params p = crParams(); p.pitchCents = 700.0f;
        Stereo out = runCr (p, in, sr);
        double at = 0.0;
        const double amp = fftMaxAmp (out.l, 44100 + 4096, 0.5, &at, sr);
        const double db = 20.0 * std::log10 (amp + 1.0e-12);
        std::printf ("Crystal alias: loudest line %.1f Hz at %.1f dB re the input\n", at, db);
        REQUIRE (db < -60.0);
    }
    {
        // a lone click: nothing may answer it at the same sample (a grain cannot read the write head), and the counter stays 0
        constexpr double sr = 48000.0;
        const size_t t0 = 30000;
        Stereo in (3 * 48000);
        in.l[t0] = in.r[t0] = 1.0f;
        for (int dir : { (int) CrystalEcho::forward, (int) CrystalEcho::reverse, (int) CrystalEcho::randomDir })
            for (float cents : { 1200.0f, 2400.0f })
            {
                CrystalEcho::Params p = crParams(); p.pitchCents = cents; p.spliceMs = 300.0f; p.direction = dir; p.density = 4.0f; p.pitchSprayCents = 600.0f; p.sprayMs = 100.0f;
                CrystalEcho e;
                Stereo out = runCr (p, in, sr, &e);
                INFO ("dir " << dir << " cents " << cents);
                REQUIRE (out.l[t0] == 0.0f);
                REQUIRE (e.futureReads() == 0);
                REQUIRE (e.droppedGrains() == 0);
            }
    }
}

TEST_CASE ("Grains: Gate and Duck follow the input")
{
    constexpr double sr = 48000.0;
    Stereo in (6 * 48000);
    {
        Stereo t = sineFs (6 * 48000, 1000.0f, 1.0f, sr);
        for (size_t i = 0; i < in.l.size(); ++i)
        {
            const double s = (double) i / sr;
            const float a = (s >= 2.0 && s < 4.0) ? 0.001f : 0.5f;
            in.l[i] = in.r[i] = a * t.l[i];
        }
    }
    CrystalEcho::Params p = crParams(); p.spliceMs = 50.0f; p.thresholdDb = -30.0f; p.attackMs = 5.0f; p.releaseMs = 50.0f;
    Stereo base = runCr (p, in, sr);
    p.gateDuck = -1.0f;
    Stereo duck = runCr (p, in, sr);
    p.gateDuck = 1.0f;
    Stereo gate = runCr (p, in, sr);
    auto win = [&] (const Stereo& s, double a, double b) { return (double) rms (s.l, (size_t) (a * sr), (size_t) (b * sr)); };
    auto db = [] (double a, double b) { return 20.0 * std::log10 ((a + 1.0e-12) / (b + 1.0e-12)); };
    const double dA = db (win (duck, 1.0, 1.8), win (base, 1.0, 1.8)), dQ = db (win (duck, 3.0, 3.8), win (base, 3.0, 3.8));
    const double gA = db (win (gate, 1.0, 1.8), win (base, 1.0, 1.8)), gQ = db (win (gate, 3.0, 3.8), win (base, 3.0, 3.8));
    const double dB = db (win (duck, 5.0, 5.8), win (base, 5.0, 5.8)), gB = db (win (gate, 5.0, 5.8), win (base, 5.0, 5.8));
    std::printf ("Crystal Duck -100: above %.1f dB, below %.1f dB, above again %.1f dB; Gate +100: above %.1f dB, below %.1f dB, above again %.1f dB\n", dA, dQ, dB, gA, gQ, gB);
    REQUIRE (win (base, 1.0, 1.8) > 0.1);
    REQUIRE (dA <= -20.0);
    REQUIRE (dB <= -20.0);
    REQUIRE (std::fabs (dQ) < 1.0);
    REQUIRE (gQ <= -40.0);
    REQUIRE (std::fabs (gA) < 1.0);
    REQUIRE (std::fabs (gB) < 1.0);
}

TEST_CASE ("Grains: densest setting under 250 ms per second, no dropped grains, silent and finite at 44.1/48/96")
{
    {
        // exact silence in: exact silence out
        Stereo in (48000);
        CrystalEcho::Params p = crParams(); p.density = 8.0f; p.spliceMs = 30.0f; p.pitchCents = 2400.0f; p.recycle = 0.9f;
        Stereo out = runCr (p, in, 48000.0);
        REQUIRE (peak (out.l) == 0.0f);
        REQUIRE (peak (out.r) == 0.0f);
    }
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        INFO ("sr " << sr);
        {
            // extreme settings stay finite
            Stereo in = whiteFs ((int) (2 * sr), 0.5f, sr);
            CrystalEcho::Params p = crParams(); p.density = 8.0f; p.spliceMs = 30.0f; p.pitchCents = 2400.0f; p.sprayMs = 500.0f; p.pitchSprayCents = 1200.0f;
            p.recycle = 1.0f; p.direction = CrystalEcho::randomDir; p.quantize = true; p.spread = 1.0f; p.mix = 0.5f; p.spliceLR = 0.5f; p.pitchLRCents = 100.0f; p.delayLRMs = 50.0f;
            CrystalEcho e;
            Stereo out = runCr (p, in, sr, &e);
            REQUIRE (allFinite (out));
            REQUIRE (peak (out.l) < 8.0f);
            REQUIRE (e.droppedGrains() == 0);
            REQUIRE (e.futureReads() == 0);
        }
        {
            // a burst, then 5 s of nothing: the recycled sound dies away to exact silence
            Stereo in (0);
            in = whiteFs ((int) (6.0 * sr), 0.4f, sr);
            for (size_t i = (size_t) (0.5 * sr); i < in.l.size(); ++i) in.l[i] = in.r[i] = 0.0f;
            CrystalEcho::Params p = crParams(); p.pitchCents = 1200.0f; p.recycle = 0.5f; p.mix = 0.5f;
            Stereo out = runCr (p, in, sr);
            REQUIRE (allFinite (out));
            float tail = 0.0f;
            for (size_t i = (size_t) (5.0 * sr); i < out.l.size(); ++i) tail = std::max (tail, std::max (std::fabs (out.l[i]), std::fabs (out.r[i])));
            REQUIRE (tail < 1.0e-6f);
        }
    }
    {
        // CPU: 1 s of stereo at 48 kHz, densest grains, Pitch +2400, Spray 500, Recycle 90 %, random direction, Quantize on
        constexpr double sr = 48000.0;
        Stereo in = pinkFs (3 * 48000, 0.3f);
        CrystalEcho::Params p = crParams(); p.density = 8.0f; p.spliceMs = 30.0f; p.pitchCents = 2400.0f; p.sprayMs = 500.0f; p.recycle = 0.9f;
        p.direction = CrystalEcho::randomDir; p.quantize = true; p.mix = 0.5f; p.spread = 0.5f;
        CrystalEcho e; e.setParams (p); e.prepare (sr, kBlock);
        Stereo head (2 * 48000), body (48000);
        std::copy (in.l.begin(), in.l.begin() + 2 * 48000, head.l.begin()); std::copy (in.r.begin(), in.r.begin() + 2 * 48000, head.r.begin());
        std::copy (in.l.begin() + 2 * 48000, in.l.end(), body.l.begin()); std::copy (in.r.begin() + 2 * 48000, in.r.end(), body.r.begin());
        run (e, head);
        const auto t0 = std::chrono::steady_clock::now();
        run (e, body);
        const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
        std::printf ("Crystal Echo densest setting: %.1f ms per second (target 80, guard 250 / 500 on CI), dropped %d\n", ms, e.droppedGrains());
        INFO ("took " << ms << " ms");
        REQUIRE (ms < (std::getenv ("CI") ? 500.0 : 250.0));
        REQUIRE (e.droppedGrains() == 0);
        REQUIRE (allFinite (body));
        REQUIRE (rms (body.l, 24000, 48000) > 0.01f);
    }
}

// ================================================================ v0.6 Task 18: Space convolution engine
// Test-only allocation counter: counts only while gCountAllocs is set (around the audio calls).
namespace
{
std::atomic<bool> gCountAllocs { false };
std::atomic<long> gAllocs { 0 };
} // namespace

void* operator new (std::size_t n)
{
    if (gCountAllocs.load (std::memory_order_relaxed)) gAllocs.fetch_add (1, std::memory_order_relaxed);
    if (void* p = std::malloc (n != 0 ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }

namespace
{
struct Lcg
{
    std::uint32_t s;
    explicit Lcg (std::uint32_t seed) : s (seed) {}
    std::uint32_t next() { s = s * 1664525u + 1013904223u; return s >> 8; }
    float uni() { return (float) next() / 8388608.0f - 1.0f; }           // -1..1
    int range (int lo, int hi) { return lo + (int) (next() % (std::uint32_t) (hi - lo + 1)); }
};

/** ch channels of noise, length len, scaled so that the IR energy is about 1; tauSec > 0 gives an exponential decay (60 dB over tauSec). */
std::vector<std::vector<float>> noiseIr (int ch, int len, Lcg& r, double sr, double tauSec = 0.0)
{
    std::vector<std::vector<float>> ir ((size_t) ch, std::vector<float> ((size_t) len));
    for (auto& c : ir)
    {
        double e = 0.0;
        for (int i = 0; i < len; ++i)
        {
            const double g = tauSec > 0.0 ? std::exp (-6.907755 * (double) i / (tauSec * sr)) : 1.0;
            c[(size_t) i] = (float) ((double) r.uni() * g);
            e += (double) c[(size_t) i] * c[(size_t) i];
        }
        const float sc = (float) (1.0 / std::sqrt (std::max (e, 1.0e-9)));
        for (auto& v : c) v *= sc;
    }
    return ir;
}

std::unique_ptr<IrKernel> buildKernel (const std::vector<std::vector<float>>& ir, int B)
{
    std::vector<const float*> p;
    for (const auto& c : ir) p.push_back (c.data());
    return IrKernel::build (p.data(), (int) ir.size(), (int) ir[0].size(), B);
}

/** sum_k h[k] x[t - k] in double. */
double directAt (const std::vector<float>& x, const std::vector<float>& h, long t)
{
    const long kmin = std::max (0L, t - (long) x.size() + 1), kmax = std::min ((long) h.size() - 1, t);
    double acc = 0.0;
    for (long k = kmin; k <= kmax; ++k) acc += (double) h[(size_t) k] * (double) x[(size_t) (t - k)];
    return acc;
}

/** Output o of the true-stereo / stereo / mono mapping at time t (channels as IrKernel documents: 4 ch = LL, LR, RL, RR, index = in * 2 + out). */
double directOut (const std::vector<std::vector<float>>& ir, const Stereo& x, int o, long t)
{
    const std::vector<float>* in[2] = { &x.l, &x.r };
    const int ch = (int) ir.size();
    if (ch == 1) return directAt (*in[o], ir[0], t);
    if (ch == 2) return directAt (*in[o], ir[(size_t) o], t);
    return directAt (*in[0], ir[(size_t) (0 * 2 + o)], t) + directAt (*in[1], ir[(size_t) (1 * 2 + o)], t);
}

Space::Params wetOnly()
{
    Space::Params p;
    p.mix = 1.0f;
    return p;
}
} // namespace

TEST_CASE ("Convolver: matches direct convolution within -100 dB")
{
    Lcg rng (20260601);
    double worstEver = 0.0;
    for (double sr : { 44100.0, 48000.0, 96000.0 })
        for (double irSec : { 0.1, 3.0 })
            for (int ch : { 1, 2, 4 })
            {
                INFO ("sr " << sr << " ir " << irSec << " s, " << ch << " ch");
                const int B = Space::partitionFor (sr);
                const int M = (int) (irSec * sr);
                const auto ir = noiseIr (ch, M, rng, sr);
                auto kernel = buildKernel (ir, B);
                REQUIRE (kernel != nullptr);

                const int Lx = (int) sr, total = Lx + M + 3 * B;
                Stereo x (total);
                for (int i = 0; i < Lx; ++i) { x.l[(size_t) i] = 0.5f * rng.uni(); x.r[(size_t) i] = 0.5f * rng.uni(); }
                Stereo y (total);

                PartitionedConvolver c;
                c.prepare (sr, B, 4.0);
                c.setKernel (kernel.get());
                for (int pos = 0; pos < total;)
                {
                    const int n = std::min (rng.range (1, 4096), total - pos);
                    c.process (x.l.data() + pos, x.r.data() + pos, y.l.data() + pos, y.r.data() + pos, n);
                    pos += n;
                }

                // reference at the start, at every partition edge and at random places (direct convolution costs M per sample)
                std::vector<long> at;
                for (long t = 0; t < 2 * B; t += 5) at.push_back (t);
                for (long k = 1; k < 80; ++k) for (long d = -1; d <= 1; ++d) at.push_back (k * B + d);
                for (long q = 0; q < 60; ++q) for (long d = -1; d <= 1; ++d) at.push_back (16L * B + q * 8L * B + d);
                for (int q = 0; q < 700; ++q) at.push_back (rng.range (0, total - B - 1));
                double worst = 0.0, pk = 0.0;
                for (long t : at)
                {
                    if (t < 0 || t >= total - B) continue;
                    const double dl = directOut (ir, x, 0, t), dr = directOut (ir, x, 1, t);
                    worst = std::max ({ worst, std::fabs ((double) y.l[(size_t) (t + B)] - dl), std::fabs ((double) y.r[(size_t) (t + B)] - dr) });
                    pk = std::max ({ pk, std::fabs (dl), std::fabs (dr) });
                }
                REQUIRE (pk > 0.05);
                worstEver = std::max (worstEver, worst / pk);
                INFO ("error " << worst / pk);
                REQUIRE (worst / pk < 1.0e-5);
            }
    std::printf ("Convolver worst error against direct convolution: %.2e of peak (bound 1e-5)\n", worstEver);
}

TEST_CASE ("Convolver: latency is exactly B and Space reports it")
{
    for (double sr : { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 })
    {
        INFO ("sr " << sr);
        const int B = Space::partitionFor (sr);
        const int L = std::max (36, VoiceCore::latencyFor (sr));
        REQUIRE (B <= L);
        REQUIRE (B * 2 > L); // the largest power of two not above L

        // an impulse with later taps in the head and in the tail partitions
        std::vector<float> h ((size_t) (40 * B), 0.0f);
        h[0] = 1.0f; h[(size_t) (3 * B + 7)] = 0.5f; h[(size_t) (20 * B + 1)] = 0.25f; h[(size_t) (35 * B)] = 0.125f;
        auto kernel = buildKernel ({ h, h }, B);
        REQUIRE (kernel != nullptr);
        const int total = 80 * B, t0 = 100;
        Stereo in (total);
        in.l[(size_t) t0] = in.r[(size_t) t0] = 1.0f;

        PartitionedConvolver c;
        c.prepare (sr, B, 2.0);
        REQUIRE (c.latency() == B);
        c.setKernel (kernel.get());
        Stereo out (total);
        for (int pos = 0; pos < total; pos += B)
            c.process (in.l.data() + pos, in.r.data() + pos, out.l.data() + pos, out.r.data() + pos, std::min (B, total - pos));
        for (int i = 0; i < t0 + B; ++i) REQUIRE (std::fabs (out.l[(size_t) i]) < 1.0e-6f); // FFT round-off only (measured about 3e-9)
        REQUIRE (std::fabs (out.l[(size_t) (t0 + B)] - 1.0f) < 1.0e-5f);
        REQUIRE (std::fabs (out.l[(size_t) (t0 + B + 3 * B + 7)] - 0.5f) < 1.0e-5f);
        REQUIRE (std::fabs (out.l[(size_t) (t0 + B + 20 * B + 1)] - 0.25f) < 1.0e-5f);
        REQUIRE (std::fabs (out.r[(size_t) (t0 + B + 35 * B)] - 0.125f) < 1.0e-5f);

        // Space: the same impulse, wet and (delayed) dry both land at t0 + latency
        Space sp;
        Space::Params p = wetOnly(); p.mix = 0.5f;
        sp.setParams (p);
        sp.prepare (sr, kBlock);
        REQUIRE (sp.latency() == B);
        REQUIRE (sp.latency() <= L);
        sp.setKernel (kernel.get());
        Stereo so (total);
        so.l = in.l; so.r = in.r;
        run (sp, so);
        int first = -1;
        for (int i = 0; i < total && first < 0; ++i) if (std::fabs (so.l[(size_t) i]) > 1.0e-4f) first = i;
        REQUIRE (first == t0 + B);
    }
}

TEST_CASE ("Convolver: tail work is spread so no block does more than 1.3x the average")
{
    constexpr double sr = 48000.0;
    const int B = Space::partitionFor (sr);
    Lcg rng (7);
    const auto ir = noiseIr (2, (int) (10.0 * sr), rng, sr, 4.0);
    auto kernel = buildKernel (ir, B);
    REQUIRE (kernel != nullptr);
    PartitionedConvolver c;
    c.prepare (sr, B, 10.0);
    c.setKernel (kernel.get());
    Stereo in = whiteFs (2 * 48000, 0.3f, sr), out (2 * 48000);
    double sum = 0.0, mx = 0.0;
    int blocks = 0;
    for (int pos = 0; pos + B <= (int) in.l.size(); pos += B)
    {
        c.process (in.l.data() + pos, in.r.data() + pos, out.l.data() + pos, out.r.data() + pos, B);
        const double ops = (double) c.opsThisBlock();
        sum += ops; mx = std::max (mx, ops); ++blocks;
    }
    const double avg = sum / blocks;
    std::printf ("Convolver 10 s stereo IR, %d blocks: average %.0f ops, worst block %.0f ops, ratio %.3f (bound 1.3)\n", blocks, avg, mx, mx / avg);
    REQUIRE (avg > 0.0);
    REQUIRE (mx <= 1.3 * avg);
}

TEST_CASE ("Space: kernel swaps cross-fade over 50 ms without a click and never allocate on the audio thread")
{
    constexpr double sr = 48000.0;
    const int B = Space::partitionFor (sr);
    Lcg rng (99);
    const auto irA = noiseIr (2, (int) (0.45 * sr), rng, sr, 0.45), irB = noiseIr (2, (int) (0.6 * sr), rng, sr, 0.6);
    auto kA = buildKernel (irA, B), kB = buildKernel (irB, B);
    REQUIRE (kA != nullptr);
    REQUIRE (kB != nullptr);

    Space sp;
    sp.setParams (wetOnly());
    sp.prepare (sr, kBlock);
    sp.setKernel (kA.get());

    const int total = (int) (3.5 * sr), swapAt = (int) (1.0 * sr);
    Stereo s = sineFs (total, 1000.0f, 0.3f, sr);
    long allocs = 0;
    int fadeFirst = -1, fadeLast = -1;
    const IrKernel* retired = nullptr;
    bool requested = false;
    for (int i = 0; i < total; i += kBlock)
    {
        if (! requested && i >= swapAt) { requested = true; REQUIRE (sp.setKernel (kB.get()) == nullptr); }
        const long before = gAllocs.load();
        gCountAllocs = true;
        sp.process (s.l.data() + i, s.r.data() + i, std::min (kBlock, total - i));
        gCountAllocs = false;
        allocs += gAllocs.load() - before;
        if (sp.fading()) { if (fadeFirst < 0) fadeFirst = i; fadeLast = i; }
        if (const IrKernel* r = sp.takeRetired()) retired = r;
    }
    REQUIRE (allocs == 0);
    REQUIRE (sp.swapCount() == 2); // the first kernel went in at once (nothing had been played); the second one cross-faded
    REQUIRE (retired == kA.get()); // the old kernel is handed back, never freed by the audio thread
    REQUIRE (fadeFirst > swapAt);
    const int fadeBlocks = (fadeLast - fadeFirst) / kBlock + 1, want = (int) std::lround (0.050 * sr / kBlock);
    INFO ("fade lasted " << fadeBlocks << " blocks of " << kBlock);
    REQUIRE (std::abs (fadeBlocks - want) <= 1);

    const size_t a = (size_t) (0.7 * sr), fadeEnd = (size_t) fadeLast + kBlock;
    const auto stepOf = [&] (size_t from, size_t to) { return maxStep (std::vector<float> (s.l.begin() + (long) from, s.l.begin() + (long) to)); };
    const float before = stepOf (a, (size_t) fadeFirst - kBlock), after = stepOf (fadeEnd + kBlock, (size_t) total);
    const float during = stepOf ((size_t) fadeFirst - kBlock, fadeEnd + kBlock);
    INFO ("steady steps " << before << " / " << after << ", during the swap " << during);
    REQUIRE (before > 0.01f);
    REQUIRE (after > 0.01f);
    REQUIRE (during <= 1.15f * std::max (before, after));
    // the two kernels really sound different at 1 kHz, so this was a real swap
    const float ampBefore = level (s.l, 1000.0f, a, (size_t) fadeFirst - kBlock, sr), ampAfter = level (s.l, 1000.0f, fadeEnd + kBlock, (size_t) total, sr);
    REQUIRE (std::fabs (ampBefore - ampAfter) > 0.02f * std::max (ampBefore, ampAfter));
}

TEST_CASE ("Space: 10 s stereo IR under 250 ms per second (target 120); 10 s true stereo target 200")
{
    constexpr double sr = 48000.0;
    const int B = Space::partitionFor (sr);
    for (int ch : { 2, 4 })
    {
        Lcg rng (31 + (std::uint32_t) ch);
        const auto ir = noiseIr (ch, (int) (10.0 * sr), rng, sr, 6.0);
        auto kernel = buildKernel (ir, B);
        REQUIRE (kernel != nullptr);
        Space sp;
        sp.setParams (wetOnly());
        sp.prepare (sr, kBlock);
        sp.setKernel (kernel.get());
        Stereo head = whiteFs (3 * 48000, 0.2f, sr), body = whiteFs (48000, 0.2f, sr);
        run (sp, head); // warm: the kernel is live and the FDLs are full
        const auto t0 = std::chrono::steady_clock::now();
        run (sp, body);
        const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
        std::printf ("Space 10 s %s IR: %.1f ms per second (target %d, guard 250 / 500 on CI)\n", ch == 2 ? "stereo" : "true-stereo", ms, ch == 2 ? 120 : 200);
        REQUIRE (allFinite (body));
        REQUIRE (rms (body.l, 24000, 48000) > 0.001f);
        REQUIRE (ms < (std::getenv ("CI") ? 500.0 : 250.0));
    }
}

TEST_CASE ("Space: exact silence after the tail and finite at extreme settings")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        INFO ("sr " << sr);
        const int B = Space::partitionFor (sr);
        Lcg rng (5);
        const auto ir = noiseIr (2, (int) (0.7 * sr), rng, sr, 0.7);
        auto kernel = buildKernel (ir, B);
        REQUIRE (kernel != nullptr);
        {
            // a loud burst, then nothing: the tail rings, then it is exactly zero
            const int total = (int) (4.0 * sr), burst = (int) (0.1 * sr);
            Stereo s = whiteFs (total, 0.8f, sr);
            std::fill (s.l.begin() + burst, s.l.end(), 0.0f);
            std::fill (s.r.begin() + burst, s.r.end(), 0.0f);
            Space sp;
            Space::Params p = wetOnly(); p.preDelayMs = 40.0f; p.width = 1.6f; p.lowCutHz = 120.0f; p.highCutHz = 9000.0f; p.duck = 0.5f;
            sp.setParams (p);
            sp.prepare (sr, kBlock);
            sp.setKernel (kernel.get());
            run (sp, s);
            REQUIRE (allFinite (s));
            REQUIRE (rms (s.l, (size_t) (0.25 * sr), (size_t) (0.45 * sr)) > 1.0e-3f); // the tail exists
            const size_t end = (size_t) ((0.1 + 0.7 + 0.040) * sr) + (size_t) (2 * B) + 4096;
            float tail = 0.0f;
            for (size_t i = end; i < s.l.size(); ++i) tail = std::max (tail, std::max (std::fabs (s.l[i]), std::fabs (s.r[i])));
            INFO ("tail peak " << tail);
            REQUIRE (tail < 1.0e-6f);
        }
        {
            // extreme settings stay finite, with the freeze switched on and off
            Stereo s = whiteFs ((int) (3.0 * sr), 0.9f, sr);
            Space sp;
            Space::Params p = wetOnly();
            p.inDb = 24.0f; p.outDb = 24.0f; p.preDelayMs = 250.0f; p.width = 2.0f; p.lowCutHz = 1000.0f; p.highCutHz = 1000.0f; p.duck = 1.0f;
            sp.setParams (p);
            sp.prepare (sr, kBlock);
            sp.setKernel (kernel.get());
            run (sp, s, [&] (size_t i) { Space::Params q = p; q.freeze = (i >= (size_t) sr && i < (size_t) (2 * sr)); sp.setParams (q); });
            REQUIRE (allFinite (s));
            REQUIRE (peak (s.l) < 1.0e4f);
            REQUIRE (peak (s.r) < 1.0e4f);
        }
    }
}

// ================================================================ v0.6 Task 19: IR tools (resampling, Schroeder RT60, Size / Decay / Damp)
namespace
{
using irtools::Channels;

Channels expIr (double sr, double rt, double lenSec, std::uint32_t seed, int ch = 1)
{
    Lcg r (seed);
    return noiseIr (ch, (int) (lenSec * sr), r, sr, rt);
}

/** Zero-phase (forward-backward) RBJ band-pass, test-local so the unit under test is not used to measure itself. */
std::vector<float> bandPassZP (const std::vector<float>& x, double sr, double f0, double q)
{
    const double w = kTwoPi * f0 / sr, al = std::sin (w) / (2.0 * q), a0 = 1.0 + al;
    const double b0 = al / a0, b2 = -al / a0, a1 = -2.0 * std::cos (w) / a0, a2 = (1.0 - al) / a0;
    std::vector<double> y (x.size() + (size_t) (0.3 * sr), 0.0);
    for (size_t i = 0; i < x.size(); ++i) y[i] = x[i];
    for (int pass = 0; pass < 2; ++pass)
    {
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (auto& v : y) { const double o = b0 * v + b2 * x2 - a1 * y1 - a2 * y2; x2 = x1; x1 = v; y2 = y1; y1 = o; v = o; }
        std::reverse (y.begin(), y.end());
    }
    std::vector<float> o (y.size());
    for (size_t i = 0; i < y.size(); ++i) o[i] = (float) y[i];
    return o;
}

double bandRt (const Channels& ir, double sr, double f0)
{
    Channels b;
    for (auto& c : ir) b.push_back (bandPassZP (c, sr, f0, 4.0));
    return irtools::schroederRt60 (b, sr);
}

/** Mean |DTFT|^2 / sr^2 over 8 frequencies in [lo, hi], in dB. The DTFT / sr is the same number for any sampling of one band-limited signal. */
double bandDb (const std::vector<float>& x, double sr, double lo, double hi)
{
    double acc = 0.0;
    for (int k = 0; k < 8; ++k)
    {
        const double f = lo + (hi - lo) * (k + 0.5) / 8.0, w = kTwoPi * f / sr;
        const std::complex<double> rot = std::polar (1.0, -w);
        std::complex<double> ph (1.0, 0.0), s (0.0, 0.0);
        for (size_t i = 0; i < x.size(); ++i) { s += (double) x[i] * ph; ph *= rot; }
        acc += std::norm (s) / (sr * sr);
    }
    return 10.0 * std::log10 (acc / 8.0 + 1.0e-30);
}
}

TEST_CASE ("IrTools: a 44.1 kHz IR resampled to 48 kHz keeps its decay within 1 % and its spectrum within 0.5 dB to 18 kHz")
{
    struct Path { double from, to; };
    for (const Path pth : { Path { 44100.0, 48000.0 }, Path { 48000.0, 96000.0 }, Path { 48000.0, 44100.0 } })
    {
        INFO ("from " << pth.from << " to " << pth.to);
        const auto ir = expIr (pth.from, 0.8, 1.6, 77);
        const auto out = irtools::resampleSinc (ir[0], pth.from, pth.to);
        REQUIRE (std::abs ((double) out.size() - (double) ir[0].size() * pth.to / pth.from) <= 2.0);
        const double rtIn = irtools::schroederRt60 (ir, pth.from), rtOut = irtools::schroederRt60 ({ out }, pth.to);
        INFO ("rt in " << rtIn << " out " << rtOut);
        REQUIRE (rtIn > 0.7);
        REQUIRE (std::abs (rtOut / rtIn - 1.0) < 0.01);
        double worst = 0.0;
        for (double c = 1000.0; c <= 17500.0; c += 2000.0)
            worst = std::max (worst, std::abs (bandDb (out, pth.to, c - 500.0, c + 500.0) - bandDb (ir[0], pth.from, c - 500.0, c + 500.0)));
        std::printf ("resample %.0f -> %.0f: RT %.4f -> %.4f s, worst band error %.3f dB\n", pth.from, pth.to, rtIn, rtOut, worst);
        REQUIRE (worst < 0.5);
    }
}

TEST_CASE ("IrTools: Schroeder RT60 of a synthetic exponential IR is right within 3 %")
{
    for (double sr : { 44100.0, 48000.0 })
        for (double rt : { 0.5, 2.0, 6.0 })
        {
            const auto ir = expIr (sr, rt, 2.0 * rt, 5 + (std::uint32_t) rt);
            const double m = irtools::schroederRt60 (ir, sr);
            INFO ("sr " << sr << " rt " << rt << " measured " << m);
            REQUIRE (std::abs (m / rt - 1.0) < 0.03);
        }
}

TEST_CASE ("Space Decay 50 % halves the RT60 within 10 %, 200 % doubles it within 10 %")
{
    const double sr = 48000.0;
    for (double d : { 0.5, 1.0, 2.0 })
    {
        auto ir = expIr (sr, 1.5, 3.75, 21, 2);
        const double before = irtools::schroederRt60 (ir, sr);
        irtools::Shape sh; sh.decay = d;
        irtools::shapeIr (ir, sr, sh);
        const double after = irtools::schroederRt60 (ir, sr);
        std::printf ("Decay %.0f %%: RT60 %.3f -> %.3f s (x%.3f)\n", d * 100.0, before, after, after / before);
        REQUIRE (std::abs (after / (before * d) - 1.0) < (d == 1.0 ? 0.02 : 0.10));
    }
}

TEST_CASE ("Space Size 120 % lengthens the RT60 1.2x within 5 %")
{
    const double sr = 48000.0;
    for (double s : { 0.5, 1.2, 1.5 })
    {
        auto ir = expIr (sr, 1.2, 3.0, 22, 2);
        const double before = irtools::schroederRt60 (ir, sr);
        const size_t n0 = ir[0].size();
        irtools::Shape sh; sh.size = s;
        irtools::shapeIr (ir, sr, sh);
        const double after = irtools::schroederRt60 (ir, sr);
        std::printf ("Size %.0f %%: RT60 %.3f -> %.3f s (x%.3f)\n", s * 100.0, before, after, after / before);
        REQUIRE (std::abs ((double) ir[0].size() / ((double) n0 * s) - 1.0) < 0.001);
        REQUIRE (std::abs (after / (before * s) - 1.0) < 0.05);
    }
}

TEST_CASE ("Space High Damp 50 % halves the 8 kHz RT60 against 1 kHz within 15 %")
{
    const double sr = 48000.0;
    const auto base = expIr (sr, 1.5, 3.75, 23, 4);
    const double ref = bandRt (base, sr, 8000.0) / bandRt (base, sr, 1000.0);
    REQUIRE (std::abs (ref - 1.0) < 0.1); // the test IR decays alike at every frequency
    for (double hi : { 0.5, 1.5 })
    {
        auto ir = base;
        irtools::Shape sh; sh.dampHi = hi;
        irtools::shapeIr (ir, sr, sh);
        const double r8 = bandRt (ir, sr, 8000.0), r1 = bandRt (ir, sr, 1000.0);
        std::printf ("High Damp %.0f %%: RT60 8 kHz %.3f s, 1 kHz %.3f s, ratio change x%.3f\n", hi * 100.0, r8, r1, r8 / r1 / ref);
        REQUIRE (std::abs (r8 / r1 / ref - hi) < 0.15 * hi);
    }
    // Low Damp: the same on the low side (100 Hz against 1 kHz), within 20 %
    for (double lo : { 0.5, 1.5 })
    {
        auto ir = base;
        irtools::Shape sh; sh.dampLo = lo;
        irtools::shapeIr (ir, sr, sh);
        const double r1 = bandRt (ir, sr, 1000.0), rl = bandRt (ir, sr, 100.0), refL = bandRt (base, sr, 100.0) / bandRt (base, sr, 1000.0);
        std::printf ("Low Damp %.0f %%: RT60 100 Hz %.3f s, 1 kHz %.3f s, ratio change x%.3f\n", lo * 100.0, rl, r1, rl / r1 / refL);
        REQUIRE (std::abs (rl / r1 / refL - lo) < 0.20 * lo);
    }
}

TEST_CASE ("IrTools: equal-energy normalisation and shape order")
{
    const double sr = 48000.0;
    Lcg r (3);
    auto a = noiseIr (2, 48000, r, sr, 0.6), b = noiseIr (1, 30000, r, sr, 0.3), c = noiseIr (4, 20000, r, sr, 0.9);
    for (auto& x : b[0]) x *= 7.0f;
    for (auto* ir : { &a, &b, &c })
    {
        irtools::normaliseEnergy (*ir);
        double e = 0.0;
        for (auto& ch : *ir) for (float v : ch) e += (double) v * v;
        e /= ir->size() == 4 ? 2.0 : (double) ir->size() == 1 ? 1.0 : (double) ir->size();
        REQUIRE (e == Approx (irtools::kReferenceEnergy).epsilon (1.0e-3));
    }
    // Start trims the front, Reverse turns the shaped IR round
    auto x = expIr (sr, 1.0, 2.0, 9, 1);
    irtools::Shape sh; sh.startMs = 100.0; sh.reverse = true;
    auto y = x;
    irtools::shapeIr (y, sr, sh);
    REQUIRE (y[0].size() == x[0].size() - 4800);
    REQUIRE (std::fabs (y[0].back()) > std::fabs (y[0].front()));
}

// ---------------------------------------------------------------- Task 20: bundled IRs
namespace
{
bool finiteVec (const std::vector<float>& v) { for (float x : v) if (! std::isfinite (x)) return false; return true; }
}
TEST_CASE ("FdnRoom: Room, Hall and Cathedral decay as named, are deterministic and fall to exact silence")
{
    const double sr = 48000.0;
    for (int i = 5; i < 8; ++i)
    {
        const auto& d = bundledIrDef (i);
        const size_t n = (size_t) std::llround (bundledIrSeconds (i) * sr);
        std::vector<float> l, r, l2, r2;
        FdnRoom::render (d.fdn, sr, n, l, r);
        FdnRoom::render (d.fdn, sr, n, l2, r2);
        INFO (d.name);
        REQUIRE (l.size() == n);
        REQUIRE (r.size() == n);
        REQUIRE (l == l2);                       // deterministic, sample by sample
        REQUIRE (r == r2);
        REQUIRE (finiteVec (l));
        REQUIRE (finiteVec (r));
        const double rt = irtools::schroederRt60 ({ l, r }, sr);
        std::printf ("%s: RT60 %.3f s (named %.2f)\n", d.name, rt, d.rt60);
        REQUIRE (std::abs (rt - d.rt60) < 0.15 * d.rt60);
        float pk = 0.0f;
        for (size_t k = 0; k < n; ++k) pk = std::max ({ pk, std::fabs (l[k]), std::fabs (r[k]) });
        REQUIRE (pk > 0.0f);
        for (size_t k = n - 48; k < n; ++k) REQUIRE (std::fabs (l[k]) / pk < 1.0e-6f);   // silent after the fade
        REQUIRE (l.back() == 0.0f);
        REQUIRE (r.back() == 0.0f);
        // the late tail (after 100 ms) has no flutter: no repeat of itself at lags 5..200 ms
        const size_t from = (size_t) (0.1 * sr), to = std::min (n, from + (size_t) sr);
        const float ac = std::max (autocorrMax (l, from, to, (int) (0.005 * sr), (int) (0.2 * sr)), autocorrMax (r, from, to, (int) (0.005 * sr), (int) (0.2 * sr)));
        std::printf ("%s: late tail autocorrMax %.3f\n", d.name, ac);
        REQUIRE (ac < 0.15f);
        // the two ears are not the same signal
        double diff = 0.0, tot = 0.0;
        for (size_t k = 0; k < n; ++k) { diff += (double) (l[k] - r[k]) * (l[k] - r[k]); tot += (double) l[k] * l[k]; }
        REQUIRE (diff > 0.3 * tot);
    }
}

TEST_CASE ("Bundled IRs: all 8 renders decay as named and are loudness-matched after loading")
{
    const double sr = 48000.0;
    const double peak = std::pow (10.0, kBundledIrPeakDb / 20.0);
    std::vector<double> energies;
    for (int i = 0; i < kBundledIrCount; ++i)
    {
        const auto& d = bundledIrDef (i);
        std::vector<float> l, r, l2, r2;
        renderBundledIr (i, sr, l, r);
        renderBundledIr (i, sr, l2, r2);
        INFO (d.name);
        REQUIRE (l.size() == (size_t) std::llround (bundledIrSeconds (i) * sr));
        REQUIRE (l.size() == r.size());
        REQUIRE (l == l2);
        REQUIRE (r == r2);
        REQUIRE (finiteVec (l));
        float pk = 0.0f;
        for (size_t k = 0; k < l.size(); ++k) pk = std::max ({ pk, std::fabs (l[k]), std::fabs (r[k]) });
        REQUIRE ((double) pk == Approx (peak).epsilon (1.0e-4));
        REQUIRE (l.back() == 0.0f);
        const double rt = irtools::schroederRt60 ({ l, r }, sr);
        std::printf ("bundled %d %-16s RT60 %.3f s (named %.2f, %+.1f %%)\n", i, d.name, rt, d.rt60, 100.0 * (rt / d.rt60 - 1.0));
        REQUIRE (std::abs (rt - d.rt60) < 0.15 * d.rt60);
        irtools::Channels ir { l, r };
        irtools::normaliseEnergy (ir);
        double e = 0.0;
        for (auto& c : ir) for (float v : c) e += (double) v * v;
        energies.push_back (e / 2.0);
        if (d.plate)
        {   // the five plates are our own Plate engine: same output as a direct render (up to a constant gain, before the end fade)
            Plate::Params p;
            p.model = d.plateModel; p.preamp = Plate::clean; p.decaySec = d.plateDecaySec; p.preDelayMs = 0.0f; p.modDepth = 0.0f;
            p.lowHz = 20.0f; p.highHz = 20000.0f; p.width = 1.0f; p.balance = 0.0f; p.mix = 1.0f; p.inDb = 0.0f; p.outDb = 0.0f; p.duck = 0.0f;
            p.freeze = false; p.eq1G = 0.0f; p.eq2G = 0.0f;
            Plate pl; pl.setParams (p); pl.prepare (sr, 512);
            std::vector<float> a (l.size(), 0.0f), b (l.size(), 0.0f);
            a[0] = b[0] = 1.0f;
            for (size_t k = 0; k < a.size(); k += 512) pl.process (a.data() + k, b.data() + k, (int) std::min<size_t> (512, a.size() - k));
            size_t big = 0;
            for (size_t k = 0; k < l.size() / 2; ++k) if (std::fabs (a[k]) > std::fabs (a[big])) big = k;
            const double g = (double) l[big] / (double) a[big];
            for (size_t k = 0; k < l.size() * 8 / 10; k += 7) REQUIRE ((double) l[k] == Approx (g * (double) a[k]).margin (1.0e-6 * peak));
        }
    }
    const double lo = *std::min_element (energies.begin(), energies.end()), hi = *std::max_element (energies.begin(), energies.end());
    REQUIRE (10.0 * std::log10 (hi / lo) < 1.0);
}
