// ProTunez FX Toys — spectral freeze (v0.6 Task 13). Pure C++ (no JUCE).
//
// Published methods only. The frozen sound is rebuilt in the STFT domain as a bank of stationary sinusoids, each written into every
// synthesis frame as its exact Hann-window spectrum (the kernel of a windowed sinusoid), so overlap-add reproduces every line exactly:
//  * the phase vocoder (Flanagan & Golden 1966): a line's phase advances by its own frequency each hop;
//  * partials that stand out of the capture are found as spectral peaks whose shape matches the Hann kernel and whose frequency is read
//    from the phase difference of two frames one hop apart (the instantaneous frequency, Laroche & Dolson 1999), so a steady tone stays one
//    steady tone; the rest of the spectrum is carried by one line per bin, placed at a fixed offset inside its bin, whose powers solve
//    "mean power of the capture = sum of the lines' Hann-smeared powers" (a non-negative Gauss-Seidel deconvolution), so the hold has the
//    spectrum of the capture bin by bin and no overlap-add cancellation (the usual phase-vocoder "phasiness" and level loss) can occur.
//
// Ruling 13: the frozen spectrum is the power average of the STFT frames (periodic Hann, N = next pow2 >= 0.085 sr, hop N/4) that ended in
// the last Capture ms before the hold went on, plus the frame that ends at that instant. Output is the overlap-add resynthesis (Hann
// synthesis window, divided by the window-product sum 1.5), faded in over Attack. No latency. Drift moves every line's frequency by a slow
// random wander (a band-limited random phase walk) and its level by a slow wander, so the hold breathes instead of buzzing.
// Everything is allocated in prepare(); the audio thread never allocates.
#pragma once
#include "Common.h"
#include "Fft.h"
#include <cmath>
#include <atomic>
#include <cstdint>
#include <vector>

namespace ptfx
{
class SpectralFreeze
{
public:
    struct Params
    {
        float captureMs = 250.0f;    // 50..2000
        float drift = 0.2f;          // 0..1 (the UI shows percent)
        float toneDbPerOct = 0.0f;   // tilt around 1 kHz
        float attackMs = 80.0f;      // time for the hold to reach -1 dB
        float releaseMs = 400.0f;    // time for the hold to fade out
        float levelDb = 0.0f;
    };

    void prepare (double sampleRate, int /*maxBlock*/)
    {
        sr = sampleRate;
        N = 256;
        while ((double) N < 0.085 * sr) N <<= 1;
        H = N / 4;
        nb = N / 2 + 1;
        fft.prepare (N);
        win.assign ((size_t) N, 0.0f);
        for (int n = 0; n < N; ++n) win[(size_t) n] = (float) (0.5 - 0.5 * std::cos (6.283185307179586 * n / N));
        for (int j = -kHalf - 1; j <= kHalf + 1; ++j)
        {
            const double a = 3.14159265358979323846 * (double) j * (double) (N - 1) / (double) N;
            cjR[j + kHalf + 1] = std::cos (a); cjI[j + kHalf + 1] = std::sin (a);
        }
        ringMask = 2 * N - 1;
        inL.assign ((size_t) (2 * N), 0.0f);
        inR = inL;
        olaL.assign ((size_t) N, 0.0f);
        olaR = olaL;
        wre.assign ((size_t) N, 0.0f);
        wim = wre;
        maxFrames = (int) std::ceil (2.0 * sr / (double) H) + 2;
        frameEnd.assign ((size_t) maxFrames, -1);
        toneGain.assign ((size_t) nb, 1.0f);
        tonePrev = 1.0e9f;
        for (auto& c : ch)
        {
            c.pow.assign ((size_t) maxFrames * (size_t) nb, 0.0f);
            c.aR.assign ((size_t) nb, 0.0f); c.aI = c.aR; c.bR = c.aR; c.bI = c.aR;
            c.yr = c.aR; c.yi = c.aR; c.P = c.aR; c.res = c.aR;
            c.lines.assign ((size_t) (nb + kMaxTonal), Line());
            c.numLines = 0;
        }
        levelSm.prepare (sr, 10.0f);
        applyParams();
        reset();
    }

