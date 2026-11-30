// ProTunez FX Toys — spectral envelope and formant filter for Voice Morph. Pure C++ (no JUCE).
//
// SpectralEnvelope estimates the "true envelope" of a windowed frame by iterated cepstral smoothing
// (Imai & Abe 1979; Roebel & Rodet 2005): A = log|X|; repeat { C = smooth (A); A = max (log|X|, C) }.
// FormantFilter turns the envelope ratio E (f / alpha) / E (f) into a short linear-phase FIR and applies it.
// Everything is allocated in prepare(); analyse(), design() and process() never allocate.
#pragma once

#include "Common.h"
#include "Fft.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace ptfx
{
class SpectralEnvelope
{
public:
    static constexpr int kIterations = 8; // Ruling A1: 4 left up to 9 dB at a harmonic (f0 250)
    static constexpr float kFloor = 1.0e-12f; // floor of |X|^2

    void prepare (int fftSize, double sampleRate)
    {
        fft.prepare (fftSize);
        n = fft.size();
        sr = sampleRate;
        re.assign ((size_t) n, 0.0f);
        im.assign ((size_t) n, 0.0f);
        a0.assign ((size_t) n / 2 + 1, 0.0f);
        env.assign ((size_t) n / 2 + 1, 0.0f);
        win.assign ((size_t) n, 0.0f);
        for (int i = 0; i < n; ++i) win[(size_t) i] = 0.5f - 0.5f * std::cos (2.0f * kPi * (float) i / (float) n);
    }

    /** frame = fftSize samples (Hann is applied here). periodSamples = 0 means unvoiced. */
    void analyse (const float* frame, float periodSamples)
    {
        const int half = n / 2;
        for (int i = 0; i < n; ++i) re[(size_t) i] = frame[i] * win[(size_t) i], im[(size_t) i] = 0.0f;
        fft.forward (re.data(), im.data());
        for (int k = 0; k <= half; ++k)
            a0[(size_t) k] = 0.5f * std::log (std::max (re[(size_t) k] * re[(size_t) k] + im[(size_t) k] * im[(size_t) k], kFloor));

        // lifter cutoff in samples of quefrency: 0.8 P (Ruling A1; 0.5 P cannot follow harmonics on a steep formant skirt)
        const int qc = periodSamples > 0.0f ? clampv ((int) (0.8f * periodSamples), 16, n / 4) : n / 16;
        const int taper = std::max (1, qc / 4);

        for (int k = 0; k <= half; ++k) env[(size_t) k] = a0[(size_t) k];
        for (int it = 0; it < kIterations; ++it)
        {
            // A (current estimate, even) -> cepstrum
            for (int k = 0; k <= half; ++k) re[(size_t) k] = env[(size_t) k], im[(size_t) k] = 0.0f;
            for (int k = half + 1; k < n; ++k) re[(size_t) k] = env[(size_t) (n - k)], im[(size_t) k] = 0.0f;
            fft.inverse (re.data(), im.data());
            // lifter: keep quefrencies 0..qc with a short half-Hann fall-off, zero the rest
            for (int q = 0; q <= half; ++q)
            {
                float w = 0.0f;
                if (q <= qc - taper) w = 1.0f;
                else if (q < qc) w = 0.5f * (1.0f + std::cos (kPi * (float) (q - (qc - taper) + 1) / (float) (taper + 1)));
                re[(size_t) q] *= w;
                if (q > 0 && q < n) re[(size_t) (n - q)] = re[(size_t) q];
                im[(size_t) q] = 0.0f;
                if (q > 0) im[(size_t) (n - q)] = 0.0f;
            }
            fft.forward (re.data(), im.data());
            // next estimate max (A0, C); after the last iteration the envelope is C itself
            const bool last = it == kIterations - 1;
            for (int k = 0; k <= half; ++k) env[(size_t) k] = last ? re[(size_t) k] : std::max (a0[(size_t) k], re[(size_t) k]);
        }
    }

    /** Natural log magnitude of the envelope at a (fractional) bin, linear interpolation, clamped to 0..N/2. */
    float logMagAtBin (float bin) const
    {
        bin = clampv (bin, 0.0f, (float) (n / 2));
        const int i = std::min ((int) bin, n / 2 - 1);
        const float f = bin - (float) i;
        return env[(size_t) i] + (env[(size_t) i + 1] - env[(size_t) i]) * f;
    }

    /** Frequency of the envelope maximum between loHz and hiHz (parabolic interpolation). */
    float peakHz (float loHz, float hiHz) const
    {
        const float binHz = (float) sr / (float) n;
        const int lo = clampv ((int) std::ceil (loHz / binHz), 1, n / 2 - 1), hi = clampv ((int) std::floor (hiHz / binHz), lo, n / 2 - 1);
        int best = lo;
        for (int k = lo; k <= hi; ++k)
            if (env[(size_t) k] > env[(size_t) best]) best = k;
        float off = 0.0f;
        if (best > 0 && best < n / 2)
        {
            const float a = env[(size_t) best - 1], b = env[(size_t) best], c = env[(size_t) best + 1], den = a - 2.0f * b + c;
            if (std::fabs (den) > 1.0e-12f) off = clampv (0.5f * (a - c) / den, -1.0f, 1.0f);
        }
        return ((float) best + off) * binHz;
    }

    int fftSize() const { return n; }

private:
    Fft fft;
    int n = 0;
    double sr = 48000.0;
    std::vector<float> re, im, a0, env, win;
};

/** Linear-phase FIR (2M+1 taps, delay M = fftSize / 8) whose response is E (f / alpha) / E (f) (gain clamped +-24 dB).
    Coefficient sets are interpolated linearly in kSteps steps; call tick() once per sample, then process() per channel. */
class FormantFilter
{
public:
    static constexpr int kSteps = 8;
    static constexpr float kMaxLogGain = 2.763f; // 24 dB in nepers
    static constexpr float kFloorNepers = 6.9078f; // 60 dB: nothing is weighted or boosted below this re the envelope peak
    static constexpr float kWeightPower = 3.0f;     // weight E^3 (not E^2): puts a little more of the fit on the formant peaks
    static constexpr float kAirWeight = 0.1f;      // Throat: weight floor above the air-band taper, so the fit holds the air band at unity gain
    static constexpr double kRegularise = 1.0e-4;   // white-noise correction of the normal equations

    void prepare (double sampleRate, int fftSize)
    {
        sr = sampleRate;
        fft.prepare (fftSize);
        n = fft.size();
        M = n / 8;
        taps = 2 * M + 1;
        stepLen = std::max (1, n / 32);
        re.assign ((size_t) n, 0.0f);
        im.assign ((size_t) n, 0.0f);
        re2.assign ((size_t) n, 0.0f);
        im2.assign ((size_t) n, 0.0f);
        for (auto* v : { &rr, &bb, &xx, &ly, &lz, &lv }) v->assign ((size_t) taps + 1, 0.0);
        from.assign ((size_t) taps, 0.0f);
        to.assign ((size_t) taps, 0.0f);
        cur.assign ((size_t) taps, 0.0f);
        for (auto& b : buf) b.assign ((size_t) taps * 2, 0.0f);
        reset();
    }

    void reset()
    {
        for (auto& b : buf) std::fill (b.begin(), b.end(), 0.0f);
        wp[0] = wp[1] = 0;
        curDelta = true;
        setDelta (from);
        setDelta (to);
        setDelta (cur);
        fromDelta = toDelta = true;
        step = kSteps;
        count = 0;
    }

    /** Sets the next coefficient set; the filter glides to it over the next kSteps * stepLen samples (one hop).
        The taps are the power-weighted least-squares fit (Wiener-Hopf, solved by Levinson recursion) of a symmetric
        2M+1 tap filter H to the gain ratio R (f) = E (f / alpha) / E (f), clamped +-24 dB, with weight E (f)^p:
        minimise sum E^p |H - R|^2 (p = kWeightPower). A windowed inverse FFT of R cannot follow formants narrower than about 2 sr / taps. */
    void design (const SpectralEnvelope& env, float alpha)
    {
        const float inv = 1.0f / alpha;
        designFrom (env, std::fabs (alpha - 1.0f) < 1.0e-4f, [=] (int k) { return (float) k * inv; });
    }

    /** Throat (v0.6 Ruling 4): tract = vocal-tract length ratio (1 = unchanged), formantRatio = the v0.5 uniform shift on top. */
    struct Warp { float tract = 1.0f; float formantRatio = 1.0f; };

    /** Knee of the vocal-tract-length warp: min (4.5 kHz, 0.8 f_N / max (1, 1 / tract)). */
    static double vtlnKnee (float tract, double sr)
    {
        const double fN = 0.5 * sr;
        return std::min (4500.0, 0.8 * fN / std::max (1.0, 1.0 / (double) tract));
    }

    /** w (f) of v0.6 Ruling 4 (Lee and Rose 1996; Eide and Gish 1996): f / tract up to the knee, then a straight line to (f_N, f_N), so
        the air band above the knee stays put. Continuous, strictly increasing, w (0) = 0, w (f_N) = f_N; tract 1 is the identity. */
    static float vtlnMap (float hz, float tract, double sr)
    {
        if (tract == 1.0f) return hz;
        const double fN = 0.5 * sr, fk = vtlnKnee (tract, sr), t = (double) tract, f = (double) hz;
        if (f <= fk) return (float) (f / t);
        const double slope = (fN - fk / t) / (fN - fk);
        return (float) (fN - (fN - f) * slope);
    }

    /** Inverse of vtlnMap (used to sample E: the new envelope at g is the old one at w^-1 (g)). */
    static double vtlnInverse (double g, float tract, double sr)
    {
        if (tract == 1.0f) return g;
        const double fN = 0.5 * sr, fk = vtlnKnee (tract, sr), t = (double) tract;
        if (g <= fk / t) return g * t;
        const double slope = (fN - fk / t) / (fN - fk);
        return fN - (fN - g) / slope;
    }

    /** Like design(), with the Throat warp: the gain is E (src (f)) / E (f) with src = w^-1 (f / formantRatio), then the same least-squares
        FIR. Tract 1 and formantRatio 1 is the exact delay. */
    void designWarp (const SpectralEnvelope& env, Warp w)
    {
        if (std::fabs (w.tract - 1.0f) < 1.0e-4f)
        {
            design (env, w.formantRatio);
            return;
        }
        const double binHz = sr / (double) n, ratioInv = 1.0 / (double) w.formantRatio;
        const float tract = w.tract;
        const double rate = sr;
        // above the knee the warped envelope is only noise ripple: the gain fades to 0 dB between 1x and 1.5x the output knee
        const double kneeOut = std::max (vtlnKnee (tract, sr), vtlnKnee (tract, sr) / (double) tract);
        designFrom (env, false, [=] (int k) { return (float) (vtlnInverse ((double) k * binHz * ratioInv, tract, rate) / binHz); },
                    (float) (kneeOut / binHz), (float) (1.5 * kneeOut / binHz));
    }

    /** Jumps to the designed set at once (tests, first design). */
    void snap()
    {
        finish();
    }

    /** Once per sample, before process(): advances the coefficient interpolation. */
    void tick()
    {
        if (step >= kSteps) return;
        if (++count < stepLen) return;
        count = 0;
        ++step;
        if (step >= kSteps) { finish(); return; }
        const float t = (float) step / (float) kSteps;
        for (int i = 0; i < taps; ++i) cur[(size_t) i] = from[(size_t) i] + (to[(size_t) i] - from[(size_t) i]) * t;
        curDelta = false;
    }

    float process (int channel, float x)
    {
        auto& b = buf[(size_t) channel & 1];
        const int pos = wp[(size_t) channel & 1];
        b[(size_t) pos] = x;
        b[(size_t) pos + (size_t) taps] = x;
        // newest sample at pos; the sample k steps back is at pos - k (+ taps)
        const float* w = b.data() + pos + taps; // w[-k] = x[n - k]
        float out;
        if (curDelta) out = w[-M];
        else
        {
            float acc = 0.0f;
            const float* h = cur.data();
            for (int k = 0; k < taps; ++k) acc += h[k] * w[-k];
            out = acc;
        }
        int& p = wp[(size_t) channel & 1];
        p = p + 1 >= taps ? 0 : p + 1;
        return out;
    }

    int latency() const { return M; }

private:
    Fft fft;
    double sr = 48000.0;
    int n = 0, M = 0, taps = 1, stepLen = 1, step = kSteps, count = 0;
    int wp[2] { 0, 0 };
    bool fromDelta = true, toDelta = true, curDelta = true;
    std::vector<float> re, im, re2, im2, from, to, cur, buf[2];
    std::vector<double> rr, bb, xx, ly, lz, lv; // normal equations and Levinson work arrays (allocated in prepare)

    template <class SrcBin>
    void designFrom (const SpectralEnvelope& env, bool identity, SrcBin srcBin, float taperLo = 0.0f, float taperHi = 0.0f)
    {
        std::copy (cur.begin(), cur.end(), from.begin());
        fromDelta = curDelta;
        if (identity) { setDelta (to); toDelta = true; }
        else
        {
            const int half = n / 2;
            float lmax = -1.0e30f;
            for (int k = 0; k <= half; ++k) lmax = std::max (lmax, env.logMagAtBin ((float) k));
            const float lfloor = lmax - kFloorNepers; // nothing is weighted or boosted below -60 dB re the envelope peak
            int edge = half; // last bin above the floor: beyond it the shifted envelope has nothing to say (ratio 1)
            while (edge > 0 && env.logMagAtBin ((float) edge) <= lfloor + 1.0e-3f) --edge;
            auto lev = [&] (float bin) { return std::max (env.logMagAtBin (bin), lfloor) - lmax; };
            std::fill (im.begin(), im.end(), 0.0f);
            std::fill (im2.begin(), im2.end(), 0.0f);
            for (int k = 0; k <= half; ++k)
            {
                const float le = lev ((float) k);
                const float w = std::max (std::exp (kWeightPower * le), taperHi > 0.0f && (float) k >= taperHi ? kAirWeight : 0.0f);
                const float src = srcBin (k);
                float lg = src > (float) edge ? 0.0f : clampv (lev (src) - le, -kMaxLogGain, kMaxLogGain);
                if (taperHi > 0.0f) // Throat: the gain fades to 0 dB across the air band (weak, noisy envelope there), and the fit holds it at unity
                    lg *= (float) k <= taperLo ? 1.0f : (float) k >= taperHi ? 0.0f : 0.5f * (1.0f + std::cos (kPi * ((float) k - taperLo) / (taperHi - taperLo)));
                const float ratio = taperHi > 0.0f ? std::exp (lg) : (src > (float) edge ? 1.0f : std::exp (lg));
                re[(size_t) k] = w;
                re2[(size_t) k] = w * ratio;
                if (k > 0 && k < half) { re[(size_t) (n - k)] = w; re2[(size_t) (n - k)] = w * ratio; }
            }
            fft.inverse (re.data(), im.data());   // autocorrelation of the weight
            fft.inverse (re2.data(), im2.data()); // cross-correlation with the target
            for (int i = 0; i <= taps; ++i) rr[(size_t) i] = (double) re[(size_t) i];
            rr[0] *= 1.0 + kRegularise;
            for (int i = 0; i < taps; ++i) bb[(size_t) i] = (double) re2[(size_t) std::abs (i - M)];
            if (solve())
            {
                for (int j = 0; j <= M; ++j) // exact symmetry = exactly linear phase
                {
                    const float v = (float) (0.5 * (xx[(size_t) (M + j)] + xx[(size_t) (M - j)]));
                    to[(size_t) (M + j)] = to[(size_t) (M - j)] = v;
                }
                toDelta = false;
            }
            else { setDelta (to); toDelta = true; }
        }
        step = 0;
        count = 0;
        if (fromDelta && toDelta) finish(); // delta to delta: nothing to glide
    }

    /** Levinson recursion for the symmetric Toeplitz system T x = b (first column rr, right side bb) of order `taps`. */
    bool solve()
    {
        const int T = taps;
        auto& r = rr; auto& b = bb; auto& x = xx; auto& y = ly; auto& z = lz; auto& v = lv;
        if (r[0] <= 0.0) return false;
        std::fill (x.begin(), x.end(), 0.0);
        y[0] = -r[1] / r[0];
        x[0] = b[0] / r[0];
        double beta = 1.0, alpha = y[0];
        for (int k = 1; k < T; ++k)
        {
            beta *= 1.0 - alpha * alpha;
            if (beta < 1.0e-12) return false;
            double acc = 0.0;
            for (int i = 0; i < k; ++i) acc += r[(size_t) (k - i)] * x[(size_t) i];
            const double mu = (b[(size_t) k] - acc) / (r[0] * beta);
            for (int i = 0; i < k; ++i) v[(size_t) i] = x[(size_t) i] + mu * y[(size_t) (k - 1 - i)];
            for (int i = 0; i < k; ++i) x[(size_t) i] = v[(size_t) i];
            x[(size_t) k] = mu;
            if (k < T - 1)
            {
                double t = 0.0;
                for (int i = 0; i < k; ++i) t += r[(size_t) (k - i)] * y[(size_t) i];
                alpha = -(r[(size_t) (k + 1)] + t) / (r[0] * beta);
                for (int i = 0; i < k; ++i) z[(size_t) i] = y[(size_t) i] + alpha * y[(size_t) (k - 1 - i)];
                for (int i = 0; i < k; ++i) y[(size_t) i] = z[(size_t) i];
                y[(size_t) k] = alpha;
            }
        }
        return std::isfinite (x[(size_t) M]);
    }

    void setDelta (std::vector<float>& v)
    {
        std::fill (v.begin(), v.end(), 0.0f);
        v[(size_t) M] = 1.0f;
    }

    void finish()
    {
        std::copy (to.begin(), to.end(), cur.begin());
        curDelta = toDelta;
        step = kSteps;
        count = 0;
    }
};
} // namespace ptfx
