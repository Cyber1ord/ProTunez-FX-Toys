// ProTunez FX Toys — Voice Morph engine (monophonic voice pitch / formant / quantize / robot).
// Pure C++ (no JUCE). Pitch is changed by causal TD-PSOLA: 2-period Hann grains cut from the voice
// and laid down again at the new spacing. Analysis marks are aligned by waveform similarity (the cross-correlation idea of
// WSOLA, Verhelst and Roelands 1993); unvoiced sounds and attacks bypass PSOLA to the delayed input. With Link off, Formant is a separate stage: the cepstral true envelope of the
// voice (Envelope.h) is warped by 2^(Formant/12) and applied as a linear-phase FIR; with Link on, grains are read faster
// or slower ("a sample speeding up").
// MIDI: up to 4 held keys play 4 PSOLA voices that share the analysis marks (equal power, 1/sqrt(k)); Robot with a key held
// is a 20-band channel vocoder (Vocoder.h) with a PolyBLEP saw carrier on the held notes.
#pragma once

#include "Analog.h"
#include "Common.h"
#include "Envelope.h"
#include "Vocoder.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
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
    static constexpr int kMaxVoices = 4;         // chord voices (Ruling 8)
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

    /** Current unvoiced/transient bypass weight 0..1 (1 = the wet path is the delayed input). */
    float bypassWeight() const { return bLast; }
    /** Voice period tracked over the detector hops, in samples (0 = unvoiced). */
    float trackedPeriod() const { return tracker.period(); }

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
        for (auto& v : voices)
        {
            v.logHSm.prepare (sr, 2.0f); // the period now comes from the marks, which lead the detector; a slower smoother lags vibrato
            v.logFSm.prepare (sr, 20.0f);
            v.gSm.prepare (sr, 20.0f);
        }
        logASm.prepare (sr, 20.0f);
        vocSm.prepare (sr, 20.0f);
        vocAlphaSm.prepare (sr, 20.0f);
        voc.prepare (sr);
        voc.setNotes (active, numActive); // keys held across a sample-rate change stay held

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
        for (auto& f : dcIn) f.reset();
        detHP.reset();
        for (auto& t : tube) t.reset();
        det.reset();
        tdet.reset();
        tracker.reset();
        markLp[0].reset();
        markLp[1].reset();
        std::fill (std::begin (decRing), std::end (decRing), 0.0f);
        numOnsets = 0;
        bLast = 0.0f;
        for (auto& v : voices) { v.numGrains = 0; v.alive = false; v.nextSynth = 0.0; v.lastS = -1.0e18; }
        voc.reset();
        vocRunning = false;
        now = 0.0;
        marks[0] = { 0.0, (float) (0.01 * sr) };
        markHead = 0;
        markCount = 1;
        curP = synP = (float) (0.01 * sr);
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
            const float dm = detHP.process (0.5f * (xl + xr));
            det.push (dm);
            if (det.hopCount() != lastHops) { lastHops = det.hopCount(); recordHop(); }
            if (tdet.push (dm) && p.mode != Mode::robot) addOnset (now); // Robot (a monotone) keeps only the voicing bypass

            // decimated, low-passed mono copy for the coarse mark search
            {
                const float lp = markLp[1].process (markLp[0].process (0.5f * (vl + vr)));
                if (((long) now) % decD == 0) decRing[(size_t) ((((long) now) / decD) & (kDecSize - 1))] = lp;
            }

            // 3. analysis marks, one every tracked period, each moved to the best waveform match (voiced only)
            updateMarks();

            // 4. synthesis: every voice schedules and sums its own grains (marks are shared, grain pools are not)
            const double tOut = now - (double) lookahead; // the output time being produced; its input time is the same number
            const float Pout = std::exp2 (logPSm.next());
            float accL = 0.0f, accR = 0.0f;
            for (auto& v : voices)
            {
                if (v.note < 0 && &v != &voices[kSlots]) continue;
                const bool run = v.on || v.gSm.get() > 1.0e-4f;
                if (! run) { v.alive = false; v.numGrains = 0; continue; }
                if (! v.alive) { v.alive = true; v.numGrains = 0; v.nextSynth = tOut; v.lastS = -1.0e18; }
                const float g = v.gSm.next();
                float vl = 0.0f, vr = 0.0f;
                synthesise (v, tOut, Pout, vl, vr);
                accL += g * vl;
                accR += g * vr;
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
            // 6b. bypass: unvoiced and transient spans read the delayed input (the same delay as the identity path)
            float bv = bypSm.next();
            if (std::fabs (bv - bypSm.getTarget()) < 1.0e-5f) { bypSm.snap (bypSm.getTarget()); bv = bypSm.getTarget(); }
            const float bt = p.mode == Mode::robot ? 0.0f : transientWeight (now - (double) lookahead);
            bLast = std::max (bv, bt);
            const float idEff = idW + (1.0f - idW) * bLast;
            // 6c. vocoder (Robot with a key held): the whole PSOLA path fades out as the vocoder fades in; the vocoder joins after the
            // FIR, fed with the voice delayed by latency(), so it sits where the PSOLA output would
            float vg = vocSm.next();
            if (std::fabs (vg - vocSm.getTarget()) < 1.0e-4f) { vocSm.snap (vocSm.getTarget()); vg = vocSm.getTarget(); }
            float vo = 0.0f;
            if (vg > 0.0f || vocSm.getTarget() > 0.0f)
            {
                vocRunning = true;
                voc.setFormant (std::exp2 (vocAlphaSm.next()));
                vo = vg * voc.process (0.5f * (hist[0].read (lookahead + firDelay + 1) + hist[1].read (lookahead + firDelay + 1)));
            }
            else if (vocRunning) { vocRunning = false; voc.clearFilters(); }
            const float keep = 1.0f - vg;
            const float wetL = fir.process (0, keep * (idEff * idL + (1.0f - idEff) * accL)) + vo;
            const float wetR = fir.process (1, keep * (idEff * idR + (1.0f - idEff) * accR)) + vo;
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
    /** The newest held key (0..127), -1 when none (from the published set, so the screen can call it). */
    int currentNote() const
    {
        const std::uint32_t packed = packedNotes.load (std::memory_order_relaxed);
        for (int i = kMaxVoices - 1; i >= 0; --i)
            if (((packed >> (8 * i)) & 0xFFu) != 0xFFu) return (int) ((packed >> (8 * i)) & 0xFFu);
        return -1;
    }
    int droppedGrains() const { return dropped; }
    /** Up to 4 held keys (the last 4 pressed, oldest first), one byte each, 0xFF = none. One relaxed atomic load. */
    std::uint32_t heldNotesPacked() const { return packedNotes.load (std::memory_order_relaxed); }
    /** Robot with MIDI on and a key held: the voice drives the vocoder instead of the PSOLA monotone. */
    bool vocoderActive() const { return p.mode == Mode::robot && p.midi && numNotes > 0; }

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
    struct Grain { double centreOut, centreIn; float invL, f; };
    /** One PSOLA synthesis voice: its own grain pool, synthesis clock and smoothers; marks, bypass and FIR are shared.
        Slots 0..kSlots-1 play held notes; slot kSlots is the Pitch-knob voice (no key held). */
    struct Voice
    {
        int note = -1;            // MIDI note of a note slot (-1 free)
        bool held = false;        // the note is in the active set (the last kMaxVoices held keys)
        bool on = false;          // wants to be heard through PSOLA (sets the gain target)
        bool alive = false;       // running (its grains and clock are valid)
        bool ratioIsOne = true;
        float ratio = 1.0f;
        Smoothed gSm, logHSm, logFSm;
        Grain grains[kMaxGrains];
        int numGrains = 0;
        double nextSynth = 0.0, lastS = -1.0e18;
    };
    static constexpr int kSlots = 2 * kMaxVoices; // 4 active notes plus the ones still fading out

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
    TransientDetector tdet;
    PeriodTracker tracker;
    Smoothed driveSm, mixSm, idSm, logHSm, logFSm, logASm, bypSm, logPSm;
    static constexpr int kDecSize = 1024, kMaxOnsets = 8;
    Biquad markLp[2];
    float decRing[kDecSize] {};
    int decD = 4;
    std::vector<float> refSeg;
    double onsets[kMaxOnsets] {};
    int numOnsets = 0;
    double riseLen = 96.0, fallLen = 720.0, holdLen = 1400.0;
    float bLast = 0.0f;
    std::vector<float> hann = std::vector<float> (1025, 0.0f);
    Mark marks[kMaxMarks];
    int markHead = 0, markCount = 0;
    Voice voices[kSlots + 1];
    int dropped = 0, tick = 0;
    double now = 0.0;
    float curP = 480.0f, synP = 480.0f;
    ChannelVocoder voc;
    Smoothed vocSm, vocAlphaSm;
    bool vocRunning = false;
    static constexpr int kHopRing = 64;
    Hop hops[kHopRing];
    int hopHead = 0, hopCount = 0;
    unsigned long lastHops = 0;
    bool firstParams = true, snapPending = true;
    int notes[kMaxNotes] {};
    int numNotes = 0;
    int active[kMaxVoices] {}, numActive = 0; // the last kMaxVoices held keys, oldest first
    std::atomic<std::uint32_t> packedNotes { 0xFFFFFFFFu };

    void removeNote (int note)
    {
        int k = 0;
        for (int i = 0; i < numNotes; ++i)
            if (notes[i] != note) notes[k++] = notes[i];
        numNotes = k;
    }

    /** Called after every change of the held keys (audio thread, between blocks): new active set, voice slots, vocoder notes,
        and one relaxed atomic store for the screen. */
    void publishNote()
    {
        numActive = std::min (numNotes, kMaxVoices);
        std::uint32_t packed = 0xFFFFFFFFu;
        for (int i = 0; i < numActive; ++i)
        {
            active[i] = notes[numNotes - numActive + i];
            packed = (packed & ~(0xFFu << (8 * i))) | ((std::uint32_t) active[i] << (8 * i));
        }
        for (int i = 0; i < kSlots; ++i)
        {
            Voice& v = voices[i];
            v.held = false;
            if (v.note >= 0 && ! v.alive) v.note = -1;
        }
        for (int a = 0; a < numActive; ++a)
        {
            Voice* slot = nullptr;
            for (int i = 0; i < kSlots; ++i) if (voices[i].note == active[a]) { slot = &voices[i]; break; } // a key that stays keeps its slot
            if (slot == nullptr)
                for (int i = 0; i < kSlots; ++i) if (voices[i].note < 0) { slot = &voices[i]; break; }
            if (slot == nullptr) // every slot is fading out: take the quietest
            {
                slot = &voices[0];
                for (int i = 0; i < kSlots; ++i) if (! voices[i].held && (slot->held || voices[i].gSm.get() < slot->gSm.get())) slot = &voices[i];
                slot->alive = false;
            }
            if (slot->note != active[a]) { slot->note = active[a]; slot->alive = false; slot->gSm.snap (0.0f); }
            slot->held = true;
        }
        voc.setNotes (active, numActive);
        packedNotes.store (packed, std::memory_order_relaxed);
        tick = 0; // recompute the voice targets at the next sample
    }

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
        hops[hopHead] = { now - (double) det.windowCentreLag(), tracked, det.confidence(), tracked > 0.0f };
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
                if (now < last + (double) curP) break;
                addMark (last + (double) curP, curP);
                continue;
            }
            if (now - last > 6.0 * (double) curP) { addMark (now - 3.0 * (double) curP, curP); continue; } // long gap: restart
            if (now < last + 2.25 * (double) curP + (double) (decD + 2)) break;
            addMark (alignMark (last + (double) curP, curP, last), curP);
        }
    }

    /** Position within pred +- P/4 whose following period best matches (normalised cross-correlation) the period following
        `last`. Coarse on the decimated copy, then +-D samples at the full rate with a parabolic peak. At most P/2 lags
        of P samples, all inside the recorded history and 2 or more samples before now. */
    double alignMark (double pred, float P, double last)
    {
        const long nowI = (long) now;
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
            const float d = (float) (now - (last + (double) i) + 1.0);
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

    /** One sample of one voice: schedules its grains at its output spacing, then sums the ones that overlap tOut. */
    void synthesise (Voice& v, double tOut, float Pout, float& accL, float& accR)
    {
        const float f = std::exp2 (v.logFSm.next()), H = std::exp2 (v.logHSm.next());
        const float L = Pout / f;
        if (v.ratioIsOne)
        {
            // Mark-locked synthesis: one grain per mark, centred on it, so the delay is exactly the look-ahead.
            for (int guard = 0; guard < 4; ++guard)
            {
                int idx = -1;
                for (int k = markCount - 1; k >= 0; --k)
                {
                    const int j = (markHead - k + kMaxMarks) % kMaxMarks;
                    if (marks[j].pos > v.lastS + 1.0e-6 && marks[j].pos >= tOut - (double) L) { idx = j; break; }
                }
                if (idx < 0 || tOut < marks[idx].pos - (double) L) break;
                spawn (v, marks[idx].pos, L, f, idx);
                v.nextSynth = std::max (v.nextSynth, marks[idx].pos + (double) H);
            }
        }
        // also the fallback when a mark of a low voice is not ready in time: a grain from the nearest usable mark
        for (int guard = 0; guard < 4 && tOut >= v.nextSynth - (double) L; ++guard)
        {
            spawn (v, v.nextSynth, L, f, -1);
            v.nextSynth += (double) H;
        }

        float sumW = 0.0f;
        accL = accR = 0.0f;
        for (int gi = 0; gi < v.numGrains;)
        {
            const Grain& g = v.grains[gi];
            const double dt = tOut - g.centreOut;
            const float u = (float) dt * g.invL;
            if (u >= 1.0f) { v.grains[gi] = v.grains[--v.numGrains]; continue; }
            if (u > -1.0f)
            {
                const float pos = (u + 1.0f) * 512.0f;
                const int k = (int) pos;
                const float w = hann[(size_t) k] + (hann[(size_t) k + 1] - hann[(size_t) k]) * (pos - (float) k);
                const float delay = (float) (now - (g.centreIn + dt * (double) g.f) + 1.0);
                accL += w * hist[0].readFrac (delay);
                accR += w * hist[1].readFrac (delay);
                sumW += w;
            }
            ++gi;
        }
        if (sumW > 1.0f) { const float inv = 1.0f / sumW; accL *= inv; accR *= inv; } // exact overlap normalisation, never a boost
    }

    /** Starts a grain centred on output time s. `lockedMark` >= 0 forces that mark (mark-locked synthesis); otherwise the mark
        nearest s among those whose whole read range is already recorded, else the oldest. */
    void spawn (Voice& v, double s, float L, float f, int lockedMark)
    {
        v.lastS = s;
        if (v.numGrains >= kMaxGrains) { ++dropped; return; }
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
        v.grains[v.numGrains++] = { s, a.pos, 1.0f / L, f };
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
        curP = tracker.period() > 0.0f ? clampv (tracker.period(), minP, maxP) : (float) (0.01 * sr);
        bool voiced = tracker.period() > 0.0f;
        float P = curP, unvoicedW = 1.0f;
        if (const Hop* h = hopNear (now - (double) lookahead))
        {
            voiced = h->voiced;
            P = voiced ? clampv (h->P, minP, maxP) : (float) (0.01 * sr);
            if (voiced && tracker.period() > 0.0f)
                if (const float mp = markPeriodAt (now - (double) lookahead + (double) synP, P); mp > 0.0f) P = clampv (mp, minP, maxP);
            const float x = clampv ((h->conf - 0.6f) / 0.25f, 0.0f, 1.0f);
            unvoicedW = h->voiced ? 1.0f - x * x * (3.0f - 2.0f * x) : 1.0f; // 1 - smoothstep (0.6, 0.85, confidence)
        }
        synP = P;
        bypSm.setTarget (unvoicedW);
        logPSm.setTarget (std::log2 (P));

        // Who plays: a chord of PSOLA voices (Transpose / Quantize with MIDI and keys), the vocoder (Robot with MIDI and keys),
        // or the one Pitch-knob voice.
        const bool robot = p.mode == Mode::robot;
        const bool keys = p.midi && numActive > 0;
        const bool chord = keys && ! robot;
        const bool vocoder = keys && robot;
        vocSm.setTarget (vocoder ? 1.0f : 0.0f);
        vocAlphaSm.setTarget (p.link ? 0.0f : std::log2 (clampv (std::exp2 (p.formant / 12.0f), 0.5f, 2.0f))); // Link: the voice's formants stay (nothing to follow)

        const float midi = voiced ? 69.0f + 12.0f * std::log2 ((float) sr / (440.0f * P)) : 0.0f;
        auto ratioOf = [&] (float semis, bool knob)
        {
            float r;
            if (! voiced) r = (knob && robot) ? 1.0f : std::exp2 (semis / 12.0f);
            else if (p.mode == Mode::transpose) r = std::exp2 (semis / 12.0f);
            else if (p.mode == Mode::quantize) r = P * midiToHz ((float) snapToScale (midi + semis, p.key, p.scale)) / (float) sr;
            else r = P * midiToHz ((float) kRobotRootNote + p.pitch) / (float) sr;
            return clampv (r, 1.0f / kMaxRatio, kMaxRatio);
        };

        const int total = chord ? numActive : 1;
        const float chordGain = 1.0f / std::sqrt ((float) std::max (1, total)); // Ruling 8: equal power for incoherent voices
        float meanLogRatio = 0.0f;
        int counted = 0;
        for (int i = 0; i <= kSlots; ++i)
        {
            Voice& v = voices[i];
            const bool knob = i == kSlots;
            if (! knob && v.note < 0) continue;
            v.on = knob ? (! chord && ! (vocoder && vocSm.get() > 0.9999f)) : (chord && v.held);
            v.gSm.setTarget (v.on ? (knob ? 1.0f : chordGain) : 0.0f);
            const float semis = knob ? p.pitch : (float) clampv (v.note - kMidiIntervalRoot, -24, 24);
            v.ratio = ratioOf (semis, knob);
            v.ratioIsOne = std::fabs (v.ratio - 1.0f) < 1.0e-6f;
            // Link on: grains are read at the pitch ratio. Link off: grains keep the envelope (f = 1) and the envelope stage moves it.
            const float f = p.link ? clampv (v.ratio, 0.25f, 4.0f) : 1.0f;
            v.logHSm.setTarget (std::log2 (P / v.ratio));
            v.logFSm.setTarget (std::log2 (f));
            if (v.on) { meanLogRatio += std::log2 (v.ratio); ++counted; }
            if (! v.alive || snapPending)
            {
                v.logHSm.snap (v.logHSm.getTarget());
                v.logFSm.snap (v.logFSm.getTarget());
                if (snapPending) v.gSm.snap (v.gSm.getTarget());
            }
        }
        if (counted > 0) meanLogRatio /= (float) counted;

        // Link on: the shared envelope stage follows the bypassed (unvoiced / transient) part, alpha = ratio^b (Ruling 7); with a chord
        // the mean of the voices' ratios (one filter serves them all)
        const float alpha = p.link ? clampv (std::exp2 (meanLogRatio * bLast), 0.5f, 2.0f) : clampv (std::exp2 (p.formant / 12.0f), 0.5f, 2.0f);
        // Formant alone no longer leaves the identity path: the envelope stage does it (Ruling A2).
        const bool identity = p.mode == Mode::transpose && ! chord && std::fabs (p.pitch) < 0.005f;

        logASm.setTarget (std::log2 (alpha));
        idSm.setTarget (identity ? 1.0f : 0.0f);
        if (snapPending)
        {
            logASm.snap (logASm.getTarget());
            idSm.snap (idSm.getTarget());
            bypSm.snap (bypSm.getTarget());
            logPSm.snap (logPSm.getTarget());
            vocSm.snap (vocSm.getTarget());
            vocAlphaSm.snap (vocAlphaSm.getTarget());
            snapPending = false;
        }
    }

    static float midiToHz (float note) { return 440.0f * std::exp2 ((note - 69.0f) / 12.0f); }
};
} // namespace ptfx