    void reset()
    {
        std::fill (inL.begin(), inL.end(), 0.0f);
        std::fill (inR.begin(), inR.end(), 0.0f);
        std::fill (olaL.begin(), olaL.end(), 0.0f);
        std::fill (olaR.begin(), olaR.end(), 0.0f);
        std::fill (frameEnd.begin(), frameEnd.end(), (std::int64_t) -1);
        counter = 0; frameCount = 0; op = 0; synthPhase = 0;
        wantHold = held = active = false;
        env = 0.0f;
        levelSm.snap (levelGain);
        ch[0].seed = 0x1234567u; ch[1].seed = 0x7654321u;
        for (auto& c : ch) c.numLines = 0;
        for (auto& d : disp) d.store (-120.0f, std::memory_order_relaxed);
    }

    void setParams (const Params& p)
    {
        params = p;
        if (N > 0) applyParams();
    }

    /** Takes effect at the start of the next process() call. */
    void setHold (bool h) { wantHold = h; }
    bool holding() const { return held; }

    /** The frozen spectrum for a screen: kDisplayBands log-spaced bands from 50 Hz to 0.45 sr, in dB re 1 (power of one Hann-windowed frame of full-scale
        sine = 0 dB; the sum over a band's bins), written when a hold engages (audio thread) and read from any thread; -120 until a hold has engaged. */
    static constexpr int kDisplayBands = 48;
    float displayDb (int i) const { return disp[(size_t) std::clamp (i, 0, kDisplayBands - 1)].load (std::memory_order_relaxed); }
    float envelope() const { return env; }
    int fftSize() const { return N; }
    int hopSize() const { return H; }

    /** Reads the input (it keeps the capture history) and writes the frozen layer only. envOut (optional) gets the per-sample fade 0..1. */
    void process (const float* inl, const float* inr, float* wetL, float* wetR, int n, float* envOut = nullptr)
    {
        if (wantHold && ! held)
        {
            held = true;
            if (! active) { engage(); active = true; }
        }
        else if (! wantHold)
            held = false;

        for (int i = 0; i < n; ++i)
        {
            if ((counter % H) == 0 && counter > 0) storeFrame();
            const size_t w = (size_t) (counter & ringMask);
            inL[w] = inl[i]; inR[w] = inr[i];
            ++counter;

            if (! active) { wetL[i] = wetR[i] = 0.0f; if (envOut) envOut[i] = 0.0f; continue; }

            if (synthPhase == H) { buildFrame (0); advance (true); synthPhase = 0; }
            const size_t o = (size_t) (op & (N - 1));
            const float l = olaL[o], r = olaR[o];
            olaL[o] = olaR[o] = 0.0f;
            ++op; ++synthPhase;

            env = held ? std::min (1.0f, env + upStep) : std::max (0.0f, env - downStep);
            const float g = env * levelSm.next();
            wetL[i] = l * g; wetR[i] = r * g;
            if (envOut) envOut[i] = env;
            if (env <= 0.0f && ! held)
            {
                active = false;
                std::fill (olaL.begin(), olaL.end(), 0.0f);
                std::fill (olaR.begin(), olaR.end(), 0.0f);
            }
        }
    }

private:
    static constexpr int kMaxTonal = 256;
    static constexpr int kHalf = 8;           // a line is written into the bins k0 - 8 .. k0 + 8 (Hann sidelobes beyond are below -60 dB)
    static constexpr int kTaps = 2 * kHalf + 1;

