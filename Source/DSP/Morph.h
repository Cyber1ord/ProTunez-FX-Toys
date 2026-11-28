// ProTunez FX Toys — Voice Morph engine (monophonic voice pitch / formant / quantize / robot).
// Pure C++ (no JUCE). Pitch is changed by causal TD-PSOLA: 2-period Hann grains cut from the voice
// and laid down again at the new spacing. With Link off, Formant is a separate stage: the cepstral true envelope of the
// voice (Envelope.h) is warped by 2^(Formant/12) and applied as a linear-phase FIR; with Link on, grains are read faster
// or slower ("a sample speeding up").
#pragma once

#include "Analog.h"
#include "Common.h"
#include "Envelope.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

namespace ptfx
{
class Morph : public Effect
{
public:
    enum class Mode { transpose = 0, quantize, robot };
    enum class Scale { chromatic = 0, major, minor, pentatonic, blues, wholeTone };
    static constexpr int kNumScales = 6;
    static constexpr int kRobotRootNote = 72;    // C5, one octave above middle C: the Robot note at Pitch 0
    static constexpr int kMidiIntervalRoot = 60; // middle C = "no shift" for MIDI intervals
    static constexpr int kMaxGrains = 20;
    static constexpr float kMaxRatio = 4.0f;     // shifts are clamped to 0.25..4 (+-24 st)

    struct Params
    {
        float pitch = 0.0f;   // semitones -12..12
        float formant = 0.0f; // semitones -12..12
        bool link = false;
        Mode mode = Mode::transpose;
        int key = 0;          // 0 = C .. 11 = B
        Scale scale = Scale::chromatic;
        float drive = 0.0f;   // 0..1
        float mix = 1.0f;     // 0..1
        bool midi = false;    // MIDI notes control the pitch
    };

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

    void setParams (const Params& np)
    {
        p = np;
        driveSm.setTarget (p.drive);
        mixSm.setTarget (p.mix);
        if (firstParams)
        {
            driveSm.snap (p.drive);
            mixSm.snap (p.mix);
            snapPending = true;
            firstParams = false;
        }
        tick = 0; // recompute the targets at the next sample
    }

    void prepare (double sampleRate, int /*maxBlockSize*/) override
    {
        sr = sampleRate;
        lookahead = lookaheadFor (sr);
        envN = fftSizeFor (sr);
        firDelay = envN / 8;
        env.prepare (envN, sr);
        fir.prepare (sr, envN);
        frame.assign ((size_t) envN, 0.0f);
        for (auto& h : hist) h.allocate (lookahead + (int) (0.1 * sr) + 64);
        for (auto& d : dryLine) d.allocate (lookahead + firDelay + 8);
        for (auto& f : dcIn) f.setCutoff (10.0f, sr);
        detHP.setCutoff (10.0f, sr);
        for (auto& t : tube)
        {
            t.prepare (sr);
            t.setDrive (1.0f);
            t.setBias (0.1f);
            t.setBiasShift (0.3f);
            t.setSag (0.2f);
            t.setCurve (0.0f, 0.8f);
        }
        {
            const float h = 1.0e-3f;
            const float slope = (tube[0].curve (0.1f + h) - tube[0].curve (0.1f - h)) / (2.0f * h);
            tubeNorm = 1.0f / std::max (0.05f, slope);
        }
        driveSm.prepare (sr, 20.0f);
        mixSm.prepare (sr, 20.0f);
        idSm.prepare (sr, 30.0f);
        logHSm.prepare (sr, 5.0f);
        logFSm.prepare (sr, 20.0f);
        logASm.prepare (sr, 20.0f);

        for (int i = 0; i <= 1024; ++i) hann[(size_t) i] = 0.5f * (1.0f + std::cos (kPi * ((float) i / 512.0f - 1.0f)));
        det.prepare (sr);
        dropped = 0;
        firstParams = true;
        reset();
    }

    /** Keeps held MIDI notes (the keys are still down when the user switches effects). */
    void reset() override
    {
        for (auto& h : hist) h.reset();
        for (auto& d : dryLine) d.reset();
        fir.reset();
        sinceDesign = 0;
        hopHead = hopCount = 0;
        lastHops = 0;
        lastS = -1.0e18;
        for (auto& f : dcIn) f.reset();
        detHP.reset();
        for (auto& t : tube) t.reset();
        det.reset();
        numGrains = 0;
        now = 0.0;
        nextSynth = 0.0;
        marks[0] = { 0.0, (float) (0.01 * sr) };
        markHead = 0;
        markCount = 1;
        curP = synP = (float) (0.01 * sr);
        ratioIsOne = true;
        driveSm.snap (p.drive);
        mixSm.snap (p.mix);
        snapPending = true;
        updateTargets();
    }

