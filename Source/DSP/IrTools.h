// ProTunez FX Toys — impulse-response tools for Space (v0.6 Task 19). Pure C++ (no JUCE).
// Methods (all published): band-limited resampling with a Kaiser-windowed sinc (Smith, "Digital Audio Resampling Home Page", 2002; Kaiser 1974);
// reverberation time by Schroeder backward integration of the squared IR (Schroeder 1965, ISO 3382 -5 to -35 dB fit);
// Decay by multiplying the IR with a correcting exponential (the IR's own decay rate is replaced by the wanted one);
// three-band damping by zero-phase crossovers (forward-backward 2nd-order Butterworth = 4th-order Linkwitz-Riley magnitude, exactly complementary).
// Everything here runs on the loader thread, never on the audio thread.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace ptfx::irtools
{
using Channels = std::vector<std::vector<float>>;

/** Mean energy per output channel an IR is normalised to (Ruling 17: equal-energy, so switching IRs keeps the loudness). */
constexpr double kReferenceEnergy = 1.0;
/** The crossovers of the three-band damping. */
constexpr double kCrossLowHz = 250.0, kCrossHighHz = 4000.0;
/** A decay correction never boosts the IR by more than this (60 dB): a long file with a noise floor must not blow up. */
constexpr double kMaxBoost = 1000.0;
constexpr double kEndFadeSeconds = 0.005;

struct Shape
{
    double startMs = 0.0;      // trim from the front
    bool reverse = false;
    double size = 1.0;         // time scale of the IR (0.5 .. 1.5)
    double decay = 1.0;        // RT60 ratio (0.25 .. 2)
    double dampLo = 1.0;       // RT60 ratio of the band below 250 Hz (0.5 .. 2)
    double dampHi = 1.0;       // RT60 ratio of the band above 4 kHz (0.25 .. 2)
};

namespace detail
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kZeros = 32;       // zero crossings each side
constexpr int kPerZero = 2048;   // table points per zero crossing
constexpr double kBeta = 8.0;

inline double besselI0 (double x)
{
    double s = 1.0, t = 1.0;
    for (int k = 1; k < 60; ++k) { t *= (x / (2.0 * k)) * (x / (2.0 * k)); s += t; if (t < 1.0e-18 * s) break; }
    return s;
}

/** Table of sinc (u) * Kaiser (u / 32) for u in [0, 32]. */
inline const std::vector<double>& kernelTable()
{
    static const std::vector<double> t = []
    {
        std::vector<double> v ((size_t) kZeros * kPerZero + 2, 0.0);
        const double i0b = besselI0 (kBeta);
        for (size_t i = 0; i + 1 < v.size(); ++i)
        {
            const double u = (double) i / kPerZero, x = u / kZeros;
            if (x >= 1.0) { v[i] = 0.0; continue; }
            const double sinc = u < 1.0e-12 ? 1.0 : std::sin (kPi * u) / (kPi * u);
            v[i] = sinc * besselI0 (kBeta * std::sqrt (1.0 - x * x)) / i0b;
        }
        return v;
    }();
    return t;
}

inline double kernelAt (const std::vector<double>& t, double u)
{
    u = std::fabs (u) * kPerZero;
    const size_t i = (size_t) u;
    if (i + 1 >= t.size()) return 0.0;
    const double f = u - (double) i;
    return t[i] + f * (t[i + 1] - t[i]);
}

struct Biq { double b0, b1, b2, a1, a2; };

inline Biq lowpass (double sr, double hz)
{
    const double w = 2.0 * kPi * hz / sr, c = std::cos (w), al = std::sin (w) / (2.0 * 0.70710678118654752);
    const double a0 = 1.0 + al;
    return { (1.0 - c) * 0.5 / a0, (1.0 - c) / a0, (1.0 - c) * 0.5 / a0, -2.0 * c / a0, (1.0 - al) / a0 };
}

inline void runBiquad (const Biq& q, std::vector<double>& y)
{
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    for (auto& v : y)
    {
        const double o = q.b0 * v + q.b1 * x1 + q.b2 * x2 - q.a1 * y1 - q.a2 * y2;
        x2 = x1; x1 = v; y2 = y1; y1 = o; v = o;
    }
}

/** Zero-phase low-pass: forward then backward through a 2nd-order Butterworth (magnitude 1 / (1 + (f / fc)^4)). The tail is padded so it can ring out. */
inline std::vector<float> zeroPhaseLowpass (const std::vector<float>& x, double sr, double hz)
{
    const auto q = lowpass (sr, hz);
    const size_t pad = (size_t) std::ceil (std::max (0.05, 12.0 / hz) * sr);
    std::vector<double> y (x.size() + pad, 0.0);
    for (size_t i = 0; i < x.size(); ++i) y[i] = (double) x[i];
    runBiquad (q, y);
    std::reverse (y.begin(), y.end());
    runBiquad (q, y);
    std::reverse (y.begin(), y.end());
    std::vector<float> o (x.size());
    for (size_t i = 0; i < x.size(); ++i) o[i] = (float) y[i];
    return o;
}
}

