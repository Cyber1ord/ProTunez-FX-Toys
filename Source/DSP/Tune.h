// ProTunez FX Toys — Tune engine: automatic pitch correction of one voice (v0.6 Task 5).
// Pure C++ (no JUCE). Built on VoiceCore (YIN pitch, WSOLA-aligned marks, bypass weights, true envelope) and one stereo PsolaVoice
// at grain speed f = 1, exactly as Voice Morph does it, so the formants stay with the singer and the latency is VoiceCore::latencyFor.
// Control (v0.6 Rulings 5 and 6), all on the detector hops: the tracked pitch c (cents) is split into a slow part s (three cascaded
// one-pole low-passes at 1.5 Hz each; Ruling: 2nd order at 2.5 Hz leaked enough vibrato into s to show 48 cents for a 40 cent vibrato at Natural 100 %) and the vibrato c - s. A note is chosen with hysteresis
// (a new note needs the pitch past the boundary by h = max (20 cents, Tolerance) for 30 ms). The correction e moves s towards the
// note with a first-order glide (time constant Speed). The output pitch is c + a * (e - (1 - Natural) * (c - s)); `a` is 0 inside
// Tolerance, where the ratio is exactly 1 and the voice takes the exact delayed-input path.
// Methods: YIN (de Cheveigne and Kawahara 2002); TD-PSOLA (Moulines and Charpentier 1990); VTLN warp (Lee and Rose 1996).
#pragma once