    struct Line
    {
        double f = 1.0, f0 = 1.0, phase = 0.0;   // current and nominal frequency in bins, phase of the current frame
        float amp = 0.0f, jit = 0.0f, wand = 0.0f, gain = 1.0f;
        float hr[kTaps] = {}, hi[kTaps] = {}; // Hann kernel at the offsets of the taps
        int k0 = 1, half = 4;          // bins written: k0 - half .. k0 + half (noise lines 4, tones 8)
        bool tonal = false;
    };

    struct Chan
    {
        std::vector<float> pow;                 // maxFrames x nb: |X|^2 of the stored frames
        std::vector<float> aR, aI, bR, bI;      // analysis frames A (ends at the engage) and B (one hop earlier)
        std::vector<float> yr, yi, P, res;      // synthesis spectrum, target power, residual power
        std::vector<Line> lines;
        int numLines = 0;
        std::uint32_t seed = 1;
        float uniform() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return (float) (int32_t) seed * (1.0f / 2147483648.0f); }
        float gauss() { return (uniform() + uniform() + uniform() + uniform()) * 0.8660254f; } // sum of 4 uniforms (var 1/3 each): unit variance
    };

    static constexpr float kDriftBins = 2.5f; // line frequency wander at Drift 100 %, in FFT bins (rms); tones only move by 1/20 of it
    static constexpr float kPi = 3.14159265358979323846f;

    Params params;
    double sr = 48000.0;
    int N = 0, H = 0, nb = 0, ringMask = 0, maxFrames = 0;
    Fft fft;
    std::vector<float> win, inL, inR, olaL, olaR, wre, wim, toneGain;
    std::vector<std::int64_t> frameEnd;
    double cjR[kTaps + 2] = {}, cjI[kTaps + 2] = {};
    Chan ch[2];
    std::atomic<float> disp[kDisplayBands];
    Smoothed levelSm;
    float levelGain = 1.0f, upStep = 0.001f, downStep = 0.001f, env = 0.0f;
    std::int64_t counter = 0, frameCount = 0, op = 0;
    int synthPhase = 0;
    unsigned hopCount = 0;
    bool wantHold = false, held = false, active = false;
    float tonePrev = 1.0e9f;

    void applyParams()
    {
        const double attackSamples = std::max (1.0, (double) params.attackMs * 0.001 * sr);
        upStep = (float) (0.8912509381337456 / attackSamples); // -1 dB is reached after Attack
        downStep = (float) (1.0 / std::max (1.0, (double) params.releaseMs * 0.001 * sr));
        levelGain = dbToGain (params.levelDb);
        levelSm.setTarget (levelGain);
        if (params.toneDbPerOct != tonePrev)
        {
            tonePrev = params.toneDbPerOct;
            for (int k = 0; k < nb; ++k)
            {
                const double f = (double) std::max (k, 1) * sr / N;
                toneGain[(size_t) k] = (float) std::pow (10.0, (double) params.toneDbPerOct * std::log2 (f / 1000.0) / 20.0);
            }
        }
    }

    // ------------------------------------------------------------------ analysis
    /** Two real signals in one complex FFT: frame of the input ring ending at `end` -> bins 0..N/2 of both channels. */
    void analyse (std::int64_t end, float* lr, float* li, float* rr, float* ri)
    {
        for (int n = 0; n < N; ++n)
        {
            const size_t idx = (size_t) ((end - N + n) & ringMask);
            wre[(size_t) n] = win[(size_t) n] * inL[idx];
            wim[(size_t) n] = win[(size_t) n] * inR[idx];
        }
        fft.forward (wre.data(), wim.data());
        for (int k = 0; k < nb; ++k)
        {
            const int j = (N - k) & (N - 1);
            const float zr = wre[(size_t) k], zi = wim[(size_t) k], vr = wre[(size_t) j], vi = wim[(size_t) j];
            lr[k] = 0.5f * (zr + vr); li[k] = 0.5f * (zi - vi);
            rr[k] = 0.5f * (zi + vi); ri[k] = -0.5f * (zr - vr);
        }
    }