    void process (float* left, float* right, int n) override
    {
        for (int i = 0; i < n; ++i)
        {
            if ((tick++ & 31) == 0) updateTargets();

            const float xl = left[i], xr = right[i];

            // 1. tube drive (skipped, exactly, when off)
            float d = driveSm.next();
            if (p.drive <= 0.0f && d < 1.0e-4f) { driveSm.snap (0.0f); d = 0.0f; }
            float ul = xl, ur = xr;
            if (d > 0.0f)
            {
                const float pre = dbToGain (24.0f * d), post = tubeNorm * dbToGain (-24.0f * kDriveExponent * d);
                ul = tube[0].process (xl * pre) * post;
                ur = tube[1].process (xr * pre) * post;
            }

            // 2. DC removal, history, pitch detector (listens to the undriven input)
            const float vl = dcIn[0].process (ul), vr = dcIn[1].process (ur);
            dryLine[0].push (xl); // raw input for Mix, delayed by latency() below
            dryLine[1].push (xr);
            hist[0].push (vl);
            hist[1].push (vr);
            det.push (detHP.process (0.5f * (xl + xr)));
            if (det.hopCount() != lastHops) { lastHops = det.hopCount(); recordHop(); }

            // 3. analysis marks, one every detected period
            while (now >= marks[markHead].pos + (double) curP) addMark (marks[markHead].pos + (double) curP, curP);

            // 4. synthesis: schedule grains at the output spacing
            const float f = std::exp2 (logFSm.next()), H = std::exp2 (logHSm.next());
            const float L = synP / f;
            const double tOut = now - (double) lookahead; // the output time being produced; its input time is the same number
            if (ratioIsOne)
            {
                // Mark-locked synthesis: one grain per mark, centred on it, so the delay is exactly the look-ahead.
                for (int guard = 0; guard < 4; ++guard)
                {
                    int idx = -1;
                    for (int k = markCount - 1; k >= 0; --k)
                    {
                        const int j = (markHead - k + kMaxMarks) % kMaxMarks;
                        if (marks[j].pos > lastS + 1.0e-6 && marks[j].pos >= tOut - (double) L) { idx = j; break; }
                    }
                    if (idx < 0 || tOut < marks[idx].pos - (double) L) break;
                    spawn (marks[idx].pos, L, f, H, idx);
                    nextSynth = std::max (nextSynth, marks[idx].pos + (double) H);
                }
            }
            else
                for (int guard = 0; guard < 4 && tOut >= nextSynth - (double) L; ++guard)
                {
                    spawn (nextSynth, L, f, H, -1);
                    nextSynth += (double) H;
                }

            float accL = 0.0f, accR = 0.0f;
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
                    const float w = (hann[(size_t) k] + (hann[(size_t) k + 1] - hann[(size_t) k]) * (pos - (float) k)) * g.g;
                    const float delay = (float) (now - (g.centreIn + dt * (double) g.f) + 1.0);
                    accL += w * hist[0].readFrac (delay);
                    accR += w * hist[1].readFrac (delay);
                }
                ++gi;
            }

            // 5. identity cross-fade and mix
            float idW = idSm.next();
            const float idT = idSm.getTarget();
            if (std::fabs (idW - idT) < 1.0e-4f) { idSm.snap (idT); idW = idT; }
            float m = mixSm.next();
            if (p.mix <= 0.0f && m < 1.0e-4f) { mixSm.snap (0.0f); m = 0.0f; }