/** Band-limited resampling by `ratio` (output length / input length, any ratio > 0). Up-sampling keeps the whole band, down-sampling low-passes at the new
    Nyquist (the kernel is stretched by 1 / ratio). Kaiser beta 8, 32 zero crossings each side. */
inline std::vector<float> resampleRatio (const std::vector<float>& in, double ratio)
{
    if (in.empty() || ! (ratio > 0.0)) return {};
    if (std::fabs (ratio - 1.0) < 1.0e-12) return in;
    const auto& tab = detail::kernelTable();
    const size_t nOut = std::max<size_t> (1, (size_t) std::llround ((double) in.size() * ratio));
    const double s = std::min (1.0, ratio), reach = (double) detail::kZeros / s;
    std::vector<float> out (nOut);
    const long n = (long) in.size();
    for (size_t j = 0; j < nOut; ++j)
    {
        const double t = (double) j / ratio;
        const long lo = std::max (0L, (long) std::ceil (t - reach)), hi = std::min (n - 1, (long) std::floor (t + reach));
        double acc = 0.0;
        for (long i = lo; i <= hi; ++i) acc += (double) in[(size_t) i] * detail::kernelAt (tab, s * (t - (double) i));
        out[j] = (float) (acc * s);
    }
    return out;
}

inline std::vector<float> resampleSinc (const std::vector<float>& in, double srIn, double srOut)
{
    return (srIn > 0.0 && srOut > 0.0) ? resampleRatio (in, srOut / srIn) : std::vector<float>();
}

/** Reverberation time (seconds for 60 dB) from the Schroeder decay curve of the total energy of all channels, fitted between -5 and -35 dB.
    0 = not measurable (silent, or the curve never gets that low). */
inline double schroederRt60 (const Channels& ir, double sr)
{
    size_t n = 0;
    for (auto& c : ir) n = std::max (n, c.size());
    if (n < 16 || sr <= 0.0) return 0.0;
    std::vector<double> edc (n, 0.0);
    for (auto& c : ir) for (size_t i = 0; i < c.size(); ++i) edc[i] += (double) c[i] * (double) c[i];
    for (size_t i = n - 1; i-- > 0;) edc[i] += edc[i + 1];
    if (edc[0] <= 1.0e-30) return 0.0;
    long k5 = -1, k35 = -1;
    const double l5 = std::pow (10.0, -0.5), l35 = std::pow (10.0, -3.5);
    for (size_t i = 0; i < n; ++i)
    {
        const double r = edc[i] / edc[0];
        if (k5 < 0 && r <= l5) k5 = (long) i;
        if (r <= l35) { k35 = (long) i; break; }
    }
    if (k5 < 0 || k35 <= k5 + 4) return 0.0;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    const double m = (double) (k35 - k5 + 1);
    for (long i = k5; i <= k35; ++i)
    {
        const double x = (double) i / sr, y = 10.0 * std::log10 (edc[(size_t) i] / edc[0]);
        sx += x; sy += y; sxx += x * x; sxy += x * y;
    }
    const double den = m * sxx - sx * sx;
    if (den <= 0.0) return 0.0;
    const double slope = (m * sxy - sx * sy) / den; // dB per second, negative
    return slope < -1.0e-6 ? -60.0 / slope : 0.0;
}

