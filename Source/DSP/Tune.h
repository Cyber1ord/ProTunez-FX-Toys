// ProTunez FX Toys — Tune engine: automatic pitch correction of one voice (v0.6 Task 5).
// Pure C++ (no JUCE). Built on VoiceCore (YIN pitch, WSOLA-aligned marks, bypass weights, true envelope) and one stereo PsolaVoice
// at grain speed f = 1, exactly as Voice Morph does it, so the formants stay with the singer and the latency is VoiceCore::latencyFor.
// Control (v0.6 Rulings 5 and 6), all on the detector hops: the tracked pitch c (cents) is split into a slow part s (three cascaded
// one-pole low-passes at 1.5 Hz each; Ruling: 2nd order at 2.5 Hz leaked enough vibrato into s to show 48 cents for a 40 cent vibrato at Natural 100 %) and the vibrato c - s. A note is chosen with hysteresis
// (a new note needs the pitch past the boundary by h = max (20 cents, Tolerance) for 30 ms). The correction e moves s towards the
// note with a first-order glide (time constant Speed). The output pitch is c + a * (e - (1 - Natural) * (c - s)); `a` is 0 inside
// Tolerance, where the ratio is exactly 1 and the voice takes the exact delayed-input path.
// Harmony (Task 6, Rulings 7-9): up to four more mono PSOLA voices on the same VoiceCore, each with its own VTLN FIR, drift, vibrato, glide,
// onset lag and level wander (Humanise.h). A voice's note comes from the lead's corrected note (Scale, Chord, Notes or Fixed source);
// its pitch is the glided note plus the lead's vibrato part (blended with its own by Variation). Voices are multiplied by 1 - b (the
// shared unvoiced / transient bypass weight) so consonants come from the lead only. They add no latency (the onset lag is a musical
// delay of the harmony only).
// Methods: YIN (de Cheveigne and Kawahara 2002); TD-PSOLA (Moulines and Charpentier 1990); VTLN warp (Lee and Rose 1996).
#pragma once