            const float idL = hist[0].read (lookahead + 1), idR = hist[1].read (lookahead + 1);
            // 6. formant stage: the envelope filter (an exact delay of firDelay samples when Formant is 0)
            const float alpha = std::exp2 (logASm.next());
            if (std::fabs (logASm.get() - logASm.getTarget()) < 1.0e-4f) logASm.snap (logASm.getTarget());
            if (++sinceDesign >= envN / 4) { sinceDesign = 0; designFormant (alpha); }
            fir.tick();
            const float wetL = fir.process (0, idW * idL + (1.0f - idW) * accL);
            const float wetR = fir.process (1, idW * idR + (1.0f - idW) * accR);
            const float dryL = dryLine[0].read (lookahead + firDelay + 1), dryR = dryLine[1].read (lookahead + firDelay + 1);
            left[i] = dryL + m * (wetL - dryL);
            right[i] = dryR + m * (wetR - dryR);
            now += 1.0;
        }
    }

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
    int latency() const override { return lookahead + firDelay; }

    void noteOn (int note)
    {
        removeNote (note);
        if (numNotes == kMaxNotes) { for (int i = 1; i < kMaxNotes; ++i) notes[i - 1] = notes[i]; --numNotes; }
        notes[numNotes++] = note;
        publishNote();
    }
    void noteOff (int note) { removeNote (note); publishNote(); }
    void allNotesOff() { numNotes = 0; publishNote(); }
    int currentNote() const { return heldNote.load (std::memory_order_relaxed); }
    int droppedGrains() const { return dropped; }

    /** Nearest note (MIDI number) of the scale in the key; ties go up. */
    static int snapToScale (float midi, int key, Scale scale)
    {
        static constexpr unsigned masks[kNumScales] = {
            0xFFFu,
            (1u << 0) | (1u << 2) | (1u << 4) | (1u << 5) | (1u << 7) | (1u << 9) | (1u << 11),
            (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) | (1u << 7) | (1u << 8) | (1u << 10),
            (1u << 0) | (1u << 2) | (1u << 4) | (1u << 7) | (1u << 9),
            (1u << 0) | (1u << 3) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 10),
            (1u << 0) | (1u << 2) | (1u << 4) | (1u << 6) | (1u << 8) | (1u << 10) };
        const unsigned mask = masks[clampv ((int) scale, 0, kNumScales - 1)];
        const int base = (int) std::floor (midi);
        int best = base;
        float bestD = 1.0e9f;
        for (int n = base - 6; n <= base + 7; ++n)
        {
            const int pc = (((n - key) % 12) + 12) % 12;
            if (! (mask & (1u << pc))) continue;
            const float dist = std::fabs ((float) n - midi);
            if (dist <= bestD) { bestD = dist; best = n; } // ascending: ties go up
        }
        return best;
    }

    static const char* scaleName (int i)
    {
        static constexpr const char* names[kNumScales] = { "Chromatic", "Major", "Minor", "Pentatonic", "Blues", "Whole tone" };
        return names[clampv (i, 0, kNumScales - 1)];
    }