    void storeFrame()
    {
        Chan& a = ch[0]; Chan& b = ch[1];
        analyse (counter, a.aR.data(), a.aI.data(), b.aR.data(), b.aI.data());
        const size_t slot = (size_t) (frameCount % maxFrames);
        frameEnd[slot] = counter;
        for (Chan* c : { &a, &b })
        {
            float* d = c->pow.data() + slot * (size_t) nb;
            for (int k = 0; k < nb; ++k) d[k] = c->aR[(size_t) k] * c->aR[(size_t) k] + c->aI[(size_t) k] * c->aI[(size_t) k];
        }
        ++frameCount;
    }

    static float wrapPi (float x)
    {
        const float twoPi = 6.2831853071795864769f;
        return x - twoPi * std::floor ((x + kPi) / twoPi);
    }

    // ------------------------------------------------------------------ the Hann kernel of a windowed sinusoid
    /** hr/hi[j + kHalf] = H (delta + j), j = -kHalf..kHalf, with H (e) = sum_n w[n] exp (+j 2 pi e n / N) = 0.5 D (e) - 0.25 D (e - 1) - 0.25 D (e + 1)
        and D (x) = exp (+j pi x (N - 1) / N) sin (pi x) / sin (pi x / N) (the Dirichlet kernel). A sinusoid of amplitude a, frequency f
        (bins) and phase phi at the frame start has the Hann-windowed DFT value (a/2) exp (j phi) H (f - k) at bin k, so line bin k = k0 - j. */
    void kernel (double delta, int half, float* hr, float* hi) const
    {
        const double s = std::sin (3.14159265358979323846 * delta);
        const double e = 3.14159265358979323846 * delta * (double) (N - 1) / (double) N;
        const double er = std::cos (e), ei = std::sin (e);
        double dr[kTaps + 2], di[kTaps + 2];
        for (int jj = -half - 1; jj <= half + 1; ++jj)
        {
            const double x = delta + (double) jj;
            double mag;
            if (std::fabs (x) < 1.0e-9) mag = (double) N;
            else
            {
                const double y = 3.14159265358979323846 * x / (double) N;
                mag = ((jj & 1) ? -s : s) / (y * (1.0 - y * y * (1.0 / 6.0)));
            }
            const double cr = cjR[jj + kHalf + 1], ci = cjI[jj + kHalf + 1];
            dr[jj + kHalf + 1] = mag * (er * cr - ei * ci);
            di[jj + kHalf + 1] = mag * (er * ci + ei * cr);
        }
        for (int j = -half; j <= half; ++j)
        {
            hr[j + kHalf] = (float) (0.5 * dr[j + kHalf + 1] - 0.25 * (dr[j + kHalf] + dr[j + kHalf + 2]));
            hi[j + kHalf] = (float) (0.5 * di[j + kHalf + 1] - 0.25 * (di[j + kHalf] + di[j + kHalf + 2]));
        }
    }

    void placeLine (Line& l, double f) const
    {
        l.f = f;
        l.k0 = clampv ((int) std::lround (f), 0, nb - 1);
        kernel (f - (double) l.k0, l.half, l.hr, l.hi);
    }