#include "Common.h"
#include "Envelope.h"
#include "Humanise.h"
#include "TuneGraph.h"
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
        // harmony (Task 6)
        int hSource = 0; // 0 Scale, 1 Chord, 2 Notes, 3 Fixed
        struct HVoice { bool on = false; int interval = 0; float levelDb = -6.0f, pan = 0.0f, throat = 1.0f; } h[4];
        float vary = 0.4f;
        int chordRoot = 0, chordQuality = 0;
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

    /** `steps` scale degrees from the lead note within the scale (the lead note itself need not be in it). No notes = semitones. */
    static int diatonicShift (int leadNote, int steps, int key, Scale s, std::uint16_t mask)
    {
        const unsigned m = scaleMask (key, s, mask);
        if (m == 0) return leadNote + steps;
        auto in = [m] (int n) { return (m & (1u << (((n % 12) + 12) % 12))) != 0; };
        int n = leadNote;
        const int dir = steps > 0 ? 1 : -1;
        for (int i = 0; i < std::abs (steps); ++i)
            do n += dir; while (! in (n));
        return n;
    }

    /** Chord tones as pitch classes (0-11, ascending): the held keys if any, else Root + Quality
        (0 maj, 1 min, 2 dim, 3 aug, 4 sus2, 5 sus4, 6 dom7, 7 maj7, 8 min7). */
    static void chordTones (int root, int quality, const int* heldNotes, int nHeld, int out[8], int& nOut)
    {
        static constexpr unsigned q[9] = {
            (1u << 0) | (1u << 4) | (1u << 7), (1u << 0) | (1u << 3) | (1u << 7), (1u << 0) | (1u << 3) | (1u << 6),
            (1u << 0) | (1u << 4) | (1u << 8), (1u << 0) | (1u << 2) | (1u << 7), (1u << 0) | (1u << 5) | (1u << 7),
            (1u << 0) | (1u << 4) | (1u << 7) | (1u << 10), (1u << 0) | (1u << 4) | (1u << 7) | (1u << 11),
            (1u << 0) | (1u << 3) | (1u << 7) | (1u << 10) };
        unsigned set = 0;
        if (nHeld > 0)
            for (int i = 0; i < nHeld; ++i) set |= 1u << (((heldNotes[i] % 12) + 12) % 12);
        else
        {
            const unsigned r = q[clampv (quality, 0, 8)];
            for (int i = 0; i < 12; ++i)
                if (r & (1u << i)) set |= 1u << ((i + root % 12 + 12) % 12);
        }
        nOut = 0;
        for (int pc = 0; pc < 12 && nOut < 8; ++pc)
            if (set & (1u << pc)) out[nOut++] = pc;
    }

    /** The chord tone at `position` relative to the lead: the |position|-th tone strictly below (negative) or above (positive) the lead
        note; 0 = the lead. Minimal motion: when the previous note (>= 0) is more than 6 semitones away, the same tone an octave up or
        down is taken instead if it is nearer and stays on the same side of the lead. */
    static int voiceLead (int leadNote, int position, const int* tones, int n, int previous)
    {
        if (n <= 0 || position == 0) return leadNote;
        auto in = [&] (int m)
        {
            const int pc = ((m % 12) + 12) % 12;
            for (int i = 0; i < n; ++i) if (tones[i] == pc) return true;
            return false;
        };
        const int dir = position > 0 ? 1 : -1;
        int m = leadNote, count = 0;
        for (int guard = 0; guard < 12 * (std::abs (position) + 1) && count < std::abs (position); ++guard)
        {
            m += dir;
            if (in (m)) ++count;
        }
        if (previous >= 0 && std::abs (m - previous) > 6)
            for (int alt : { m - 12, m + 12 })
                if (std::abs (alt - previous) < std::abs (m - previous) && (alt - leadNote) * dir > 0) m = alt;
        return m;
    }

    /** Test only: -1 = normal, 0 = lead only (no voices), 1..4 = that harmony voice only. */
    void setSoloVoice (int index) { solo = index; updateRun(); }

    void setParams (const Params& np)
    {
        p = np;
        mixSm.setTarget (p.mix);
        tractSm.setTarget (std::log2 (clampv (p.throat, 0.5f, 2.0f)));
        leadGain = p.leadDb == 0.0f ? 1.0f : dbToGain (p.leadDb);
        updateRun();
        applyVoiceParams();
        ++paramsVer;
        if (firstParams)
        {
            for (auto& v : hv) { v.tractSm.snap (v.tractSm.getTarget()); v.lagSm.snap (v.lagSm.getTarget()); }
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
        stagger = std::max (1, (envN / 4) / (kVoices + 2));
        core.prepare (sr, 1);
        log.prepare();
        fir.prepare (sr, envN);
        for (auto& d : dryLine) d.allocate (lookahead + firDelay + 8);
        for (auto& f : dcIn) f.setCutoff (10.0f, sr);
        detHP.setCutoff (10.0f, sr);
        mixSm.prepare (sr, 20.0f);
        idSm.prepare (sr, 30.0f);
        tractSm.prepare (sr, 20.0f);
        duckSm.prepare (sr, 1.5f);
        voice.prepare (sr, core);
        const double ctrlHz = sr / 32.0;
        for (int k = 0; k < kVoices; ++k)
        {
            HState& v = hv[k];
            v.var = VoiceVariation::forVoice (k);
            v.voice.prepare (sr, core);
            v.fir.prepare (sr, envN);
            v.lagLine.allocate ((int) (0.045 * sr) + 8);
            v.tractSm.prepare (sr, 20.0f);
            v.gainSm.prepare (sr, 4.0f);
            v.lagSm.prepare (sr, 80.0f);
            v.drift.prepare (ctrlHz, 8.0);
            v.wander.prepare (ctrlHz, 1.0);
        }
        applyVoiceParams();
        prepared = true;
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
        duckSm.snap (1.0f);
        for (int k = 0; k < kVoices; ++k)
        {
            HState& v = hv[k];
            v.voice.reset();
            v.fir.reset();
            v.lagLine.reset();
            v.tractSm.snap (v.tractSm.getTarget());
            v.lagSm.snap (v.lagSm.getTarget());
            v.gainSm.snap (0.0f);
            v.drift.seed (v.var.driftSeed);
            v.wander.seed (v.var.wanderSeed);
            v.hadNote = false;
            v.vibPhase = 0.0f;
            v.noteC = 0.0f;
            v.cacheLn = -2;
            v.prevNote = -1;
            v.snapPending = true;
        }
        designPhase = 0;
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
            if (++sinceDesign >= envN / 4) { sinceDesign = 0; designPhase = 0; designThroat(); }
            else ++designPhase;
            fir.tick();
            const float bLast = core.advanceBypass (false);
            const float idEff = idW + (1.0f - idW) * bLast;
            const float leadMul = solo > 0 ? 0.0f : leadGain;
            const float wetL = leadMul * fir.process (0, idEff * idL + (1.0f - idEff) * accL);
            const float wetR = leadMul * fir.process (1, idEff * idR + (1.0f - idEff) * accR);
            duckSm.setTarget (core.voicingTarget());
            const float duck = duckSm.next();
            float hL = 0.0f, hR = 0.0f;
            for (int k = 0; k < kVoices; ++k)
                if (hv[k].run) harmonySample (hv[k], k, tOut, Pout, duck, hL, hR);
            const float dryL = dryLine[0].read (lookahead + firDelay + 1), dryR = dryLine[1].read (lookahead + firDelay + 1);
            left[i] = dryL + m * (wetL + hL - dryL);
            right[i] = dryR + m * (wetR + hR - dryR);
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
        ++notesVer;
    }
    void noteOff (int note)
    {
        int k = 0;
        for (int i = 0; i < numNotes; ++i)
            if (notes[i] != note) notes[k++] = notes[i];
        numNotes = k;
        ++notesVer;
    }
    void allNotesOff() { numNotes = 0; ++notesVer; }

    /** Graph capture (Task 8). The engine's input sample count and the host sample time at the start of the block map each analysis
        hop to the host timeline. Nothing here allocates. */
    void setTransport (const Transport& t) override
    {
        hostAtBlock = t.timeInSamples;
        coreAtBlock = core.now();
        hostPlaying = t.playing;
    }
    /** While on (and the host plays) every analysis hop is logged: host sample of the window centre, raw pitch (0 = unvoiced), confidence. */
    void setCapture (bool on) { capture.store (on, std::memory_order_relaxed); }
    /** Graph mode (Task 9): the note list the audio thread reads (set at the start of every block; nullptr = none). */
    void setGraph (const GraphSnapshot* g) { graph = g; }
    PitchLog& pitchLog() { return log; }
    const PitchLog& pitchLog() const { return log; }
    int droppedGrains() const
    {
        int d = voice.droppedGrains();
        for (const auto& v : hv) d += v.voice.droppedGrains();
        return d;
    }

private:
    std::atomic<bool> capture { false };
    PitchLog log;
    std::int64_t hostAtBlock = 0;
    double coreAtBlock = 0.0;
    bool hostPlaying = false;
    const GraphSnapshot* graph = nullptr;
    bool curveTail = false; // a drawn span was just left and its correction has not died away yet
    static constexpr int kMaxNotes = 16, kRecs = 64, kRunHops = 3;
    static constexpr float kGraphEditMidi = 1.0e-3f; // a graph note whose target is within this of its detected pitch is untouched
    static constexpr float kVibratoHz = 1.5f, kConfirmMs = 30.0f, kMinHystCents = 20.0f;
    static constexpr int kVoices = 4;
    static constexpr float kDriftCents = 8.0f, kWanderDb = 0.7f;
    struct Rec { double centre; float outAbs, a, c; int note; float vib; }; // c: the hop's own pitch (cents), to tell a glitched hop from the marks' period; note: the lead's note (-1 none); vib: the vibrato part of the output pitch (cents)

    /** One harmony voice: its own PSOLA voice, FIR (Throat), onset-lag line and humanising generators. */
    struct HState
    {
        PsolaVoice voice;
        FormantFilter fir;
        DelayLine lagLine;
        Smoothed tractSm, gainSm, lagSm;
        PinkDrift drift, wander;
        VoiceVariation var;
        float panL = 0.7071f, panR = 0.7071f, noteC = 0.0f, vibPhase = 0.0f;
        bool run = false, hadNote = false, snapPending = true;
        int cacheLn = -2, cacheNote = -1, cacheNotesVer = -1, cacheParamsVer = -1, prevNote = -1;
    };
    HState hv[kVoices];
    int solo = -1, notesVer = 0, paramsVer = 0, designPhase = 0;
    float vibAmp = 0.0f, vibPow = 0.0f;
    int hLast = -1;

    Params p;
    double sr = 48000.0;
    int lookahead = 960, firDelay = 128, envN = 1024, sinceDesign = 0, tick = 0;
    VoiceCore core;
    PsolaVoice voice;
    FormantFilter fir;
    DelayLine dryLine[2];
    OnePoleHP dcIn[2], detHP;
    Smoothed mixSm, idSm, tractSm, duckSm;
    float leadGain = 1.0f;
    bool firstParams = true, snapPending = true, envOk = false, prepared = false;
    int stagger = 42;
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
        vibPow = vibAmp = 0.0f;
        hLast = -1;
        tgtMidi.store (-1, std::memory_order_relaxed);
        detCents.store (0.0f, std::memory_order_relaxed);
    }

    void pushRec (double centre, float outAbs, float av, float c, int note, float vib)
    {
        recHead = (recHead + 1) % kRecs;
        recs[recHead] = { centre, outAbs, av, c, note, vib };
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
        if (hostPlaying && capture.load (std::memory_order_relaxed))
            log.push ({ hostAtBlock + (std::int64_t) std::llround (h.centre - coreAtBlock), h.voiced && h.P > 0.0f ? (float) (sr / (double) h.P) : 0.0f, h.voiced ? h.conf : 0.0f });
        const double hopLen = 256.0 * sr / 48000.0;
        const double dt = prevCentre > 0.0 ? clampv (h.centre - prevCentre, 1.0, 0.05 * sr) : hopLen;
        prevCentre = h.centre;
        if (! h.voiced)
        {
            unvoicedFor += dt;
            if (unvoicedFor > 0.15 * sr) { inited = false; wasActive = false; curveTail = false; curNote = pendNote = -1; tgtMidi.store (-1, std::memory_order_relaxed); }
            const Rec* last = recCount > 0 ? &recs[recHead] : nullptr;
            run = 0;
            pushRec (h.centre, last ? last->outAbs : 0.0f, last ? last->a : 0.0f, last ? last->c : 0.0f, last ? last->note : -1, last ? last->vib : 0.0f);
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
            if (inited && last) pushRec (h.centre, last->outAbs, last->a, last->c, last->note, last->vib);
            else pushRec (h.centre, c, 0.0f, c, -1, 0.0f);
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
        // Graph mode (Task 9): the target comes from the edited note list at the host time of this hop, not from a scale. An untouched
        // note (target == detected) and everything outside the notes (or with the transport stopped) is left alone: no correction at all.
        const bool graphMode = p.mode == 1;
        float graphTargetC = 0.0f, hopSpeed = p.speedMs, hopNatural = p.natural, slowC = s3;
        int graphHn = -1;
        if (graphMode)
        {
            curNote = -1; pendNote = -1; confirmFor = 0.0;
            hopNatural = 1.0f; // untouched: while a correction is let go of, nothing of the sung contour is removed
            if (p.correct && hostPlaying && graph != nullptr)
            {
                const std::int64_t hostHop = hostAtBlock + (std::int64_t) std::llround (h.centre - coreAtBlock);
                float drawn = 0.0f;
                if (graph->curveAt (hostHop, drawn))
                {
                    // Task 10: a drawn curve wins over the note blocks: followed exactly (Speed 0, Keep vibrato 0). Entering is smoothed by the
                    // 10 ms floor of the correction amount `a`, leaving by the release below.
                    graphHn = (int) std::lround (drawn);
                    curNote = graphHn;
                    graphTargetC = 100.0f * drawn;
                    hopSpeed = 0.0f;
                    hopNatural = 0.0f;
                    curveTail = true;
                }
                else if (const GraphNote* g = graph->noteAt (hostHop))
                {
                    graphHn = (int) std::lround (g->targetMidi);
                    if (std::fabs (g->targetMidi - g->detectedMidi) > kGraphEditMidi)
                    {
                        curNote = graphHn;
                        graphTargetC = 100.0f * g->targetMidi;
                        slowC = 100.0f * g->detectedMidi; // the note's own slow pitch is known in advance: no lag, no leak of the step from the last note
                        hopSpeed = g->speedMs;
                        hopNatural = g->keepVibrato;
                    }
                }
            }
            if (curNote < 0 && curveTail)
            {
                hopSpeed = 10.0f; // leaving a drawn span: let go over 10 ms, and keep the vibrato removed until the correction is gone
                hopNatural = 0.0f;
            }
        }
        else if (! p.correct) curNote = -1;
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
        // the note the harmonies are built on: the corrected note, else the nearest note of the scale (held at the boundaries)
        int hn = graphMode && graphHn >= 0 ? graphHn : curNote;
        if (hn < 0)
        {
            hn = targetNote (midi, hLast, p.key, p.scale, p.customMask, hyst);
            if (hn < 0) hn = (int) std::lround (midi);
        }
        hLast = hn;

        // correction
        const float tgtC = graphMode ? graphTargetC : 100.0f * (float) curNote;
        const float err = curNote >= 0 ? tgtC - slowC : 0.0f;
        const float tol = graphMode ? 0.0f : p.tolCents;
        const bool active = curNote >= 0 && (std::fabs (err) > tol || (wasActive && std::fabs (err) > tol - 2.0f && tol > 0.0f));
        wasActive = active;
        const float aT = active ? 1.0f : 0.0f, eT = active ? err : 0.0f;
        const float tauMs = std::max (hopSpeed, 0.0f);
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
        if (a == 0.0f || ! graphMode) curveTail = false;
        if (fresh)
        {
            // the run began kRunHops - 1 hops ago: give those hops the glide they would have had (they are not yet all heard)
            const float nat = clampv (hopNatural, 0.0f, 1.0f);
            for (int m = 0; m < kRunHops - 1 && m < recCount; ++m)
            {
                Rec& r = recs[(recHead - (kRunHops - 2 - m) + kRecs) % kRecs];
                const double elapsed = (double) (m) * dt;
                const float em = tauMs < 0.5f ? eT : eT * (1.0f - std::exp (-(float) (elapsed / (0.001 * (double) tauMs * sr))));
                r.a = aT;
                r.outAbs = aT > 0.0f ? r.c + aT * (em - (1.0f - nat) * (r.c - slowC)) : r.c;
                r.note = hn;
                r.vib = (r.c - slowC) * (1.0f - aT * (1.0f - nat));
            }
        }
        const float natC = clampv (hopNatural, 0.0f, 1.0f);
        const float d = a * (e - (1.0f - natC) * (c - slowC));
        detCents.store (curNote >= 0 ? c - 100.0f * (float) curNote : 0.0f, std::memory_order_relaxed);
        const float vibOut = (c - slowC) * (1.0f - a * (1.0f - natC));
        const float kv = 1.0f - std::exp (-(float) (dt / (0.5 * sr)));
        vibPow += kv * (vibOut * vibOut - vibPow);
        vibAmp = std::sqrt (2.0f * vibPow);
        pushRec (h.centre, a > 0.0f ? c + d : c, a, c, hn, vibOut);
    }

    /** Interpolated record at input time t (held at either end). False when none exists. */
    bool recAt (double t, float& outAbs, float& av, float& cHop, int& note, float& vibOut) const
    {
        if (recCount == 0) return false;
        const Rec* upper = nullptr;
        for (int k = 0; k < recCount; ++k)
        {
            const Rec& r = recs[(recHead - k + kRecs) % kRecs];
            if (r.centre <= t)
            {
                if (upper == nullptr || upper->centre <= r.centre) { outAbs = r.outAbs; av = r.a; cHop = r.c; note = r.note; vibOut = r.vib; return true; }
                const float w = (float) ((t - r.centre) / (upper->centre - r.centre));
                outAbs = r.outAbs + w * (upper->outAbs - r.outAbs);
                av = r.a + w * (upper->a - r.a);
                cHop = r.c + w * (upper->c - r.c);
                note = upper->note >= 0 ? upper->note : r.note; // the later hop's note: a voice starts with the first voiced hop, not half a hop after it
                vibOut = r.vib + w * (upper->vib - r.vib);
                if (r.a == 0.0f && upper->a == 0.0f) av = 0.0f;
                return true;
            }
            upper = &r;
        }
        const Rec& oldest = recs[(recHead - (recCount - 1) + kRecs) % kRecs];
        outAbs = oldest.outAbs;
        av = oldest.a;
        cHop = oldest.c;
        note = oldest.note;
        vibOut = oldest.vib;
        return true;
    }

    /** Once per cycle: the lead's FIR (and one envelope analysis shared with the voices). The voices' FIRs follow staggered in
        `designHarmony`, so the cycle's cost is spread over the hop. */
    void designThroat()
    {
        const float tract = std::exp2 (tractSm.get());
        bool need = std::fabs (tract - 1.0f) >= 1.0e-4f;
        for (const auto& v : hv)
            if (v.run && std::fabs (std::exp2 (v.tractSm.get()) - 1.0f) >= 1.0e-4f) need = true;
        envOk = need && core.analyseEnvelope();
        if (std::fabs (tract - 1.0f) < 1.0e-4f || ! envOk) { fir.design (core.envelope(), 1.0f); return; }
        fir.designWarp (core.envelope(), { tract, 1.0f });
    }

    void designHarmony (int k)
    {
        HState& v = hv[k];
        const float tract = std::exp2 (v.tractSm.get());
        if (std::fabs (tract - 1.0f) < 1.0e-4f || ! envOk) { v.fir.design (core.envelope(), 1.0f); return; }
        v.fir.designWarp (core.envelope(), { tract, 1.0f });
    }

    void updateRun()
    {
        for (int k = 0; k < kVoices; ++k)
        {
            const bool was = hv[k].run;
            hv[k].run = p.h[k].on && p.mix > 0.0f && solo != 0 && (solo < 0 || solo == k + 1);
            if (! prepared) continue; // prepare() -> reset() sets the state
            if (was && ! hv[k].run) { hv[k].voice.stop(); hv[k].gainSm.snap (0.0f); hv[k].hadNote = false; hv[k].lagLine.reset(); hv[k].fir.reset(); }
            if (! was && hv[k].run) { hv[k].snapPending = true; hv[k].fir.reset(); hv[k].lagLine.reset(); }
        }
    }

    void applyVoiceParams()
    {
        for (int k = 0; k < kVoices; ++k)
        {
            HState& v = hv[k];
            v.tractSm.setTarget (std::log2 (clampv (p.h[k].throat, 0.5f, 2.0f)));
            v.lagSm.setTarget (clampv (p.vary, 0.0f, 1.0f) * v.var.lagMs * 0.001f * (float) sr);
            const float th = (clampv (p.h[k].pan, -1.0f, 1.0f) + 1.0f) * 0.25f * kPi;
            v.panL = std::cos (th);
            v.panR = std::sin (th);
        }
    }

    /** One sample of one harmony voice (mono from the stereo history), ducked by 1 - b, Throat-filtered, lagged, levelled and panned. */
    void harmonySample (HState& v, int k, double tOut, float Pout, float b, float& outL, float& outR)
    {
        if (! v.voice.alive) v.voice.start (tOut);
        float aL = 0.0f, aR = 0.0f;
        v.voice.synthesise (core, tOut, Pout, aL, aR);
        float tr = v.tractSm.next();
        if (std::fabs (tr - v.tractSm.getTarget()) < 1.0e-4f) v.tractSm.snap (v.tractSm.getTarget());
        (void) tr;
        float lg = v.lagSm.next();
        if (std::fabs (lg - v.lagSm.getTarget()) < 1.0e-3f) { v.lagSm.snap (v.lagSm.getTarget()); lg = v.lagSm.getTarget(); }
        if (designPhase == (k + 1) * stagger) designHarmony (k);
        v.fir.tick();
        const float y = v.fir.process (0, 0.5f * (aL + aR) * (1.0f - b));
        v.lagLine.push (y);
        float g = v.gainSm.next();
        if (g < 1.0e-6f && v.gainSm.getTarget() == 0.0f) { v.gainSm.snap (0.0f); g = 0.0f; }
        const float o = g * v.lagLine.readFrac (1.0f + lg);
        outL += o * v.panL;
        outR += o * v.panR;
    }

    /** The note voice k sings for lead note `ln` (cached while the lead note, the held keys and the settings stay the same). */
    int harmonyNote (HState& v, int k, int ln)
    {
        if (v.cacheLn == ln && v.cacheNotesVer == notesVer && v.cacheParamsVer == paramsVer) return v.cacheNote;
        int idx = 0;
        for (int j = 0; j < k; ++j) if (p.h[j].on) ++idx;
        const int iv = p.h[k].interval;
        int sorted[kMaxNotes];
        for (int j = 0; j < numNotes; ++j) sorted[j] = notes[j];
        std::sort (sorted, sorted + numNotes);
        int note = -1;
        switch (p.hSource)
        {
            case 0: note = diatonicShift (ln, iv, p.key, p.scale, p.customMask); break;
            case 1:
            {
                int tones[8], nT = 0;
                chordTones (p.chordRoot, p.chordQuality, sorted, numNotes, tones, nT);
                note = voiceLead (ln, iv, tones, nT, v.prevNote);
                break;
            }
            case 2: note = idx < numNotes ? sorted[idx] : -1; break;
            default: note = ln + iv; break;
        }
        v.cacheLn = ln;
        v.cacheNote = note;
        v.cacheNotesVer = notesVer;
        v.cacheParamsVer = paramsVer;
        if (note >= 0) v.prevNote = note;
        return note;
    }

    /** Every 32 samples: the output period from the control records at the input time being synthesised. */
    void updateTargets()
    {
        core.updateTargets();
        const double tOut = core.now() - (double) lookahead;
        float outAbs = 0.0f, av = 0.0f, cHop = 0.0f, vibOut = 0.0f;
        int ln = -1;
        const bool have = recAt (tOut, outAbs, av, cHop, ln, vibOut);
        const float P = core.period();
        const float cSyn = 100.0f * midiOfPeriod (P, sr);
        float ratio = 1.0f;
        if (have && av > 0.0f && core.voicedNow())
        {
            // absolute target against the marks' period when the hop agrees with it (exact landing), else relative to the hop's pitch
            const float from = std::fabs (cHop - cSyn) < 100.0f ? cSyn : cHop;
            ratio = clampv (std::exp2 ((outAbs - from) / 1200.0f), 1.0f / kMaxRatio, kMaxRatio);
        }
        const bool identity = ! have || av == 0.0f;
        voice.ratioIsOne = std::fabs (ratio - 1.0f) < 1.0e-6f;
        voice.setTargets (std::log2 (P / ratio), 0.0f, ! voice.alive || snapPending);
        idSm.setTarget (identity ? 1.0f : 0.0f);
        updateHarmony (have && ln >= 0 && core.voicedNow(), ln, vibOut, cHop, cSyn, P);
        if (snapPending)
        {
            idSm.snap (idSm.getTarget());
            core.snapTargets();
            snapPending = false;
        }
    }

    /** Every 32 samples, per voice: the note, its glide, drift, vibrato and level, and the grain spacing that gives that pitch. */
    void updateHarmony (bool ok, int ln, float vibOut, float cHop, float cSyn, float P)
    {
        const float vary = clampv (p.vary, 0.0f, 1.0f);
        const double dtMs = 32000.0 / sr;
        for (int k = 0; k < kVoices; ++k)
        {
            HState& v = hv[k];
            if (! v.run) continue;
            const float drift = v.drift.next(), wander = v.wander.next();
            v.vibPhase += 6.2831853f * v.var.vibRateHz * 32.0f / (float) sr;
            if (v.vibPhase > 6.2831853f) v.vibPhase -= 6.2831853f;
            const int note = ok ? harmonyNote (v, k, ln) : -1;
            if (note < 0 || P <= 0.0f)
            {
                v.hadNote = false;
                v.gainSm.setTarget (0.0f);
                v.voice.ratioIsOne = false;
                v.voice.setTargets (std::log2 (std::max (P, 1.0f)), 0.0f, ! v.voice.alive || v.snapPending);
                if (v.snapPending) { v.gainSm.snap (0.0f); v.snapPending = false; }
                continue;
            }
            const float noteT = 100.0f * (float) note;
            if (! v.hadNote) { v.noteC = noteT; v.hadNote = true; }
            else
            {
                const double tauMs = (double) std::max (p.speedMs, 0.0f) + (double) vary * (double) v.var.glideMs;
                v.noteC = tauMs < 0.5 ? noteT : v.noteC + (noteT - v.noteC) * (1.0f - std::exp (-(float) (dtMs / tauMs)));
            }
            const float own = v.var.vibDepth * vibAmp * std::sin (v.vibPhase);
            const float cents = v.noteC + vibOut + vary * (kDriftCents * drift + own - vibOut);
            const float from = std::fabs (cHop - cSyn) < 100.0f ? cSyn : cHop;
            const float ratio = clampv (std::exp2 ((cents - from) / 1200.0f), 1.0f / kMaxRatio, kMaxRatio);
            v.voice.ratioIsOne = false; // free-running grains: no wait for a mark at onsets (mark-locked starts up to 2.25 periods later)
            v.voice.setTargets (std::log2 (P / ratio), 0.0f, ! v.voice.alive || v.snapPending);
            v.gainSm.setTarget (dbToGain (p.h[k].levelDb + vary * kWanderDb * wander));
            if (v.snapPending) { v.gainSm.snap (v.gainSm.getTarget()); v.snapPending = false; }
        }
    }
};
} // namespace ptfx