#include "Common.h"
#include "Envelope.h"
#include "VoiceCore.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace ptfx
{
class Tune : public Effect
{
public:
    enum class Scale { chromatic = 0, major, minor, harmonicMinor, pentatonic, minorPentatonic, blues, wholeTone, custom };
    static constexpr int kNumScales = 9;
    static constexpr float kMaxRatio = 4.0f;

    struct Params
    {
        bool correct = true;
        int mode = 0; // 0 = Auto (Graph mode: Tasks 8-10)
        int key = 0;  // 0 = C .. 11 = B
        Scale scale = Scale::chromatic;
        std::uint16_t customMask = 0x0FFF; // Custom scale: absolute pitch classes, bit 0 = C (the key does not move it)
        float speedMs = 25, natural = 0.5f, tolCents = 0, throat = 1.0f;
        bool midiTarget = false;
        float leadDb = 0;
        float mix = 1.0f;
    };

    /** Absolute pitch-class mask (bit 0 = C) of a scale in a key; Custom ignores the key. 0 = no notes. */
    static unsigned scaleMask (int key, Scale s, std::uint16_t custom)
    {
        static constexpr unsigned rel[8] = {
            0xFFFu,
            (1u << 0) | (1u << 2) | (1u << 4) | (1u << 5) | (1u << 7) | (1u << 9) | (1u << 11),
            (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) | (1u << 7) | (1u << 8) | (1u << 10),
            (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) | (1u << 7) | (1u << 8) | (1u << 11),
            (1u << 0) | (1u << 2) | (1u << 4) | (1u << 7) | (1u << 9),
            (1u << 0) | (1u << 3) | (1u << 5) | (1u << 7) | (1u << 10),
            (1u << 0) | (1u << 3) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 10),
            (1u << 0) | (1u << 2) | (1u << 4) | (1u << 6) | (1u << 8) | (1u << 10) };
        if (s == Scale::custom) return (unsigned) custom & 0xFFFu;
        const unsigned r = rel[clampv ((int) s, 0, 7)];
        unsigned out = 0;
        for (int i = 0; i < 12; ++i)
            if (r & (1u << i)) out |= 1u << ((i + key % 12 + 12) % 12);
        return out;
    }

    /** Target note (MIDI number) for a sung pitch: the nearest note of the scale (ties go up, v0.4 Ruling A7). With an old note
        (>= 0) and h > 0 the old note is kept until the pitch is past the boundary to its neighbour by h cents (Ruling 5).
        An empty note set returns -1 (no correction). */
    static int targetNote (float midi, int lastNote, int key, Scale s, std::uint16_t mask, float hystCents)
    {
        const unsigned m = scaleMask (key, s, mask);
        if (m == 0) return -1;
        auto in = [m] (int n) { return (m & (1u << (((n % 12) + 12) % 12))) != 0; };
        if (lastNote >= 0 && hystCents > 0.0f && in (lastNote))
        {
            int up = lastNote + 1, down = lastNote - 1;
            while (! in (up)) ++up;
            while (! in (down)) --down;
            const float h = hystCents / 100.0f;
            const float hi = 0.5f * (float) (lastNote + up) + h, lo = 0.5f * (float) (lastNote + down) - h;
            if (midi <= hi && midi >= lo) return lastNote;
        }
        const int base = (int) std::floor (midi);
        int best = base;
        float bestD = 1.0e9f;
        for (int n = base - 13; n <= base + 14; ++n)
        {
            if (! in (n)) continue;
            const float d = std::fabs ((float) n - midi);
            if (d <= bestD) { bestD = d; best = n; } // ascending: ties go up
        }
        return best;
    }

    void setParams (const Params& np)
    {
        p = np;
        mixSm.setTarget (p.mix);
        tractSm.setTarget (std::log2 (clampv (p.throat, 0.5f, 2.0f)));
        leadGain = p.leadDb == 0.0f ? 1.0f : dbToGain (p.leadDb);
        if (firstParams)
        {
            mixSm.snap (p.mix);
            tractSm.snap (tractSm.getTarget());
            snapPending = true;
            firstParams = false;
        }
        tick = 0;
    }

    void prepare (double sampleRate, int /*maxBlockSize*/) override
    {
        sr = sampleRate;
        lookahead = VoiceCore::lookaheadFor (sr);
        envN = VoiceCore::fftSizeFor (sr);
        firDelay = envN / 8;
        core.prepare (sr, 1);
        fir.prepare (sr, envN);
        for (auto& d : dryLine) d.allocate (lookahead + firDelay + 8);
        for (auto& f : dcIn) f.setCutoff (10.0f, sr);
        detHP.setCutoff (10.0f, sr);
        mixSm.prepare (sr, 20.0f);
        idSm.prepare (sr, 30.0f);
        tractSm.prepare (sr, 20.0f);
        voice.prepare (sr, core);
        firstParams = true;
        reset();
    }

    /** Keeps held MIDI notes (the keys are still down when the user switches effects). */
    void reset() override
    {
        core.reset();
        for (auto& d : dryLine) d.reset();
        fir.reset();
        sinceDesign = 0;
        for (auto& f : dcIn) f.reset();
        detHP.reset();
        voice.reset();
        mixSm.snap (p.mix);
        tractSm.snap (tractSm.getTarget());
        resetControl();
        lastSerial = core.hopSerial();
        snapPending = true;
        idSm.snap (1.0f);
        updateTargets();
    }

    void process (float* left, float* right, int n) override
    {
        for (int i = 0; i < n; ++i)
        {
            if ((tick++ & 31) == 0) updateTargets();

            const float xl = left[i], xr = right[i];
            const float vl = dcIn[0].process (xl), vr = dcIn[1].process (xr);
            dryLine[0].push (xl);
            dryLine[1].push (xr);
            const float dm = detHP.process (0.5f * (xl + xr));
            core.analyse (dm, vl, vr, true);
            if (core.hopSerial() != lastSerial)
            {
                lastSerial = core.hopSerial();
                if (const VoiceCore::Hop* h = core.newestHop()) onHop (*h);
            }

            const double tOut = core.now() - (double) lookahead;
            const float Pout = core.nextPeriod();
            if (! voice.alive) voice.start (tOut);
            float accL = 0.0f, accR = 0.0f;
            voice.synthesise (core, tOut, Pout, accL, accR);

            float idW = idSm.next();
            const float idT = idSm.getTarget();
            if (std::fabs (idW - idT) < 1.0e-4f) { idSm.snap (idT); idW = idT; }
            float m = mixSm.next();
            if (p.mix <= 0.0f && m < 1.0e-4f) { mixSm.snap (0.0f); m = 0.0f; }

            const float idL = dryLine[0].read (lookahead + 1), idR = dryLine[1].read (lookahead + 1); // the raw input: exact when Tolerance holds
            tractSm.next();
            if (std::fabs (tractSm.get() - tractSm.getTarget()) < 1.0e-4f) tractSm.snap (tractSm.getTarget());
            if (++sinceDesign >= envN / 4) { sinceDesign = 0; designThroat(); }
            fir.tick();
            const float bLast = core.advanceBypass (false);
            const float idEff = idW + (1.0f - idW) * bLast;
            const float wetL = leadGain * fir.process (0, idEff * idL + (1.0f - idEff) * accL);
            const float wetR = leadGain * fir.process (1, idEff * idR + (1.0f - idEff) * accR);
            const float dryL = dryLine[0].read (lookahead + firDelay + 1), dryR = dryLine[1].read (lookahead + firDelay + 1);
            left[i] = dryL + m * (wetL - dryL);
            right[i] = dryR + m * (wetR - dryR);
            core.advance();
        }
    }

    int latency() const override { return lookahead + firDelay; }

    /** For the meter (relaxed atomics): the sung pitch minus the target note in cents (positive = sharp), and the target note
        (MIDI number, -1 = none). */
    float detectedCents() const { return detCents.load (std::memory_order_relaxed); }
    int targetMidi() const { return tgtMidi.load (std::memory_order_relaxed); }

    void noteOn (int note)
    {
        noteOff (note);
        if (numNotes == kMaxNotes) { for (int i = 1; i < kMaxNotes; ++i) notes[i - 1] = notes[i]; --numNotes; }
        notes[numNotes++] = note;
    }
    void noteOff (int note)
    {
        int k = 0;
        for (int i = 0; i < numNotes; ++i)
            if (notes[i] != note) notes[k++] = notes[i];
        numNotes = k;
    }
    void allNotesOff() { numNotes = 0; }
    int droppedGrains() const { return voice.droppedGrains(); }

private:
    static constexpr int kMaxNotes = 16, kRecs = 64, kRunHops = 3;
    static constexpr float kVibratoHz = 1.5f, kConfirmMs = 30.0f, kMinHystCents = 20.0f;
    struct Rec { double centre; float outAbs, a, c; }; // c: the hop's own pitch (cents), to tell a glitched hop from the marks' period

    Params p;
    double sr = 48000.0;
    int lookahead = 960, firDelay = 128, envN = 1024, sinceDesign = 0, tick = 0;
    VoiceCore core;
    PsolaVoice voice;
    FormantFilter fir;
    DelayLine dryLine[2];
    OnePoleHP dcIn[2], detHP;
    Smoothed mixSm, idSm, tractSm;
    float leadGain = 1.0f;
    bool firstParams = true, snapPending = true;
    int notes[kMaxNotes] {};
    int numNotes = 0;
    std::atomic<float> detCents { 0.0f };
    std::atomic<int> tgtMidi { -1 };

    // control state (all on the detector hops)
    unsigned long lastSerial = 0;
    Rec recs[kRecs] {};
    int recHead = 0, recCount = 0;
    bool inited = false, wasActive = false;
    double prevCentre = 0.0, unvoicedFor = 0.0, confirmFor = 0.0;
    float s1 = 0.0f, s2 = 0.0f, s3 = 0.0f, e = 0.0f, a = 0.0f;
    int curNote = -1, pendNote = -1, run = 0;
    float prevC = 0.0f;

    static float midiOfPeriod (float P, double rate) { return 69.0f + 12.0f * std::log2 ((float) rate / (440.0f * P)); }

    void resetControl()
    {
        recHead = recCount = 0;
        inited = wasActive = false;
        prevCentre = unvoicedFor = confirmFor = 0.0;
        s1 = s2 = s3 = e = a = 0.0f;
        curNote = pendNote = -1;
        run = 0;
        prevC = 0.0f;
        tgtMidi.store (-1, std::memory_order_relaxed);
        detCents.store (0.0f, std::memory_order_relaxed);
    }

    void pushRec (double centre, float outAbs, float av, float c)
    {
        recHead = (recHead + 1) % kRecs;
        recs[recHead] = { centre, outAbs, av, c };
        recCount = std::min (recCount + 1, kRecs);
    }

    int heldTarget (float midi) const
    {
        int best = -1;
        float bestD = 1.0e9f;
        for (int i = 0; i < numNotes; ++i)
        {
            const int m = notes[i] + 12 * (int) std::lround ((midi - (float) notes[i]) / 12.0f);
            const float d = std::fabs ((float) m - midi);
            if (d < bestD || (d == bestD && m > best)) { bestD = d; best = m; }
        }
        return best;
    }

    /** One detector hop: the contour split, the note choice and the glide (Rulings 5 and 6). */
    void onHop (const VoiceCore::Hop& h)
    {
        const double hopLen = 256.0 * sr / 48000.0;
        const double dt = prevCentre > 0.0 ? clampv (h.centre - prevCentre, 1.0, 0.05 * sr) : hopLen;
        prevCentre = h.centre;
        if (! h.voiced)
        {
            unvoicedFor += dt;
            if (unvoicedFor > 0.15 * sr) { inited = false; wasActive = false; curNote = pendNote = -1; tgtMidi.store (-1, std::memory_order_relaxed); }
            const Rec* last = recCount > 0 ? &recs[recHead] : nullptr;
            run = 0;
            pushRec (h.centre, last ? last->outAbs : 0.0f, last ? last->a : 0.0f, last ? last->c : 0.0f);
            return;
        }
        unvoicedFor = 0.0;
        const float midi = midiOfPeriod (clampv (h.P, 2.0f, 1.0e5f), sr);
        const float c = 100.0f * midi;
        // A voiced run must be steady (consecutive hops within 80 cents) for kRunHops before control starts or resumes: the first hops
        // of an abrupt onset can be wrong (measured: five hops at 1 kHz on a 150 Hz vowel), and a one-hop jump is a glitch.
        run = (run > 0 && std::fabs (c - prevC) < 80.0f) ? run + 1 : 1;
        prevC = c;
        if (run < kRunHops)
        {
            const Rec* last = recCount > 0 ? &recs[recHead] : nullptr;
            if (inited && last) pushRec (h.centre, last->outAbs, last->a, last->c);
            else pushRec (h.centre, c, 0.0f, c);
            return;
        }
        const bool fresh = ! inited, first = fresh || std::fabs (c - s3) > 600.0f;
        if (first) { s1 = s2 = s3 = c; e = 0.0f; inited = true; curNote = pendNote = -1; confirmFor = 0.0; wasActive = false; }
        else
        {
            const float k = 1.0f - std::exp (-(float) (dt / (sr * (1.0 / (6.2831853 * (double) kVibratoHz)))));
            s1 += k * (c - s1);
            s2 += k * (s1 - s2);
            s3 += k * (s2 - s3);
        }

        // note choice
        const float hyst = std::max (kMinHystCents, p.tolCents);
        const bool useMidi = p.midiTarget && numNotes > 0;
        if (! p.correct) curNote = -1;
        else if (useMidi) curNote = heldTarget (midi);
        else
        {
            const int cand = targetNote (midi, curNote, p.key, p.scale, p.customMask, hyst);
            if (curNote < 0 || cand < 0) { curNote = cand; pendNote = -1; confirmFor = 0.0; }
            else if (cand == curNote) { pendNote = -1; confirmFor = 0.0; }
            else
            {
                if (cand == pendNote) confirmFor += dt; else { pendNote = cand; confirmFor = dt; }
                if (confirmFor >= 0.001 * (double) kConfirmMs * sr) { curNote = cand; pendNote = -1; confirmFor = 0.0; }
            }
        }
        tgtMidi.store (curNote, std::memory_order_relaxed);

        // correction
        const float err = curNote >= 0 ? 100.0f * (float) curNote - s3 : 0.0f;
        const float tol = p.tolCents;
        const bool active = curNote >= 0 && (std::fabs (err) > tol || (wasActive && std::fabs (err) > tol - 2.0f && tol > 0.0f));
        wasActive = active;
        const float aT = active ? 1.0f : 0.0f, eT = active ? err : 0.0f;
        const float tauMs = std::max (p.speedMs, 0.0f);
        if (first) a = aT; // a new run starts at once (e = 0 there, so nothing jumps)
        if (tauMs < 0.5f) { e = eT; a = aT; }
        else
        {
            const float g = 1.0f - std::exp (-(float) (dt / (0.001 * (double) tauMs * sr)));
            e += g * (eT - e);
            const float ga = 1.0f - std::exp (-(float) (dt / (0.001 * (double) std::max (tauMs, 10.0f) * sr)));
            a += ga * (aT - a);
        }
        if (aT == 0.0f && a < 1.0e-3f) { a = 0.0f; e = 0.0f; }
        if (fresh)
        {
            // the run began kRunHops - 1 hops ago: give those hops the glide they would have had (they are not yet all heard)
            const float nat = clampv (p.natural, 0.0f, 1.0f);
            for (int m = 0; m < kRunHops - 1 && m < recCount; ++m)
            {
                Rec& r = recs[(recHead - (kRunHops - 2 - m) + kRecs) % kRecs];
                const double elapsed = (double) (m) * dt;
                const float em = tauMs < 0.5f ? eT : eT * (1.0f - std::exp (-(float) (elapsed / (0.001 * (double) tauMs * sr))));
                r.a = aT;
                r.outAbs = aT > 0.0f ? r.c + aT * (em - (1.0f - nat) * (r.c - s3)) : r.c;
            }
        }
        const float d = a * (e - (1.0f - clampv (p.natural, 0.0f, 1.0f)) * (c - s3));
        detCents.store (curNote >= 0 ? c - 100.0f * (float) curNote : 0.0f, std::memory_order_relaxed);
        pushRec (h.centre, a > 0.0f ? c + d : c, a, c);
    }

    /** Interpolated record at input time t (held at either end). False when none exists. */
    bool recAt (double t, float& outAbs, float& av, float& cHop) const
    {
        if (recCount == 0) return false;
        const Rec* upper = nullptr;
        for (int k = 0; k < recCount; ++k)
        {
            const Rec& r = recs[(recHead - k + kRecs) % kRecs];
            if (r.centre <= t)
            {
                if (upper == nullptr || upper->centre <= r.centre) { outAbs = r.outAbs; av = r.a; cHop = r.c; return true; }
                const float w = (float) ((t - r.centre) / (upper->centre - r.centre));
                outAbs = r.outAbs + w * (upper->outAbs - r.outAbs);
                av = r.a + w * (upper->a - r.a);
                cHop = r.c + w * (upper->c - r.c);
                if (r.a == 0.0f && upper->a == 0.0f) av = 0.0f;
                return true;
            }
            upper = &r;
        }
        const Rec& oldest = recs[(recHead - (recCount - 1) + kRecs) % kRecs];
        outAbs = oldest.outAbs;
        av = oldest.a;
        cHop = oldest.c;
        return true;
    }

    void designThroat()
    {
        const float tract = std::exp2 (tractSm.get());
        if (std::fabs (tract - 1.0f) < 1.0e-4f || ! core.analyseEnvelope()) { fir.design (core.envelope(), 1.0f); return; }
        fir.designWarp (core.envelope(), { tract, 1.0f });
    }

    /** Every 32 samples: the output period from the control records at the input time being synthesised. */
    void updateTargets()
    {
        core.updateTargets();
        const double tOut = core.now() - (double) lookahead;
        float outAbs = 0.0f, av = 0.0f, cHop = 0.0f;
        const bool have = recAt (tOut, outAbs, av, cHop);
        const float P = core.period();
        float ratio = 1.0f;
        if (have && av > 0.0f && core.voicedNow())
        {
            const float cSyn = 100.0f * midiOfPeriod (P, sr);
            // absolute target against the marks' period when the hop agrees with it (exact landing), else relative to the hop's pitch
            const float from = std::fabs (cHop - cSyn) < 100.0f ? cSyn : cHop;
            ratio = clampv (std::exp2 ((outAbs - from) / 1200.0f), 1.0f / kMaxRatio, kMaxRatio);
        }
        const bool identity = ! have || av == 0.0f;
        voice.ratioIsOne = std::fabs (ratio - 1.0f) < 1.0e-6f;
        voice.setTargets (std::log2 (P / ratio), 0.0f, ! voice.alive || snapPending);
        idSm.setTarget (identity ? 1.0f : 0.0f);
        if (snapPending)
        {
            idSm.snap (idSm.getTarget());
            core.snapTargets();
            snapPending = false;
        }
    }
};
} // namespace ptfx