    // ------------------------------------------------------------------ engage
    void engage()
    {
        Chan& a = ch[0]; Chan& b = ch[1];
        analyse (counter, a.aR.data(), a.aI.data(), b.aR.data(), b.aI.data());
        analyse (counter - H, a.bR.data(), a.bI.data(), b.bR.data(), b.bI.data());
        const double capSamples = (double) params.captureMs * 0.001 * sr;
        const int stored = (int) std::min<std::int64_t> (frameCount, maxFrames);
        for (Chan* c : { &a, &b })
        {
            for (int k = 0; k < nb; ++k) c->P[(size_t) k] = c->aR[(size_t) k] * c->aR[(size_t) k] + c->aI[(size_t) k] * c->aI[(size_t) k];
            int K = 1;
            for (int s = 0; s < stored; ++s)
            {
                const std::int64_t e = frameEnd[(size_t) s];
                if (e < 0 || e >= counter || (double) (counter - e) >= capSamples) continue;
                const float* d = c->pow.data() + (size_t) s * (size_t) nb;
                for (int k = 0; k < nb; ++k) c->P[(size_t) k] += d[k];
                ++K;
            }
            for (int k = 0; k < nb; ++k) c->P[(size_t) k] /= (float) K;
            buildLines (*c);
        }
        publishDisplay();
        std::fill (olaL.begin(), olaL.end(), 0.0f);
        std::fill (olaR.begin(), olaR.end(), 0.0f);
        // the three frames before the first one, so that the first output sample is fully overlapped (phases backed up without jitter)
        for (Chan& c : ch) for (int i = 0; i < c.numLines; ++i) c.lines[(size_t) i].phase -= 3.0 * (double) kPi * 0.5 * c.lines[(size_t) i].f;
        for (int j = 3; j >= 1; --j) { buildFrameInto (olaL.data(), olaR.data(), N - 1, op, j); advance (false); }
        buildFrameInto (olaL.data(), olaR.data(), N - 1, op, 0);
        advance (true);
        synthPhase = 0;
    }

    /** Band levels of the mean capture power (both channels) for the screen: 48 log-spaced bands, 50 Hz .. 0.45 sr. */
    void publishDisplay()
    {
        const double lo = 50.0, hi = 0.45 * sr, norm = 16.0 / ((double) N * (double) N); // a full-scale sine reads 0 dB (|X| = N/4 for a Hann frame)
        for (int b = 0; b < kDisplayBands; ++b)
        {
            const double f0 = lo * std::pow (hi / lo, (double) b / kDisplayBands), f1 = lo * std::pow (hi / lo, (double) (b + 1) / kDisplayBands);
            int k0 = std::max (1, (int) std::floor (f0 * N / sr)), k1 = std::min (nb - 1, std::max (k0, (int) std::floor (f1 * N / sr)));
            double acc = 0.0;
            for (int k = k0; k <= k1; ++k) acc += (double) ch[0].P[(size_t) k] + (double) ch[1].P[(size_t) k];
            disp[(size_t) b].store ((float) std::max (-120.0, 10.0 * std::log10 (std::max (1.0e-12, acc * 0.5 * norm))), std::memory_order_relaxed);
        }
    }

