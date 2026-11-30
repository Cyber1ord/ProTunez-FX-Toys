// Shared test signals and measurements (v0.6 Ruling 18). No JUCE needed. Moved unchanged from MorphTests.cpp.
#pragma once
#include "../Source/DSP/Analog.h"
#include "../Source/DSP/Common.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

namespace ptfx::test
{
constexpr int kBlock = 256;
constexpr double kTwoPi = 6.283185307179586;

struct Stereo
{
    std::vector<float> l, r;
    explicit Stereo (int n) : l ((size_t) n, 0.0f), r ((size_t) n, 0.0f) {}
};

/** Processes in 256-sample blocks; `before` (if given) is called with the first sample index of each block. */
inline void run (Effect& fx, Stereo& s, const std::function<void (size_t)>& before = {})
{
    for (size_t i = 0; i < s.l.size(); i += kBlock)
    {
        const int n = (int) std::min ((size_t) kBlock, s.l.size() - i);
        if (before) before (i);
        fx.process (s.l.data() + i, s.r.data() + i, n);
    }
}

inline Stereo sineFs (int n, float hz, float amp, double sr)
{
    Stereo s (n);
    for (int i = 0; i < n; ++i)
        s.l[(size_t) i] = s.r[(size_t) i] = amp * (float) std::sin (kTwoPi * (double) hz * i / sr);
    return s;
}

/** Voice-like tone: harmonics of f0 under two formant humps (700 and 1200 Hz), peak 0.3. */
inline Stereo vowel (int n, float f0, double sr)
{
    std::vector<double> a;
    for (int k = 1; (double) k * f0 < 6000.0; ++k)
    {
        const double hz = (double) k * f0;
        const double e1 = (hz - 700.0) / 150.0, e2 = (hz - 1200.0) / 200.0;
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

inline Stereo whiteFs (int n, float amp, double)
{
    Stereo s (n);
    NoiseSource ns;
    for (int i = 0; i < n; ++i) s.l[(size_t) i] = s.r[(size_t) i] = amp * ns.white();
    return s;
}

inline Stereo squareFs (int n, double)
{
    Stereo s (n);
    for (int i = 0; i < n; ++i) s.l[(size_t) i] = s.r[(size_t) i] = ((i / 50) % 2 == 0) ? 1.0f : -1.0f;
    return s;
}

inline Stereo dcFs (int n, float v)
{
    Stereo s (n);
    std::fill (s.l.begin(), s.l.end(), v);
    std::fill (s.r.begin(), s.r.end(), v);
    return s;
}

inline float zeroCrossHz (const std::vector<float>& v, size_t from, size_t to, double sr)
{
    double first = 0.0, last = 0.0;
    int count = 0;
    for (size_t i = from + 1; i < to; ++i)
        if (v[i - 1] < 0.0f && v[i] >= 0.0f)
        {
            const double t = (double) (i - 1) + (double) (-v[i - 1]) / (double) (v[i] - v[i - 1]);
            if (count == 0) first = t;
            last = t;
            ++count;
        }
    if (count < 3) return 0.0f;
    return (float) ((double) (count - 1) / (last - first) * sr);
}

/** Median over 2048-sample frames (hop 1024) of a YIN-style estimate, lags sr/1000 .. sr/50. */
inline float yinHz (const std::vector<float>& v, size_t from, size_t to, double sr)
{
    constexpr int frame = 2048, hop = 1024;
    const int tmin = std::max (2, (int) (sr / 1000.0)), tmax = std::min ((int) (sr / 50.0), frame / 2);
    const int w = frame - tmax;
    std::vector<float> est;
    std::vector<double> d ((size_t) tmax + 2), cm ((size_t) tmax + 2);
    for (size_t s = from; s + frame <= to; s += hop)
    {
        double run = 0.0;
        cm[0] = 1.0;
        for (int tau = 1; tau <= tmax; ++tau)
        {
            double acc = 0.0;
            for (int j = 0; j < w; ++j)
            {
                const double x = (double) v[s + (size_t) j] - (double) v[s + (size_t) (j + tau)];
                acc += x * x;
            }
            d[(size_t) tau] = acc;
            run += acc;
            cm[(size_t) tau] = run > 0.0 ? acc * tau / run : 1.0;
        }
        for (int tau = tmin; tau < tmax; ++tau)
            if (cm[(size_t) tau] < 0.1)
            {
                while (tau + 1 < tmax && cm[(size_t) tau + 1] < cm[(size_t) tau]) ++tau;
                const double a = cm[(size_t) tau - 1], b = cm[(size_t) tau], c = cm[(size_t) tau + 1];
                const double den = a - 2.0 * b + c;
                const double off = std::fabs (den) > 1e-12 ? 0.5 * (a - c) / den : 0.0;
                est.push_back ((float) (sr / ((double) tau + off)));
                break;
            }
    }
    if (est.empty()) return 0.0f;
    std::sort (est.begin(), est.end());
    return est[est.size() / 2];
}

/** Spectral centre of gravity of the harmonics of f0 below 6 kHz (Hann frames of 4096 samples). */
inline float harmonicCentroid (const std::vector<float>& v, float f0, size_t from, size_t to, double sr)
{
    constexpr int frame = 4096;
    const int nh = (int) (6000.0 / f0);
    std::vector<double> e ((size_t) nh + 1, 0.0);
    int frames = 0;
    for (size_t s = from; s + frame <= to; s += frame)
    {
        ++frames;
        for (int k = 1; k <= nh; ++k)
        {
            double best = 0.0;
            for (double detune : { 0.996, 1.0, 1.004 })
            {
                const double w = kTwoPi * (double) k * f0 * detune / sr;
                double re = 0.0, im = 0.0, cr = 1.0, ci = 0.0;
                const double sr_ = std::cos (w), si_ = std::sin (w);
                for (int n = 0; n < frame; ++n)
                {
                    const double hann = 0.5 - 0.5 * std::cos (kTwoPi * n / frame);
                    const double x = hann * (double) v[s + (size_t) n];
                    re += x * cr;
                    im -= x * ci;
                    const double nr = cr * sr_ - ci * si_;
                    ci = cr * si_ + ci * sr_;
                    cr = nr;
                }
                best = std::max (best, re * re + im * im);
            }
            e[(size_t) k] += best;
        }
    }
    double num = 0.0, den = 0.0;
    for (int k = 1; k <= nh; ++k) { num += (double) k * f0 * e[(size_t) k]; den += e[(size_t) k]; }
    (void) frames;
    return den > 0.0 ? (float) (num / den) : 0.0f;
}

inline float level (const std::vector<float>& v, float f, size_t from, size_t to, double sr)
{
    const double w = kTwoPi * f / sr, c = 2.0 * std::cos (w);
    double s1 = 0, s2 = 0;
    for (size_t i = from; i < to; ++i) { const double s0 = v[i] + c * s1 - s2; s2 = s1; s1 = s0; }
    return (float) (2.0 * std::sqrt (std::max (0.0, s1 * s1 + s2 * s2 - c * s1 * s2)) / (double) (to - from));
}

inline float thd (const std::vector<float>& v, float f, size_t from, double sr)
{
    double h = 0;
    for (int k = 2; k <= 7; ++k) { const float x = level (v, f * (float) k, from, v.size(), sr); h += (double) x * x; }
    return (float) std::sqrt (h) / level (v, f, from, v.size(), sr);
}

inline float rms (const std::vector<float>& v, size_t a, size_t b)
{
    double e = 0;
    for (size_t i = a; i < b; ++i) e += (double) v[i] * v[i];
    return (float) std::sqrt (e / (double) (b - a));
}

inline float peak (const std::vector<float>& v, size_t from = 0)
{
    float p = 0.0f;
    for (size_t i = from; i < v.size(); ++i) p = std::max (p, std::fabs (v[i]));
    return p;
}

inline float maxStep (const std::vector<float>& v)
{
    float m = 0.0f;
    for (size_t i = 1; i < v.size(); ++i) m = std::max (m, std::fabs (v[i] - v[i - 1]));
    return m;
}

inline bool allFinite (const Stereo& s)
{
    for (size_t i = 0; i < s.l.size(); ++i)
        if (! std::isfinite (s.l[i]) || ! std::isfinite (s.r[i])) return false;
    return true;
}

/** Like vowel(), with phase-integrated f0 * 2^(depth * sin (2 pi rate t) / 1200) and an optional slow amplitude swing. */
inline Stereo vibratoVowel (int n, float f0, double depthCents, double rateHz, double sr, double amDepth = 0.0, double amHz = 4.0)
{
    std::vector<double> a;
    for (int k = 1; (double) k * f0 * 1.1 < 6000.0; ++k)
    {
        const double hz = (double) k * f0;
        const double e1 = (hz - 700.0) / 150.0, e2 = (hz - 1200.0) / 200.0;
        a.push_back (std::exp (-e1 * e1) + 0.6 * std::exp (-e2 * e2) + 0.05);
    }
    Stereo s (n);
    double ph = 0.0, pk = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const double t = (double) i / sr;
        double y = 0.0;
        for (size_t k = 0; k < a.size(); ++k) y += a[k] * std::sin ((double) (k + 1) * ph);
        s.l[(size_t) i] = (float) y;
        pk = std::max (pk, std::fabs (y));
        ph += kTwoPi * (double) f0 * std::pow (2.0, depthCents * std::sin (kTwoPi * rateHz * t) / 1200.0) / sr;
    }
    const double g = 0.3 / pk;
    for (int i = 0; i < n; ++i)
    {
        const double am = 1.0 - amDepth * (0.5 - 0.5 * std::cos (kTwoPi * amHz * (double) i / sr));
        s.l[(size_t) i] = (float) (s.l[(size_t) i] * g * am);
        s.r[(size_t) i] = s.l[(size_t) i];
    }
    return s;
}

/** The lag in [lagLo, lagHi] maximising the normalised sum of a[i] * b[i - lag] over i in [from, to). */
inline int xcorrLag (const std::vector<float>& a, const std::vector<float>& b, int lagLo, int lagHi, size_t from, size_t to)
{
    int best = lagLo;
    double bestV = -1.0e30;
    for (int lag = lagLo; lag <= lagHi; ++lag)
    {
        double ab = 0.0, aa = 0.0, bb = 0.0;
        for (size_t i = from; i < to; ++i)
        {
            const double x = a[i], y = b[i - (size_t) lag];
            ab += x * y; aa += x * x; bb += y * y;
        }
        const double v = ab / std::sqrt (aa * bb + 1.0e-30);
        if (v > bestV) { bestV = v; best = lag; }
    }
    return best;
}

/** sqrt of the 50 Hz low-passed square of v. */
inline std::vector<float> rmsEnvelope (const std::vector<float>& v, double sr)
{
    Biquad lp1, lp2;
    lp1.set (Biquad::Type::lowPass, 50.0f, 0.707f, 0.0f, sr);
    lp2.set (Biquad::Type::lowPass, 50.0f, 0.707f, 0.0f, sr);
    std::vector<float> e (v.size());
    for (size_t i = 0; i < v.size(); ++i) e[i] = std::sqrt (std::max (0.0f, lp2.process (lp1.process (v[i] * v[i]))));
    return e;
}


/** Equal-amplitude cosine harmonics of f0 up to 0.45 sr, peak 0.3: a flat-spectrum pulse train. */
inline Stereo pulseTrain (int n, float f0, double sr)
{
    const int nh = (int) (0.45 * sr / f0);
    Stereo s (n);
    double pk = 0.0;
    for (int i = 0; i < n; ++i)
    {
        double y = 0.0;
        const double w = kTwoPi * (double) f0 / sr;
        for (int k = 1; k <= nh; ++k) y += std::cos ((double) k * w * i);
        s.l[(size_t) i] = (float) y;
        pk = std::max (pk, std::fabs (y));
    }
    const float g = (float) (0.3 / pk);
    for (int i = 0; i < n; ++i) s.l[(size_t) i] *= g, s.r[(size_t) i] = s.l[(size_t) i];
    return s;
}

/** Max |normalised autocorrelation| of v[from, to) over lags lagLo..lagHi. */
inline float autocorrMax (const std::vector<float>& v, size_t from, size_t to, int lagLo, int lagHi)
{
    double e = 0.0;
    for (size_t i = from; i < to; ++i) e += (double) v[i] * v[i];
    float best = 0.0f;
    for (int lag = lagLo; lag <= lagHi; ++lag)
    {
        double a = 0.0;
        for (size_t i = from; i + (size_t) lag < to; ++i) a += (double) v[i] * v[i + (size_t) lag];
        best = std::max (best, (float) std::fabs (a / (e + 1.0e-30)));
    }
    return best;
}

/** Formant position of a harmonic signal: amplitudes A_k at k f0 (Goertzel, Hann frames of 4096, tiny detune search),
    smoothed S(f) = sum A_k^2 exp (-((f - k f0) / 120)^2) on a 1 Hz grid 300..1600 Hz, returns the argmax. */
inline float envelopePeakHz (const std::vector<float>& v, float f0, size_t from, size_t to, double sr)
{
    constexpr int frame = 4096;
    const int nh = (int) (2400.0 / f0);
    std::vector<double> e ((size_t) nh + 1, 0.0);
    for (size_t s = from; s + frame <= to; s += frame)
        for (int k = 1; k <= nh; ++k)
        {
            double best = 0.0;
            for (double detune : { 0.994, 0.997, 1.0, 1.003, 1.006 })
            {
                const double w = kTwoPi * (double) k * f0 * detune / sr;
                double re = 0.0, im = 0.0, cr = 1.0, ci = 0.0;
                const double c_ = std::cos (w), s_ = std::sin (w);
                for (int n = 0; n < frame; ++n)
                {
                    const double x = (0.5 - 0.5 * std::cos (kTwoPi * n / frame)) * (double) v[s + (size_t) n];
                    re += x * cr;
                    im -= x * ci;
                    const double nr = cr * c_ - ci * s_;
                    ci = cr * s_ + ci * c_;
                    cr = nr;
                }
                best = std::max (best, re * re + im * im);
            }
            e[(size_t) k] += best;
        }
    double bestS = -1.0, bestF = 300.0;
    for (int f = 300; f <= 1600; ++f)
    {
        double sum = 0.0;
        for (int k = 1; k <= nh; ++k)
        {
            const double d = ((double) f - (double) k * f0) / 120.0;
            sum += e[(size_t) k] * std::exp (-d * d);
        }
        if (sum > bestS) { bestS = sum; bestF = f; }
    }
    return (float) bestF;
}


/** Deterministic 2 s speech-like signal (peak <= 0.5) with its analytic f0 and segment bounds (Task B). */
struct Speech
{
    Stereo s;
    struct Seg { double t0, t1; };
    std::vector<Seg> vowels;
    double plosiveAt = 0.72;
    static double f0In (double t)
    {
        const double vib = std::pow (2.0, 50.0 * std::sin (kTwoPi * 5.0 * t) / 1200.0);
        if (t >= 0.0 && t < 0.6) return (120.0 + 40.0 * t / 0.6) * vib;
        if (t >= 0.74 && t < 1.4) return 150.0;
        if (t >= 1.5 && t < 2.0) return 200.0 * vib;
        return 0.0;
    }
    explicit Speech (double sr) : s ((int) (2.0 * sr))
    {
        vowels = { { 0.0, 0.6 }, { 0.74, 1.4 }, { 1.5, 2.0 } };
        const int n = (int) s.l.size();
        const double join = 0.010;
        auto edge = [&] (double t, double a, double b)
        {
            const double x = std::min (t - a, b - t);
            return x >= join ? 1.0 : (x <= 0.0 ? 0.0 : 0.5 - 0.5 * std::cos (kTwoPi / 2.0 * x / join));
        };
        std::vector<double> y ((size_t) n, 0.0);
        double ph = 0.0, pk = 0.0;
        for (int i = 0; i < n; ++i)
        {
            const double t = i / sr, f0 = f0In (t);
            if (f0 <= 0.0) continue;
            double v = 0.0;
            for (int k = 1; (double) k * f0 * 1.1 < 6000.0; ++k)
            {
                const double hz = (double) k * f0, e1 = (hz - 700.0) / 150.0, e2 = (hz - 1200.0) / 200.0;
                v += (std::exp (-e1 * e1) + 0.6 * std::exp (-e2 * e2) + 0.05) * std::sin ((double) k * ph);
            }
            y[(size_t) i] = v;
            pk = std::max (pk, std::fabs (v));
            ph += kTwoPi * f0 / sr;
        }
        const double g = 0.3 / pk;
        for (const auto& sg : vowels)
            for (int i = (int) (sg.t0 * sr); i < (int) (sg.t1 * sr); ++i) y[(size_t) i] *= g * edge (i / sr, sg.t0, sg.t1);
        NoiseSource ns;
        Biquad hp1, hp2;
        hp1.set (Biquad::Type::highPass, 4000.0f, 0.707f, 0.0f, sr);
        hp2.set (Biquad::Type::highPass, 4000.0f, 0.707f, 0.0f, sr);
        for (int i = 0; i < n; ++i)
        {
            const double t = i / sr;
            const float w = ns.white();
            const float fr = hp2.process (hp1.process (w)); // runs on every sample so its state is continuous
            if (t >= 0.6 && t < 0.7) y[(size_t) i] += 0.1 * fr * edge (t, 0.6, 0.7);
            if (t >= 0.72 && t < 0.723) y[(size_t) i] += 0.5 * w * std::exp (-(t - 0.72) / 0.001);
            if (t >= 1.4 && t < 1.5) y[(size_t) i] += 0.05 * w * edge (t, 1.4, 1.5);
        }
        for (int i = 0; i < n; ++i) s.l[(size_t) i] = s.r[(size_t) i] = (float) y[(size_t) i];
    }
};

/** YIN frames: integration window `win`, lags up to sr / 70, hop 256. centre = middle of the whole (window + lag) span. */
struct YinFrame { double centre, halfSpan, hz; };
inline std::vector<YinFrame> yinTrack (const std::vector<float>& v, double sr, size_t from, size_t to, int win = 1024, int hop = 256)
{
    const int tmax = (int) (sr / 70.0), tmin = std::max (2, (int) (sr / 1000.0));
    std::vector<YinFrame> out;
    std::vector<double> cm ((size_t) tmax + 2);
    for (size_t s = from; s + (size_t) (win + tmax) + 1 <= to; s += (size_t) hop)
    {
        double run = 0.0;
        for (int tau = 1; tau <= tmax; ++tau)
        {
            double acc = 0.0;
            for (int j = 0; j < win; ++j)
            {
                const double x = (double) v[s + (size_t) j] - (double) v[s + (size_t) (j + tau)];
                acc += x * x;
            }
            run += acc;
            cm[(size_t) tau] = run > 0.0 ? acc * tau / run : 1.0;
        }
        for (int tau = tmin; tau < tmax; ++tau)
            if (cm[(size_t) tau] < 0.1)
            {
                while (tau + 1 < tmax && cm[(size_t) tau + 1] < cm[(size_t) tau]) ++tau;
                const double a = cm[(size_t) tau - 1], b = cm[(size_t) tau], c = cm[(size_t) tau + 1];
                const double den = a - 2.0 * b + c, off = std::fabs (den) > 1e-12 ? 0.5 * (a - c) / den : 0.0;
                const double lag = (double) tau + off;
                out.push_back ({ (double) s + 0.5 * ((double) win + lag), 0.5 * ((double) win + (double) tmax), sr / lag });
                break;
            }
    }
    return out;
}

/** max |v[i] - v[i-1]| over i in [from, to) skipping steps that touch [exLo, exHi). */
inline float maxStepExcl (const std::vector<float>& v, size_t from, size_t to, size_t exLo, size_t exHi)
{
    float m = 0.0f;
    for (size_t i = std::max<size_t> (1, from); i < to && i < v.size(); ++i)
    {
        if (i >= exLo && i - 1 < exHi) continue;
        m = std::max (m, std::fabs (v[i] - v[i - 1]));
    }
    return m;
}


struct Peak { float hz, mag; };

/** Local maxima of a Hann-windowed DFT magnitude of v[from, to), scanned in 0.25 Hz steps over [loHz, hiHz], strongest first. */
inline std::vector<Peak> spectralPeaks (const std::vector<float>& v, size_t from, size_t to, double sr, float loHz, float hiHz)
{
    const size_t n = to - from;
    std::vector<float> w (n);
    for (size_t i = 0; i < n; ++i) w[i] = v[from + i] * (float) (0.5 - 0.5 * std::cos (kTwoPi * (double) i / (double) n));
    std::vector<double> mag;
    for (double hz = loHz; hz <= hiHz + 1.0e-9; hz += 0.25)
    {
        const double ph = kTwoPi * hz / sr, c = std::cos (ph), s = std::sin (ph);
        double re = 0.0, im = 0.0, cr = 1.0, ci = 0.0;
        for (size_t i = 0; i < n; ++i)
        {
            re += (double) w[i] * cr;
            im -= (double) w[i] * ci;
            const double nr = cr * c - ci * s;
            ci = cr * s + ci * c;
            cr = nr;
        }
        mag.push_back (std::sqrt (re * re + im * im));
    }
    std::vector<Peak> pk;
    for (size_t k = 1; k + 1 < mag.size(); ++k)
        if (mag[k] > mag[k - 1] && mag[k] >= mag[k + 1]) pk.push_back ({ (float) (loHz + 0.25 * (double) k), (float) mag[k] });
    std::sort (pk.begin(), pk.end(), [] (const Peak& a, const Peak& b) { return a.mag > b.mag; });
    return pk;
}
} // namespace ptfx::test