private:
    static constexpr float kDriveExponent = 0.7f;
    static constexpr int kMaxNotes = 16, kMaxMarks = 64;

    struct Mark { double pos; float P; };
    struct Hop { double centre; float P, conf; bool voiced; };
    struct Grain { double centreOut, centreIn; float invL, f, g; };

    Params p;
    double sr = 44100.0;
    int lookahead = lookaheadFor (44100.0), firDelay = fftSizeFor (44100.0) / 8;
    DelayLine hist[2], dryLine[2];
    SpectralEnvelope env;
    FormantFilter fir;
    std::vector<float> frame;
    int envN = fftSizeFor (44100.0), sinceDesign = 0;
    OnePoleHP dcIn[2], detHP;
    TubeStage tube[2];
    float tubeNorm = 1.0f;
    PitchDetector det;
    Smoothed driveSm, mixSm, idSm, logHSm, logFSm, logASm;
    std::vector<float> hann = std::vector<float> (1025, 0.0f);
    Mark marks[kMaxMarks];
    int markHead = 0, markCount = 0;
    Grain grains[kMaxGrains];
    int numGrains = 0, dropped = 0, tick = 0;
    double now = 0.0, nextSynth = 0.0;
    float curP = 480.0f, synP = 480.0f;
    bool ratioIsOne = true;
    static constexpr int kHopRing = 64;
    Hop hops[kHopRing];
    int hopHead = 0, hopCount = 0;
    unsigned long lastHops = 0;
    double lastS = -1.0e18;
    bool firstParams = true, snapPending = true;
    int notes[kMaxNotes] {};
    int numNotes = 0;
    std::atomic<int> heldNote { -1 };

    void removeNote (int note)
    {
        int k = 0;
        for (int i = 0; i < numNotes; ++i)
            if (notes[i] != note) notes[k++] = notes[i];
        numNotes = k;
    }
    void publishNote() { heldNote.store (numNotes > 0 ? notes[numNotes - 1] : -1, std::memory_order_relaxed); }

    void addMark (double pos, float period)
    {
        markHead = (markHead + 1) % kMaxMarks;
        marks[markHead] = { pos, period };
        markCount = std::min (markCount + 1, kMaxMarks);
    }

    void recordHop()
    {
        hopHead = (hopHead + 1) % kHopRing;
        hops[hopHead] = { now - (double) det.windowCentreLag(), det.periodSamples(), det.confidence(), det.voiced() };
        hopCount = std::min (hopCount + 1, kHopRing);
    }

    /** The detector result whose analysis window was centred nearest to input time t (null before the first hop). */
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

    /** Starts a grain centred on output time s. `lockedMark` >= 0 forces that mark (mark-locked synthesis); otherwise the mark
        nearest s among those whose whole read range is already recorded, else the oldest. */
    void spawn (double s, float L, float f, float H, int lockedMark)
    {
        lastS = s;
        if (numGrains >= kMaxGrains) { ++dropped; return; }
        int idx = lockedMark;
        if (idx < 0)
        {
            const double limit = std::min (now, s + (double) lookahead - (double) L * std::fabs (1.0 - (double) f) - 2.0);
            idx = (markHead - (markCount - 1) + kMaxMarks) % kMaxMarks; // oldest, used if none qualifies
            double bestD = 1.0e30;
            for (int k = 0; k < markCount; ++k)
            {
                const int j = (markHead - k + kMaxMarks) % kMaxMarks;
                if (marks[j].pos > limit) continue;
                const double d = std::fabs (marks[j].pos - s);
                if (d < bestD) { bestD = d; idx = j; }
            }
        }
        const Mark& a = marks[idx];
        grains[numGrains++] = { s, a.pos, 1.0f / L, f, std::min (1.0f, f * H / std::max (1.0f, a.P)) };
    }

    /** Once per hop: envelope of the mono voice centred on the input time being filtered (now - look-ahead), then the next
        filter set. Skipped (exact delay) when alpha is 1 or the frame is silent. */
    void designFormant (float alpha)
    {
        if (std::fabs (alpha - 1.0f) < 1.0e-4f) { fir.design (env, 1.0f); return; }
        // frame sample i sits at input time (now - lookahead) - envN / 2 + i; envN / 2 <= lookahead keeps it inside hist
        float peakAbs = 0.0f;
        for (int i = 0; i < envN; ++i)
        {
            const int delay = lookahead + envN / 2 - i + 1;
            const float v = 0.5f * (hist[0].read (delay) + hist[1].read (delay));
            frame[(size_t) i] = v;
            peakAbs = std::max (peakAbs, std::fabs (v));
        }
        if (peakAbs < 1.0e-6f) { fir.design (env, 1.0f); return; }
        float period = 0.0f;
        if (const Hop* h = hopNear (now - (double) lookahead))
            if (h->voiced) period = clampv (h->P, (float) (sr / 1100.0), (float) (sr / 55.0));
        env.analyse (frame.data(), period);
        fir.design (env, alpha);
    }

    /** Works out the output period (spacing of grains) and read speed from the voice and the settings. */
    void updateTargets()
    {
        const float minP = (float) (sr / 1100.0), maxP = (float) (sr / 55.0);
        // Marks follow the newest detector result; synthesis follows the result for the input time it is producing now.
        curP = det.voiced() ? clampv (det.periodSamples(), minP, maxP) : (float) (0.01 * sr);
        bool voiced = det.voiced();
        float P = curP;
        if (const Hop* h = hopNear (now - (double) lookahead))
        {
            voiced = h->voiced;
            P = voiced ? clampv (h->P, minP, maxP) : (float) (0.01 * sr);
        }
        synP = P;

        const int note = currentNote();
        const bool useMidi = p.midi && note >= 0;
        const float semis = (useMidi && p.mode != Mode::robot) ? (float) clampv (note - kMidiIntervalRoot, -24, 24) : p.pitch;

        float ratio;
        if (! voiced)
            ratio = p.mode == Mode::robot ? 1.0f : std::exp2 (semis / 12.0f);
        else if (p.mode == Mode::transpose)
            ratio = std::exp2 (semis / 12.0f);
        else
        {
            float hz;
            if (p.mode == Mode::quantize)
            {
                const float midi = 69.0f + 12.0f * std::log2 ((float) sr / (440.0f * P));
                hz = midiToHz ((float) snapToScale (midi + semis, p.key, p.scale));
            }
            else
                hz = midiToHz (useMidi ? (float) note : (float) kRobotRootNote + p.pitch);
            ratio = P * hz / (float) sr;
        }
        ratio = clampv (ratio, 1.0f / kMaxRatio, kMaxRatio);
        ratioIsOne = std::fabs (ratio - 1.0f) < 1.0e-6f;

        const float formantEff = p.link ? 12.0f * std::log2 (ratio) : p.formant;
        // Link on: grains are read at the pitch ratio. Link off: grains keep the envelope (f = 1) and the envelope stage moves it.
        const float f = p.link ? clampv (std::exp2 (formantEff / 12.0f), 0.25f, 4.0f) : 1.0f;
        const float alpha = p.link ? 1.0f : clampv (std::exp2 (p.formant / 12.0f), 0.5f, 2.0f);
        // Formant alone no longer leaves the identity path: the envelope stage does it (Ruling A2).
        const bool identity = p.mode == Mode::transpose && std::fabs (semis) < 0.005f;

        logHSm.setTarget (std::log2 (P / ratio));
        logFSm.setTarget (std::log2 (f));
        logASm.setTarget (std::log2 (alpha));
        idSm.setTarget (identity ? 1.0f : 0.0f);
        if (snapPending)
        {
            logHSm.snap (logHSm.getTarget());
            logFSm.snap (logFSm.getTarget());
            logASm.snap (logASm.getTarget());
            idSm.snap (idSm.getTarget());
            snapPending = false;
        }
    }

    static float midiToHz (float note) { return 440.0f * std::exp2 ((note - 69.0f) / 12.0f); }
};
} // namespace ptfx