    /** Tonal lines first (kernel-shaped peaks), then one line per bin carrying what is left of the power spectrum. */
    void buildLines (Chan& c)
    {
        c.numLines = 0;
        const float* P = c.P.data();
        float maxP = 0.0f;
        for (int k = 0; k < nb; ++k) maxP = std::max (maxP, P[k]);
        std::copy (c.P.begin(), c.P.end(), c.res.begin());
        if (maxP <= 0.0f) return;
        const float twoPiHopOverN = 2.0f * kPi * (float) H / (float) N;
        int tonal = 0;
        for (int k = 3; k < nb - 3 && tonal < kMaxTonal; ++k)
        {
            const float p0 = P[k];
            if (! (p0 > P[k - 1] && p0 >= P[k + 1] && p0 > maxP * 1.0e-9f)) continue;
            if (! (p0 >= 8.0f * std::max (P[k - 3], P[k + 3]))) continue;
            // frequency from the phase difference of the two frames one hop apart
            const float base = twoPiHopOverN * (float) k;
            const float diff = std::atan2 (c.aI[(size_t) k], c.aR[(size_t) k]) - std::atan2 (c.bI[(size_t) k], c.bR[(size_t) k]);
            const double eps = (double) wrapPi (diff - base) / (double) twoPiHopOverN;
            if (std::fabs (eps) > 0.6) continue;
            float hr[kTaps], hi[kTaps];
            kernel (eps, kHalf, hr, hi);
            float pj[kTaps];
            for (int j = 0; j < kTaps; ++j) pj[j] = hr[j] * hr[j] + hi[j] * hi[j];
            // least squares for q = a^2 / 4 on the three central bins; the neighbours must agree with the kernel within a factor of two
            double num = 0.0, den = 0.0;
            for (int j = -1; j <= 1; ++j) { num += (double) P[k - j] * pj[j + kHalf]; den += (double) pj[j + kHalf] * pj[j + kHalf]; }
            const double q = num / std::max (den, 1.0e-30);
            bool shape = true;
            for (int j = -1; j <= 1; ++j)
            {
                const double pred = q * pj[j + kHalf];
                if (pred > 0.0 && (P[k - j] > 2.0 * pred || P[k - j] < 0.5 * pred)) shape = false;
            }
            if (! shape) continue;
            Line& l = c.lines[(size_t) c.numLines++];
            l.half = kHalf;
            placeLine (l, (double) k + eps);
            l.f0 = l.f;
            l.tonal = true; l.amp = (float) (2.0 * std::sqrt (q));
            const float argA = std::atan2 (c.aI[(size_t) k], c.aR[(size_t) k]);
            l.phase = (double) argA - std::atan2 ((double) hi[kHalf], (double) hr[kHalf]);
            l.jit = c.gauss(); l.wand = 0.0f; l.gain = 1.0f;
            for (int j = -kHalf; j <= kHalf; ++j) { const int kk = k - j; if (kk >= 0 && kk < nb) c.res[(size_t) kk] = std::max (0.0f, c.res[(size_t) kk] - (float) q * pj[j + kHalf]); }
            ++tonal;
        }
        // one line per bin, each at a fixed offset inside its bin (same offsets and phases in both channels: mono stays mono)
        const int firstNoise = c.numLines;
        std::uint32_t sd = 0x2545F491u;
        auto rnd = [&sd] { sd ^= sd << 13; sd ^= sd >> 17; sd ^= sd << 5; return (float) (int32_t) sd * (1.0f / 2147483648.0f); };
        for (int k = 1; k < nb - 1; ++k)
        {
            Line& l = c.lines[(size_t) c.numLines++];
            l.half = 4;
            placeLine (l, (double) k + 0.5 * (double) rnd());
            l.f0 = l.f;
            l.tonal = false;
            l.phase = (double) (kPi * rnd());
            l.jit = c.gauss(); l.wand = 0.0f; l.gain = 1.0f;
        }
        // Gauss-Seidel: res[k] = sum over lines l with |k0_l - k| <= 3 of q_l * |H (f_l - k)|^2, q >= 0. Line l is the one of bin l.
        std::vector<float>& q = c.yr; // scratch
        for (int k = 0; k < nb; ++k) q[(size_t) k] = 0.0f;
        for (int sweep = 0; sweep < 8; ++sweep)
            for (int k = 1; k < nb - 1; ++k)
            {
                double acc = 0.0, diag = 1.0e-30;
                for (int l = std::max (1, k - 3); l <= std::min (nb - 2, k + 3); ++l)
                {
                    const Line& o = c.lines[(size_t) (firstNoise + l - 1)];
                    const int j = o.k0 - k; // tap of line o that lands on bin k
                    if (j < -3 || j > 3) continue;
                    const double t = (double) o.hr[j + kHalf] * o.hr[j + kHalf] + (double) o.hi[j + kHalf] * o.hi[j + kHalf];
                    if (l == k) diag = std::max (t, 1.0e-30); else acc += t * (double) q[(size_t) l];
                }
                q[(size_t) k] = (float) std::max (0.0, ((double) c.res[(size_t) k] - acc) / diag);
            }
        for (int k = 1; k < nb - 1; ++k) c.lines[(size_t) (firstNoise + k - 1)].amp = 2.0f * std::sqrt (q[(size_t) k]);
    }