/** Multiplies every channel by exp (-t (6.9078 / (RT * ratio) - 6.9078 / RT)) so the RT60 (measured here) becomes RT * ratio. Boost is limited to 60 dB. */
inline void reshapeDecay (Channels& ir, double sr, double ratio)
{
    if (std::fabs (ratio - 1.0) < 1.0e-6 || ratio <= 0.0) return;
    const double rt = schroederRt60 (ir, sr);
    if (rt <= 0.0) return;
    const double k = 6.907755278982137 * (1.0 / (rt * ratio) - 1.0 / rt); // 1/s
    const double maxExp = std::log (kMaxBoost);
    for (auto& c : ir)
        for (size_t i = 0; i < c.size(); ++i)
            c[i] = (float) ((double) c[i] * std::exp (std::min (maxExp, -k * (double) i / sr)));
}

/** Low band (< 250 Hz) and high band (> 4 kHz) get their own RT60 ratio; the middle band keeps its decay. The bands sum back to the IR exactly. */
inline void threeBandDamp (Channels& ir, double sr, double lowRatio, double highRatio)
{
    const bool lo = std::fabs (lowRatio - 1.0) > 1.0e-6, hi = std::fabs (highRatio - 1.0) > 1.0e-6;
    if ((! lo && ! hi) || ir.empty()) return;
    const size_t nc = ir.size();
    Channels low (nc), lp4 (nc), mid (nc), high (nc);
    for (size_t c = 0; c < nc; ++c)
    {
        low[c] = detail::zeroPhaseLowpass (ir[c], sr, kCrossLowHz);
        lp4[c] = detail::zeroPhaseLowpass (ir[c], sr, kCrossHighHz);
        mid[c].resize (ir[c].size()); high[c].resize (ir[c].size());
        for (size_t i = 0; i < ir[c].size(); ++i) { mid[c][i] = lp4[c][i] - low[c][i]; high[c][i] = ir[c][i] - lp4[c][i]; }
    }
    if (lo) reshapeDecay (low, sr, lowRatio);
    if (hi) reshapeDecay (high, sr, highRatio);
    for (size_t c = 0; c < nc; ++c)
        for (size_t i = 0; i < ir[c].size(); ++i) ir[c][i] = low[c][i] + mid[c][i] + high[c][i];
}

/** Size: the IR is played `factor` times slower (longer and darker, like scaled room modes). */
inline void stretch (Channels& ir, double factor)
{
    if (std::fabs (factor - 1.0) < 1.0e-9 || factor <= 0.0) return;
    for (auto& c : ir) c = resampleRatio (c, factor);
}

/** Scales the IR so the mean energy per output channel (mono: the one channel; stereo and 4 ch: total / 2) is `target`. */
inline void normaliseEnergy (Channels& ir, double target = kReferenceEnergy)
{
    double e = 0.0;
    for (auto& c : ir) for (float v : c) e += (double) v * (double) v;
    e /= ir.size() == 1 ? 1.0 : 2.0;
    if (e < 1.0e-20) return;
    const float g = (float) std::sqrt (target / e);
    for (auto& c : ir) for (auto& v : c) v *= g;
}

/** Space's shaping chain: trim Start, Size, Decay, damping, a short fade at the end, Reverse, equal-energy normalisation.
    (Reverse comes after the decay steps: a reversed IR grows, so its decay cannot be measured.) */
inline void shapeIr (Channels& ir, double sr, const Shape& sh)
{
    if (ir.empty() || ir[0].empty()) return;
    if (sh.startMs > 0.0)
    {
        const size_t cut = std::min (ir[0].size() - 1, (size_t) std::llround (sh.startMs * 0.001 * sr));
        for (auto& c : ir) c.erase (c.begin(), c.begin() + (long) cut);
    }
    stretch (ir, sh.size);
    reshapeDecay (ir, sr, sh.decay);
    threeBandDamp (ir, sr, sh.dampLo, sh.dampHi);
    const size_t n = ir[0].size(), fade = std::min (n / 4, (size_t) std::llround (kEndFadeSeconds * sr));
    for (auto& c : ir)
        for (size_t i = 0; i < fade; ++i)
            c[n - 1 - i] *= (float) (0.5 - 0.5 * std::cos (detail::kPi * ((double) i + 0.5) / (double) fade));
    if (sh.reverse) for (auto& c : ir) std::reverse (c.begin(), c.end());
    normaliseEnergy (ir);
}
}
