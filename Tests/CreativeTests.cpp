// Tests for the creative effects (v0.6 Tasks 11-18): Echo engines first. No JUCE needed.
#include "../Source/DSP/Echo.h"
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
        REQUIRE (ss == Approx (golden::kEchoRuns[k].sumSq).epsilon (1.0e-5));
        for (int j = 0; j < 8; ++j) REQUIRE ((double) s.l[(size_t) (9000 + j * 7919)] == Approx (golden::kEchoRuns[k].samples[j]).margin (1.0e-4));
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