    // ------------------------------------------------------------------ synthesis
    /** One hop forward: phases advance by the line frequency (plus Drift wander), level wander moves. */
    void advance (bool withJitter)
    {
        ++hopCount;
        const float d = params.drift;
        const float aj = (float) std::exp (-(double) H / (sr * 0.15)), bj = std::sqrt (1.0f - aj * aj);
        const float aw = (float) std::exp (-(double) H / (sr * 0.5));
        const double halfPi = 1.5707963267948966;
        for (Chan& c : ch)
            for (int i = 0; i < c.numLines; ++i)
            {
                Line& l = c.lines[(size_t) i];
                if (l.amp <= 0.0f) { l.phase += halfPi * l.f; continue; }
                if (withJitter && d > 0.0f)
                {
                    l.jit = aj * l.jit + bj * c.gauss();
                    const double f = l.f0 + (double) (d * kDriftBins * (l.tonal ? 0.05f : 1.0f) * l.jit);
                    if (((i + hopCount) & 1) == 0) placeLine (l, f); // the kernel follows every second hop: the wander is slow
                    else l.f = f;
                    l.wand = aw * l.wand + (1.0f - aw) * c.uniform();
                    if (((i + hopCount) & 1) == 0) l.gain = std::exp (0.1151292546f * 1.5f * d * l.wand); // +-(1.5 Drift) dB
                }
                l.phase += halfPi * l.f;
                if (l.phase > 1.0e4) l.phase = std::fmod (l.phase, 6.283185307179586);
            }
    }

    void buildFrame (int back) { buildFrameInto (olaL.data(), olaR.data(), N - 1, op, back); }

    /** One frame from the current lines, added to the overlap-add ring at `at` minus `back` hops (only its not yet played part). */
    void buildFrameInto (float* oL, float* oR, int mask, std::int64_t at, int back)
    {
        for (Chan& c : ch)
        {
            std::fill (c.yr.begin(), c.yr.end(), 0.0f);
            std::fill (c.yi.begin(), c.yi.end(), 0.0f);
            for (int i = 0; i < c.numLines; ++i)
            {
                const Line& l = c.lines[(size_t) i];
                if (l.amp <= 0.0f) continue;
                const float g = 0.5f * l.amp * l.gain * toneGain[(size_t) l.k0];
                const float cr = g * (float) std::cos (l.phase), ci = g * (float) std::sin (l.phase);
                for (int j = -l.half; j <= l.half; ++j)
                {
                    const int k = l.k0 - j;
                    if (k < 0 || k >= nb) continue;
                    c.yr[(size_t) k] += cr * l.hr[j + kHalf] - ci * l.hi[j + kHalf];
                    c.yi[(size_t) k] += cr * l.hi[j + kHalf] + ci * l.hr[j + kHalf];
                }
            }
        }
        const Chan& a = ch[0]; const Chan& b = ch[1];
        for (int k = 1; k < nb - 1; ++k)
        {
            const float lr = a.yr[(size_t) k], li = a.yi[(size_t) k], rr = b.yr[(size_t) k], ri = b.yi[(size_t) k];
            wre[(size_t) k] = lr - ri;           wim[(size_t) k] = li + rr;
            wre[(size_t) (N - k)] = lr + ri;     wim[(size_t) (N - k)] = -li + rr;
        }
        wre[0] = a.yr[0]; wim[0] = b.yr[0];
        wre[(size_t) (N / 2)] = a.yr[(size_t) (N / 2)]; wim[(size_t) (N / 2)] = b.yr[(size_t) (N / 2)];
        fft.inverse (wre.data(), wim.data());
        const float norm = 1.0f / 1.5f; // sum of the overlapped Hann * Hann at hop N/4
        const std::int64_t start = at - (std::int64_t) back * H;
        for (int n = back * H; n < N; ++n)
        {
            const size_t o = (size_t) ((start + n) & mask);
            const float w = win[(size_t) n] * norm;
            oL[o] += wre[(size_t) n] * w;
            oR[o] += wim[(size_t) n] * w;
        }
    }
};
} // namespace ptfx
