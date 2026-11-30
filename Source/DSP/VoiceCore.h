// ProTunez FX Toys — VoiceCore: the voice analysis and PSOLA synthesis voices shared by Voice Morph, Tune and Echo Voice Pitch.
// Pure C++ (no JUCE). Moved out of Morph.h without changing any operation (v0.6 Ruling 2): decimated YIN pitch detector, period
// tracker, onset detector, waveform-aligned analysis marks, hop ring, voicing / transient bypass weight and the cepstral envelope
// analysis (the analysis side, VoiceCore), and the causal TD-PSOLA grain scheduler (the synthesis side, PsolaVoice).
// Methods: YIN (de Cheveigne and Kawahara 2002); TD-PSOLA (Moulines and Charpentier 1990); alignment by normalised
// cross-correlation (WSOLA, Verhelst and Roelands 1993); onset energy ratio (Masri 1996); true envelope (Roebel and Rodet 2005).
#pragma once

#include "Analog.h"
#include "Common.h"
#include "Envelope.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace ptfx
{
class PsolaVoice;

class VoiceCore
{
public:
    friend class PsolaVoice;
    static constexpr int kMaxMarks = 64;

    /** Pitch detector (YIN on a decimated copy, refined at the full rate). Public so it can be tested alone. */
    class PitchDetector
    {
    public:
        void prepare (double sampleRate)
        {
            sr = sampleRate;
            D = std::max (1, (int) std::lround (sr / 12000.0));
            fsd = sr / D;
            tauMin = std::max (2, (int) (fsd / 1000.0));
            tauMax = std::min (kMaxTau, (int) std::ceil (fsd / 60.0));
            const float fc = 0.4f * (float) fsd;
            lp1.set (Biquad::Type::lowPass, fc, 0.707f, 0.0f, sr);
            lp2.set (Biquad::Type::lowPass, fc, 0.707f, 0.0f, sr);

            const int need = kMaxRefineWin + (int) (sr / 60.0) + 2 * D + 16;
            int size = 1;
            while (size < need) size <<= 1;
            full.assign ((size_t) size, 0.0f);
            fullMask = (size_t) size - 1;
            scratch.assign ((size_t) need, 0.0f);
            reset();
        }

        void reset()
        {
            lp1.reset();
            lp2.reset();
            std::fill (full.begin(), full.end(), 0.0f);
            std::fill (std::begin (dec), std::end (dec), 0.0f);
            wp = 0;
            dp = 0;
            phase = 0;
            sinceHop = 0;
            unvoicedHops = 0;
            isVoiced = false;
            period = 0.0f;
            conf = 0.0f;
            hops = 0;
        }

        void push (float x)
        {
            full[wp & fullMask] = x;
            ++wp;
            const float y = lp2.process (lp1.process (x));
            if (++phase < D) return;
            phase = 0;
            dec[dp & kDecMask] = y;
            ++dp;
            if (++sinceHop >= kHop)
            {
                sinceHop = 0;
                ++hops;
                analyse();
            }
        }

        bool voiced() const { return isVoiced; }
        float periodSamples() const { return period; }
        /** 1 - the smallest normalised difference of the last hop (0..1); 0 when it was unvoiced. */
        float confidence() const { return isVoiced ? conf : 0.0f; }
        /** Number of analysis hops done since reset (a new result is ready when this changes). */
        unsigned long hopCount() const { return hops; }
        /** How far back (samples) the middle of the last analysis window lies. */
        float windowCentreLag() const { return 0.5f * ((float) (kWin * D) + (isVoiced ? period : (float) (tauMax * D))); }

    private:
        static constexpr int kWin = 256, kHop = 64, kMaxTau = 256, kDecSize = 1024, kMaxRefineWin = 2048;
        static constexpr size_t kDecMask = kDecSize - 1;
        static constexpr float kThreshold = 0.15f;

        double sr = 48000.0, fsd = 12000.0;
        int D = 4, tauMin = 12, tauMax = 200, phase = 0, sinceHop = 0, unvoicedHops = 0;
        Biquad lp1, lp2;
        float dec[kDecSize] {};
        std::vector<float> full, scratch;
        size_t fullMask = 0, wp = 0, dp = 0;
        bool isVoiced = false;
        float period = 0.0f, conf = 0.0f;
        unsigned long hops = 0;

        void noteUnvoiced()
        {
            if (++unvoicedHops >= 3) isVoiced = false;
        }

        void analyse()
        {
            constexpr int N = kWin + kMaxTau;
            const int n = kWin + tauMax;
            if (dp < (size_t) n) { noteUnvoiced(); return; }

            float y[N];
            for (int j = 0; j < n; ++j) y[j] = dec[(dp - (size_t) n + (size_t) j) & kDecMask];

            float energy = 0.0f;
            for (int j = n - kWin; j < n; ++j) energy += y[j] * y[j];
            if (energy / (float) kWin < 1.0e-6f) { noteUnvoiced(); return; } // below -60 dBFS RMS

            float cm[kMaxTau + 2] {};
            float run = 0.0f;
            for (int tau = 1; tau <= tauMax; ++tau)
            {
                float acc = 0.0f;
                for (int j = 0; j < kWin; ++j)
                {
                    const float d = y[j] - y[j + tau];
                    acc += d * d;
                }
                run += acc;
                cm[tau] = acc * (float) tau / (run + 1.0e-12f);
            }

            int found = 0;
            for (int tau = tauMin; tau < tauMax; ++tau)
                if (cm[tau] < kThreshold)
                {
                    while (tau + 1 <= tauMax && cm[tau + 1] < cm[tau]) ++tau;
                    found = tau;
                    break;
                }
            if (found == 0) { noteUnvoiced(); return; }

            float tauF = (float) found;
            if (found < tauMax)
            {
                const float a = cm[found - 1], b = cm[found], c = cm[found + 1], den = a - 2.0f * b + c;
                if (std::fabs (den) > 1.0e-12f) tauF += clampv (0.5f * (a - c) / den, -1.0f, 1.0f);
            }
            period = refine (tauF * (float) D);
            conf = clampv (1.0f - cm[found], 0.0f, 1.0f);
            isVoiced = true;
            unvoicedHops = 0;
        }

        /** Full-rate difference function around the coarse lag, parabolic peak. */
        float refine (float coarse)
        {
            const int c = (int) std::lround (coarse);
            const int lagLo = std::max (2, c - D), lagHi = c + D;
            const int win = clampv (4 * c, 512, kMaxRefineWin);
            const int need = win + lagHi;
            if (wp < (size_t) need || need > (int) scratch.size()) return coarse;
            for (int i = 0; i < need; ++i) scratch[(size_t) i] = full[(wp - (size_t) need + (size_t) i) & fullMask];

            double dv[64] {};
            const int lags = lagHi - lagLo + 1;
            if (lags > 64) return coarse;
            int best = 0;
            for (int k = 0; k < lags; ++k)
            {
                const int lag = lagLo + k;
                double acc = 0.0;
                for (int i = lagHi; i < lagHi + win; ++i)
                {
                    const double d = (double) scratch[(size_t) i] - (double) scratch[(size_t) (i - lag)];
                    acc += d * d;
                }
                dv[k] = acc;
                if (acc < dv[best]) best = k;
            }
            if (best == 0 || best == lags - 1) return coarse;
            const double a = dv[best - 1], b = dv[best], cc = dv[best + 1], den = a - 2.0 * b + cc;
            const double off = den > 1.0e-18 ? clampv (0.5 * (a - cc) / den, -1.0, 1.0) : 0.0;
            return (float) ((double) (lagLo + best) + off);
        }
    };

    /** Onset detector: high-frequency-content energy (first difference squared) over 1 ms, compared with its own peak over
        the 2 to 25 ms before (Masri). A 20 ms mean instead of that peak fires on every sharp glottal pulse of a low voice
        (measured: 24 false onsets in 0.8 s at 60 Hz), the peak does not. Public so it can be tested alone. */
    class TransientDetector
    {
    public:
        void prepare (double sampleRate)
        {
            aFast = 1.0f - (float) std::exp (-1.0 / (0.001 * sampleRate));
            binLen = std::max (1, (int) std::lround (0.001 * sampleRate));
            refractory = (int) std::lround (0.030 * sampleRate);
            reset();
        }
        void reset()
        {
            prev = fast = ref = binMax = 0.0f;
            std::fill (std::begin (bins), std::end (bins), 0.0f);
            binPos = 0;
            binHead = 0;
            cool = 0;
        }
        /** True on the sample an onset is detected (energy ratio > 4 = 12 dB, refractory 30 ms). */
        bool push (float x)
        {
            const float d = x - prev;
            prev = x;
            fast = undenorm (fast + aFast * (d * d - fast));
            binMax = std::max (binMax, fast);
            if (++binPos >= binLen)
            {
                binPos = 0;
                bins[binHead] = binMax;
                binMax = 0.0f;
                binHead = (binHead + 1) % kBins;
                float m = 0.0f; // the two newest bins are left out: the rise of the onset itself must not raise the reference
                for (int k = 2; k < kBins; ++k) m = std::max (m, bins[(binHead - 1 - k + 2 * kBins) % kBins]);
                ref = m;
            }
            if (cool > 0) { --cool; return false; }
            if (fast > 4.0f * ref && fast > 1.0e-8f) { cool = refractory; return true; }
            return false;
        }

    private:
        static constexpr int kBins = 25;
        float aFast = 0.02f, prev = 0.0f, fast = 0.0f, ref = 0.0f, binMax = 0.0f, bins[kBins] {};
        int binLen = 48, binPos = 0, binHead = 0, refractory = 1440, cool = 0;
    };

    /** Tracks the voice period over detector hops: median of the last 3 voiced hops; a value within 6 % of 2x or 0.5x the
        tracked period is ignored unless it repeats for 3 hops (de Cheveigne and Kawahara's octave errors). */
    class PeriodTracker
    {
    public:
        void reset() { n = 0; tracked = 0.0f; octaveRun = 0; }
        /** One detector result per hop; returns the tracked period (0 = unvoiced). */
        float push (bool voiced, float rawPeriod)
        {
            if (! voiced || rawPeriod <= 0.0f) { reset(); return 0.0f; }
            if (tracked > 0.0f && (std::fabs (rawPeriod / (2.0f * tracked) - 1.0f) < 0.06f || std::fabs (rawPeriod / (0.5f * tracked) - 1.0f) < 0.06f))
            {
                if (++octaveRun < 3) return tracked;
                n = 0; // it repeated: believe it
            }
            octaveRun = 0;
            if (n == 3) { v[0] = v[1]; v[1] = v[2]; v[2] = rawPeriod; }
            else v[n++] = rawPeriod;
            tracked = n < 3 ? rawPeriod : std::max (std::min (v[0], v[1]), std::min (std::max (v[0], v[1]), v[2]));
            return tracked;
        }
        float period() const { return tracked; }

    private:
        float v[3] {}, tracked = 0.0f;
        int n = 0, octaveRun = 0;
    };

    struct Mark { double pos; float P; };
    struct Hop { double centre; float P, conf; bool voiced; };

    /** PSOLA look-ahead: 20 ms. The wet path reads the voice this far in the past so grains can be centred on marks. */
    static int lookaheadFor (double sr) { return (int) std::lround (0.020 * sr); }
    /** Envelope FFT size: next power of two >= the look-ahead. */
    static int fftSizeFor (double sr)
    {
        int n = 1;
        while (n < lookaheadFor (sr)) n <<= 1;
        return n;
    }
    /** Total delay of the wet and dry paths: look-ahead plus the formant filter's half length (FFT size / 8). */
    static int latencyFor (double sr) { return lookaheadFor (sr) + fftSizeFor (sr) / 8; }

    /** `maxVoices` is the number of PsolaVoices that will read this core (the grain pools are theirs; nothing here depends on it). */
    void prepare (double sampleRate, int /*maxVoices*/)
    {
        sr = sampleRate;
        lookahead = lookaheadFor (sr);
        envN = fftSizeFor (sr);
        env.prepare (envN, sr);
        frame.assign ((size_t) envN, 0.0f);
        for (auto& h : hist) h.allocate (lookahead + (int) (0.1 * sr) + 64);
        for (int i = 0; i <= 1024; ++i) hann[(size_t) i] = 0.5f * (1.0f + std::cos (kPi * ((float) i / 512.0f - 1.0f)));
        det.prepare (sr);
        tdet.prepare (sr);
        decD = std::max (1, (int) std::lround (sr / 12000.0));
        const float fcd = 0.4f * (float) (sr / decD);
        markLp[0].set (Biquad::Type::lowPass, fcd, 0.707f, 0.0f, sr);
        markLp[1].set (Biquad::Type::lowPass, fcd, 0.707f, 0.0f, sr);
        refSeg.assign ((size_t) (sr / 55.0) + 16, 0.0f);
        bypSm.prepare (sr, 10.0f);
        logPSm.prepare (sr, 5.0f);
        riseLen = 0.002 * sr;
        fallLen = 0.015 * sr;
        holdLen = std::max (0.025 * sr, 1.5 * sr / 55.0 + 0.002 * sr);
        reset();
    }

    void reset()
    {
        for (auto& h : hist) h.reset();
        hopHead = hopCount = 0;
        lastHops = 0;
        det.reset();
        tdet.reset();
        tracker.reset();
        markLp[0].reset();
        markLp[1].reset();
        std::fill (std::begin (decRing), std::end (decRing), 0.0f);
        numOnsets = 0;
        bLast = bvLast = 0.0f;
        now_ = 0.0;
        marks[0] = { 0.0, (float) (0.01 * sr) };
        markHead = 0;
        markCount = 1;
        curP = synP = (float) (0.01 * sr);
    }

    /** One input sample, in this order (as v0.5): history, pitch detector (+ a hop record), onset detector, the decimated
        mark-search copy, analysis marks. `det` is the high-passed mono sum of the undriven input; `vl`, `vr` the voice (DC-free,
        driven) that the grains are cut from. `detectOnsets` false = Robot: only the voicing bypass is used. Call `advance()`
        after the synthesis for this sample. */
    void analyse (float detIn, float vl, float vr, bool detectOnsets)
    {
        hist[0].push (vl);
        hist[1].push (vr);
        det.push (detIn);
        if (det.hopCount() != lastHops) { lastHops = det.hopCount(); recordHop(); }
        if (tdet.push (detIn) && detectOnsets) addOnset (now_);

        // decimated, low-passed mono copy for the coarse mark search
        {
            const float lp = markLp[1].process (markLp[0].process (0.5f * (vl + vr)));
            if (((long) now_) % decD == 0) decRing[(size_t) ((((long) now_) / decD) & (kDecSize - 1))] = lp;
        }

        // analysis marks, one every tracked period, each moved to the best waveform match (voiced only)
        updateMarks();
    }
    void advance() { now_ += 1.0; }

    /** Works out the shared period state (call every 32 samples): `period()` is the output spacing P, `voicedNow()` whether the
        voice is voiced at the input time being synthesised, and the bypass and period smoothers' targets. */
    void updateTargets()
    {
        const float minP = (float) (sr / 1100.0), maxP = (float) (sr / 55.0);
        // Marks follow the newest detector result; synthesis follows the result for the input time it is producing now.
        curP = tracker.period() > 0.0f ? clampv (tracker.period(), minP, maxP) : (float) (0.01 * sr);
        bool voiced = tracker.period() > 0.0f;
        float P = curP, unvoicedW = 1.0f;
        if (const Hop* h = hopNear (now_ - (double) lookahead))
        {
            voiced = h->voiced;
            P = voiced ? clampv (h->P, minP, maxP) : (float) (0.01 * sr);
            if (voiced && tracker.period() > 0.0f)
                if (const float mp = markPeriodAt (now_ - (double) lookahead + (double) synP, P); mp > 0.0f) P = clampv (mp, minP, maxP);
            const float x = clampv ((h->conf - 0.6f) / 0.25f, 0.0f, 1.0f);
            unvoicedW = h->voiced ? 1.0f - x * x * (3.0f - 2.0f * x) : 1.0f; // 1 - smoothstep (0.6, 0.85, confidence)
        }
        synP = P;
        voicedNow_ = voiced;
        bypSm.setTarget (unvoicedW);
        logPSm.setTarget (std::log2 (P));
    }
    /** First parameter set / reset: jump the smoothers to their targets. */
    void snapTargets()
    {
        bypSm.snap (bypSm.getTarget());
        logPSm.snap (logPSm.getTarget());
    }

    /** The output period (spacing of grains) after the latest `updateTargets()`, in samples. */
    float period() const { return synP; }
    bool voicedNow() const { return voicedNow_; }
    /** Next smoothed output period (samples), once per sample. */
    float nextPeriod() { return std::exp2 (logPSm.next()); }
    /** Once per sample: the unvoiced and transient bypass weight 0..1 (1 = the wet path is the delayed input). Robot ignores onsets. */
    float advanceBypass (bool robot)
    {
        float bv = bypSm.next();
        if (std::fabs (bv - bypSm.getTarget()) < 1.0e-5f) { bypSm.snap (bypSm.getTarget()); bv = bypSm.getTarget(); }
        const float bt = robot ? 0.0f : transientWeight (now_ - (double) lookahead);
        bvLast = bv;
        bLast = std::max (bv, bt);
        return bLast;
    }
    float bypassWeight() const { return bLast; }
    /** The voicing part of the bypass weight alone (no transient hold), as of the last `advanceBypass`. */
    float voicingBypass() const { return bvLast; }
    /** The voicing weight before its 10 ms smoother: 1 = the hop at the output instant is unvoiced (as of the last `updateTargets`). */
    float voicingTarget() const { return bypSm.getTarget(); }
    float trackedPeriod() const { return tracker.period(); }

    /** Number of detector hops recorded since reset (changes when `newestHop()` is a new record) and the newest record (null before the first). */
    unsigned long hopSerial() const { return lastHops; }
    const Hop* newestHop() const { return hopCount > 0 ? &hops[hopHead] : nullptr; }

    const Hop* hopNear (double t) const
    {
        const Hop* best = nullptr;
        double bestD = 1.0e30;
        for (int k = 0; k < hopCount; ++k)
        {
            const Hop& h = hops[(hopHead - k + kHopRing) % kHopRing];
            const double d = std::fabs (h.centre - t);
            if (d < bestD) { bestD = d; best = &h; }
        }
        return best;
    }

    /** Envelope of the mono voice centred on the input time being filtered (now - look-ahead). False when that frame is silent
        (nothing analysed). The result is `envelope()`. */
    bool analyseEnvelope()
    {
        // frame sample i sits at input time (now - lookahead) - envN / 2 + i; envN / 2 <= lookahead keeps it inside hist
        float peakAbs = 0.0f;
        for (int i = 0; i < envN; ++i)
        {
            const int delay = lookahead + envN / 2 - i + 1;
            const float v = 0.5f * (hist[0].read (delay) + hist[1].read (delay));
            frame[(size_t) i] = v;
            peakAbs = std::max (peakAbs, std::fabs (v));
        }
        if (peakAbs < 1.0e-6f) return false;
        float period = 0.0f;
        if (const Hop* h = hopNear (now_ - (double) lookahead))
            if (h->voiced) period = clampv (h->P, (float) (sr / 1100.0), (float) (sr / 55.0));
        env.analyse (frame.data(), period);
        return true;
    }
    const SpectralEnvelope& envelope() const { return env; }

    double now() const { return now_; }
    int lookaheadSamples() const { return lookahead; }
    double sampleRate() const { return sr; }
    /** Voice history of channel ch (0 or 1), delay >= 1 = before the newest sample. */
    float read (int ch, int delay) const { return hist[ch].read (delay); }
    float readFrac (int ch, float delay) const { return hist[ch].readFrac (delay); }

private:
    static constexpr int kHopRing = 64, kDecSize = 1024, kMaxOnsets = 8;
    double sr = 44100.0, now_ = 0.0;
    int lookahead = lookaheadFor (44100.0), envN = fftSizeFor (44100.0), decD = 4;
    DelayLine hist[2];
    SpectralEnvelope env;
    std::vector<float> frame;
    PitchDetector det;
    TransientDetector tdet;
    PeriodTracker tracker;
    Smoothed bypSm, logPSm;
    Biquad markLp[2];
    float decRing[kDecSize] {};
    std::vector<float> refSeg;
    double onsets[kMaxOnsets] {};
    int numOnsets = 0;
    double riseLen = 96.0, fallLen = 720.0, holdLen = 1400.0;
    float bLast = 0.0f, bvLast = 0.0f;
    std::vector<float> hann = std::vector<float> (1025, 0.0f);
    Mark marks[kMaxMarks];
    int markHead = 0, markCount = 0;
    float curP = 480.0f, synP = 480.0f;
    bool voicedNow_ = false;
    Hop hops[kHopRing];
    int hopHead = 0, hopCount = 0;
    unsigned long lastHops = 0;

    void addMark (double pos, float period)
    {
        markHead = (markHead + 1) % kMaxMarks;
        marks[markHead] = { pos, period };
        markCount = std::min (markCount + 1, kMaxMarks);
    }

    void recordHop()
    {
        hopHead = (hopHead + 1) % kHopRing;
        const float tracked = tracker.push (det.voiced(), det.periodSamples());
        hops[hopHead] = { now_ - (double) det.windowCentreLag(), tracked, det.confidence(), tracked > 0.0f };
        hopCount = std::min (hopCount + 1, kHopRing);
    }

    void addOnset (double t)
    {
        if (numOnsets == kMaxOnsets) { for (int i = 1; i < kMaxOnsets; ++i) onsets[i - 1] = onsets[i]; --numOnsets; }
        onsets[numOnsets++] = t;
    }

    /** Transient bypass weight at output time tOut: 0 -> 1 over riseLen ending at the onset (possible because the output
        lags the input by the look-ahead), 1 until holdLen after it, then 1 -> 0 over fallLen. Raised-cosine edges, no steps. */
    float transientWeight (double tOut)
    {
        float w = 0.0f;
        int k = 0;
        for (int i = 0; i < numOnsets; ++i)
        {
            const double dt = tOut - onsets[i];
            if (dt > holdLen + fallLen) continue; // finished: dropped
            onsets[k++] = onsets[i];
            double v;
            if (dt < -riseLen) continue;
            else if (dt < 0.0) v = 0.5 - 0.5 * std::cos (kPi * (dt + riseLen) / riseLen);
            else if (dt <= holdLen) v = 1.0;
            else v = 0.5 + 0.5 * std::cos (kPi * (dt - holdLen) / fallLen);
            w = std::max (w, (float) v);
        }
        numOnsets = k;
        return w;
    }

    /** Next analysis marks. Voiced: the predicted position last + P is moved within +-P/4 to the best waveform match; the
        search needs the signal one period beyond the candidate, so marks are made 2.25 P after the previous one. */
    void updateMarks()
    {
        const bool aligned = tracker.period() > 0.0f;
        for (int guard = 0; guard < 4; ++guard)
        {
            const double last = marks[markHead].pos;
            if (! aligned)
            {
                if (now_ < last + (double) curP) break;
                addMark (last + (double) curP, curP);
                continue;
            }
            if (now_ - last > 6.0 * (double) curP) { addMark (now_ - 3.0 * (double) curP, curP); continue; } // long gap: restart
            if (now_ < last + 2.25 * (double) curP + (double) (decD + 2)) break;
            addMark (alignMark (last + (double) curP, curP, last), curP);
        }
    }

    /** Position within pred +- P/4 whose following period best matches (normalised cross-correlation) the period following
        `last`. Coarse on the decimated copy, then +-D samples at the full rate with a parabolic peak. At most P/2 lags
        of P samples, all inside the recorded history and 2 or more samples before now_. */
    double alignMark (double pred, float P, double last)
    {
        const long nowI = (long) now_;
        const int D = decD, Pi = (int) std::lround (P), quarter = std::max (1, Pi / 4), Pd = std::max (4, Pi / D);
        if (Pi >= (int) refSeg.size()) return pred;
        const long idxMax = nowI / D;
        const long R = (long) std::lround (last / D);
        const long k0 = (long) std::lround ((pred - quarter) / (double) D);
        const long k1 = std::min ((long) std::lround ((pred + quarter) / (double) D), idxMax - 1 - Pd);
        if (k1 < k0 || R < idxMax - kDecSize + 1 || k0 < idxMax - kDecSize + 1) return pred;
        auto dec = [&] (long j) { return decRing[(size_t) (j & (kDecSize - 1))]; };

        double refE = 1.0e-20;
        for (int i = 0; i < Pd; ++i) refE += (double) dec (R + i) * dec (R + i);
        long bestK = k0;
        double bestV = -1.0e30;
        for (long k = k0; k <= k1; ++k)
        {
            double ab = 0.0, bb = 1.0e-20;
            for (int i = 0; i < Pd; ++i) { const double y = dec (k + i); ab += y * dec (R + i); bb += y * y; }
            const double v = ab / std::sqrt (refE * bb);
            if (v > bestV) { bestV = v; bestK = k; }
        }
        if (bestV < 0.05) return pred; // nothing to match

        // fine: reference period at the exact (fractional) previous mark, candidates at integer positions
        double refFine = 1.0e-20;
        for (int i = 0; i < Pi; ++i)
        {
            const float d = (float) (now_ - (last + (double) i) + 1.0);
            const float v = 0.5f * (hist[0].readFrac (d) + hist[1].readFrac (d));
            refSeg[(size_t) i] = v;
            refFine += (double) v * v;
        }
        double sc[2 * 64 + 1] {};
        const int span = std::min (D, 64);
        const long c0 = bestK * D;
        int bestI = span;
        double best = -1.0e30;
        for (int j = -span; j <= span; ++j)
        {
            const long c = c0 + j;
            double ab = 0.0, bb = 1.0e-20;
            if (c + Pi <= nowI - 1)
                for (int i = 0; i < Pi; ++i)
                {
                    const int d = (int) (nowI - (c + i) + 1);
                    const double y = 0.5 * ((double) hist[0].read (d) + (double) hist[1].read (d));
                    ab += y * (double) refSeg[(size_t) i];
                    bb += y * y;
                }
            sc[j + span] = ab / std::sqrt (refFine * bb);
            if (sc[j + span] > best) { best = sc[j + span]; bestI = j + span; }
        }
        double off = 0.0;
        if (bestI > 0 && bestI < 2 * span)
        {
            const double a = sc[bestI - 1], b = sc[bestI], c = sc[bestI + 1], den = a - 2.0 * b + c;
            if (den < -1.0e-12) off = clampv (0.5 * (a - c) / den, -0.5, 0.5);
        }
        return clampv ((double) (c0 + bestI - span) + off, pred - (double) quarter, pred + (double) quarter);
    }

    /** Local period at input time t from the spacing of the aligned marks (each spacing sits at the middle of its two marks,
        linear in between). The marks are made 1.25 P after their position, so this sees the period at t without the detector's
        window lag. Returns 0 when there are fewer than 2 marks or the spacing is not within 12 % of `reference`. */
    float markPeriodAt (double t, float reference) const
    {
        if (markCount < 2) return 0.0f;
        double prevMid = 0.0, prevSp = 0.0, value = -1.0;
        for (int k = 0; k < markCount - 1; ++k) // newest first
        {
            const Mark& b = marks[(markHead - k + kMaxMarks) % kMaxMarks];
            const Mark& a = marks[(markHead - k - 1 + kMaxMarks) % kMaxMarks];
            const double mid = 0.5 * (a.pos + b.pos), sp = b.pos - a.pos;
            if (t >= mid) { value = k == 0 ? sp : prevSp + (sp - prevSp) * (t - mid) / std::max (1.0e-9, prevMid - mid); break; }
            prevMid = mid;
            prevSp = sp;
            value = sp;
        }
        return std::fabs (value / (double) reference - 1.0) < 0.12 ? (float) value : 0.0f;
    }
};

/** One PSOLA synthesis voice on a VoiceCore: its own grain pool, synthesis clock and period / read-speed smoothers. The marks,
    the voice history and the bypass weight stay in the core, so any number of voices share one analysis. */
class PsolaVoice
{
public:
    static constexpr int kMaxGrains = 20;

    void prepare (double sr, const VoiceCore&)
    {
        logHSm.prepare (sr, 2.0f); // the period now comes from the marks, which lead the detector; a slower smoother lags vibrato
        logFSm.prepare (sr, 20.0f);
        dropped_ = 0;
    }
    /** Forgets the grains (the smoothers keep their values). */
    void reset() { numGrains = 0; alive = false; nextSynth = 0.0; lastS = -1.0e18; }
    /** Starts running at output time tOut. */
    void start (double tOut) { alive = true; numGrains = 0; nextSynth = tOut; lastS = -1.0e18; }
    void stop() { alive = false; numGrains = 0; }
    /** Output spacing H = P / ratio and grain read speed f (both as log2). With `snap` the smoothers jump there. */
    void setTargets (float logH, float logF, bool snap)
    {
        logHSm.setTarget (logH);
        logFSm.setTarget (logF);
        if (snap) { logHSm.snap (logH); logFSm.snap (logF); }
    }
    void snapToTargets() { setTargets (logHSm.getTarget(), logFSm.getTarget(), true); }
    int droppedGrains() const { return dropped_; }

    bool alive = false;       // running (its grains and clock are valid)
    bool ratioIsOne = true;   // mark-locked synthesis (one grain per analysis mark)

    /** One sample of this voice (stereo, the history's channels): schedules grains at its output spacing, then sums the ones
        that overlap tOut. `Pout` is the core's `nextPeriod()` of this sample. */
    /** One sample of one voice: schedules its grains at its output spacing, then sums the ones that overlap tOut. */
    void synthesise (const VoiceCore& c, double tOut, float Pout, float& accL, float& accR)
    {
        const float f = std::exp2 (logFSm.next()), H = std::exp2 (logHSm.next());
        const float L = Pout / f;
        if (ratioIsOne)
        {
            // Mark-locked synthesis: one grain per mark, centred on it, so the delay is exactly the look-ahead.
            for (int guard = 0; guard < 4; ++guard)
            {
                int idx = -1;
                for (int k = c.markCount - 1; k >= 0; --k)
                {
                    const int j = (c.markHead - k + VoiceCore::kMaxMarks) % VoiceCore::kMaxMarks;
                    if (c.marks[j].pos > lastS + 1.0e-6 && c.marks[j].pos >= tOut - (double) L) { idx = j; break; }
                }
                if (idx < 0 || tOut < c.marks[idx].pos - (double) L) break;
                spawn (c, c.marks[idx].pos, L, f, idx);
                nextSynth = std::max (nextSynth, c.marks[idx].pos + (double) H);
            }
        }
        // also the fallback when a mark of a low voice is not ready in time: a grain from the nearest usable mark
        for (int guard = 0; guard < 4 && tOut >= nextSynth - (double) L; ++guard)
        {
            spawn (c, nextSynth, L, f, -1);
            nextSynth += (double) H;
        }

        float sumW = 0.0f;
        accL = accR = 0.0f;
        for (int gi = 0; gi < numGrains;)
        {
            const Grain& g = grains[gi];
            const double dt = tOut - g.centreOut;
            const float u = (float) dt * g.invL;
            if (u >= 1.0f) { grains[gi] = grains[--numGrains]; continue; }
            if (u > -1.0f)
            {
                const float pos = (u + 1.0f) * 512.0f;
                const int k = (int) pos;
                const float w = c.hann[(size_t) k] + (c.hann[(size_t) k + 1] - c.hann[(size_t) k]) * (pos - (float) k);
                const float delay = (float) (c.now_ - (g.centreIn + dt * (double) g.f) + 1.0);
                accL += w * c.hist[0].readFrac (delay);
                accR += w * c.hist[1].readFrac (delay);
                sumW += w;
            }
            ++gi;
        }
        if (sumW > 1.0f) { const float inv = 1.0f / sumW; accL *= inv; accR *= inv; } // exact overlap normalisation, never a boost
    }

    /** Starts a grain centred on output time s. `lockedMark` >= 0 forces that mark (mark-locked synthesis); otherwise the mark
        nearest s among those whose whole read range is already recorded, else the oldest. */
    void spawn (const VoiceCore& c, double s, float L, float f, int lockedMark)
    {
        lastS = s;
        if (numGrains >= kMaxGrains) { ++dropped_; return; }
        int idx = lockedMark;
        if (idx < 0)
        {
            const double limit = std::min (c.now_, s + (double) c.lookahead - (double) L * std::fabs (1.0 - (double) f) - 2.0);
            idx = (c.markHead - (c.markCount - 1) + VoiceCore::kMaxMarks) % VoiceCore::kMaxMarks; // oldest, used if none qualifies
            double bestD = 1.0e30;
            for (int k = 0; k < c.markCount; ++k)
            {
                const int j = (c.markHead - k + VoiceCore::kMaxMarks) % VoiceCore::kMaxMarks;
                if (c.marks[j].pos > limit) continue;
                const double d = std::fabs (c.marks[j].pos - s);
                if (d < bestD) { bestD = d; idx = j; }
            }
        }
        const VoiceCore::Mark& a = c.marks[idx];
        grains[numGrains++] = { s, a.pos, 1.0f / L, f };
    }

private:
    struct Grain { double centreOut, centreIn; float invL, f; };
    Smoothed logHSm, logFSm;
    Grain grains[kMaxGrains];
    int numGrains = 0, dropped_ = 0;
    double nextSynth = 0.0, lastS = -1.0e18;
};
} // namespace ptfx
