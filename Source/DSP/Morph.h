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
#include "Vocoder.h"
#include "VoiceCore.h"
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
    static constexpr int kMaxGrains = PsolaVoice::kMaxGrains;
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

    // The analysis classes live in VoiceCore.h; the names stay here for the callers and tests.
    using PitchDetector = VoiceCore::PitchDetector;
    using TransientDetector = VoiceCore::TransientDetector;
    using PeriodTracker = VoiceCore::PeriodTracker;

    /** Current unvoiced/transient bypass weight 0..1 (1 = the wet path is the delayed input). */
    float bypassWeight() const { return core.bypassWeight(); }
    /** Voice period tracked over the detector hops, in samples (0 = unvoiced). */
    float trackedPeriod() const { return core.trackedPeriod(); }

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
        core.prepare (sr, kSlots + 1);
        fir.prepare (sr, envN);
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
            v.psola.prepare (sr, core);
            v.gSm.prepare (sr, 20.0f);
        }
        logASm.prepare (sr, 20.0f);
        vocSm.prepare (sr, 20.0f);
        vocAlphaSm.prepare (sr, 20.0f);
        voc.prepare (sr);
        voc.setNotes (active, numActive); // keys held across a sample-rate change stay held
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
        for (auto& t : tube) t.reset();
        for (auto& v : voices) v.psola.reset();
        voc.reset();
        vocRunning = false;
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

            // 2. DC removal, then the shared voice analysis (history, pitch detector, onsets, marks; it listens to the undriven input)
            const float vl = dcIn[0].process (ul), vr = dcIn[1].process (ur);
            dryLine[0].push (xl); // raw input for Mix, delayed by latency() below
            dryLine[1].push (xr);
            const float dm = detHP.process (0.5f * (xl + xr));
            core.analyse (dm, vl, vr, p.mode != Mode::robot); // Robot (a monotone) keeps only the voicing bypass

            // 4. synthesis: every voice schedules and sums its own grains (marks are shared, grain pools are not)
            const double tOut = core.now() - (double) lookahead; // the output time being produced; its input time is the same number
            const float Pout = core.nextPeriod();
            float accL = 0.0f, accR = 0.0f;
            for (auto& v : voices)
            {
                if (v.note < 0 && &v != &voices[kSlots]) continue;
                const bool run = v.on || v.gSm.get() > 1.0e-4f;
                if (! run) { v.psola.stop(); continue; }
                if (! v.psola.alive) v.psola.start (tOut);
                const float g = v.gSm.next();
                float vl = 0.0f, vr = 0.0f;
                v.psola.synthesise (core, tOut, Pout, vl, vr);
                accL += g * vl;
                accR += g * vr;
            }

            // 5. identity cross-fade and mix
            float idW = idSm.next();
            const float idT = idSm.getTarget();
            if (std::fabs (idW - idT) < 1.0e-4f) { idSm.snap (idT); idW = idT; }
            float m = mixSm.next();
            if (p.mix <= 0.0f && m < 1.0e-4f) { mixSm.snap (0.0f); m = 0.0f; }

            const float idL = core.read (0, lookahead + 1), idR = core.read (1, lookahead + 1);
            // 6. formant stage: the envelope filter (an exact delay of firDelay samples when Formant is 0)
            const float alpha = std::exp2 (logASm.next());
            if (std::fabs (logASm.get() - logASm.getTarget()) < 1.0e-4f) logASm.snap (logASm.getTarget());
            if (++sinceDesign >= envN / 4) { sinceDesign = 0; designFormant (alpha); }
            fir.tick();
            // 6b. bypass: unvoiced and transient spans read the delayed input (the same delay as the identity path)
            const float bLast = core.advanceBypass (p.mode == Mode::robot);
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
                vo = vg * voc.process (0.5f * (core.read (0, lookahead + firDelay + 1) + core.read (1, lookahead + firDelay + 1)));
            }
            else if (vocRunning) { vocRunning = false; voc.clearFilters(); }
            const float keep = 1.0f - vg;
            const float wetL = fir.process (0, keep * (idEff * idL + (1.0f - idEff) * accL)) + vo;
            const float wetR = fir.process (1, keep * (idEff * idR + (1.0f - idEff) * accR)) + vo;
            const float dryL = dryLine[0].read (lookahead + firDelay + 1), dryR = dryLine[1].read (lookahead + firDelay + 1);
            left[i] = dryL + m * (wetL - dryL);
            right[i] = dryR + m * (wetR - dryR);
            core.advance();
        }
    }


    /** PSOLA look-ahead: 20 ms. The wet path reads the voice this far in the past so grains can be centred on marks. */
    static int lookaheadFor (double sr) { return VoiceCore::lookaheadFor (sr); }
    /** Envelope FFT size: next power of two >= the look-ahead. */
    static int fftSizeFor (double sr) { return VoiceCore::fftSizeFor (sr); }
    /** Total delay of the wet and dry paths: look-ahead plus the formant filter's half length (FFT size / 8). */
    static int latencyFor (double sr) { return VoiceCore::latencyFor (sr); }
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
    int droppedGrains() const
    {
        int total = 0;
        for (const auto& v : voices) total += v.psola.droppedGrains();
        return total;
    }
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
    static constexpr int kMaxNotes = 16;

    /** One chord voice: a PSOLA voice on the shared core plus its note and gain. Slots 0..kSlots-1 play held notes; slot kSlots is
        the Pitch-knob voice (no key held). */
    struct Voice
    {
        int note = -1;            // MIDI note of a note slot (-1 free)
        bool held = false;        // the note is in the active set (the last kMaxVoices held keys)
        bool on = false;          // wants to be heard through PSOLA (sets the gain target)
        float ratio = 1.0f;
        Smoothed gSm;
        PsolaVoice psola;
    };
    static constexpr int kSlots = 2 * kMaxVoices; // 4 active notes plus the ones still fading out

    Params p;
    double sr = 44100.0;
    int lookahead = lookaheadFor (44100.0), firDelay = fftSizeFor (44100.0) / 8;
    VoiceCore core;
    DelayLine dryLine[2];
    FormantFilter fir;
    int envN = fftSizeFor (44100.0), sinceDesign = 0;
    OnePoleHP dcIn[2], detHP;
    TubeStage tube[2];
    float tubeNorm = 1.0f;
    Smoothed driveSm, mixSm, idSm, logASm;
    Voice voices[kSlots + 1];
    int tick = 0;
    ChannelVocoder voc;
    Smoothed vocSm, vocAlphaSm;
    bool vocRunning = false;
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
            if (v.note >= 0 && ! v.psola.alive) v.note = -1;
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
                slot->psola.alive = false;
            }
            if (slot->note != active[a]) { slot->note = active[a]; slot->psola.alive = false; slot->gSm.snap (0.0f); }
            slot->held = true;
        }
        voc.setNotes (active, numActive);
        packedNotes.store (packed, std::memory_order_relaxed);
        tick = 0; // recompute the voice targets at the next sample
    }

    /** Once per hop: envelope of the mono voice centred on the input time being filtered (now - look-ahead), then the next
        filter set. Skipped (exact delay) when alpha is 1 or the frame is silent. */
    void designFormant (float alpha)
    {
        if (std::fabs (alpha - 1.0f) < 1.0e-4f || ! core.analyseEnvelope()) { fir.design (core.envelope(), 1.0f); return; }
        fir.design (core.envelope(), alpha);
    }

    /** Works out the output period (spacing of grains) and read speed from the voice and the settings. */
    void updateTargets()
    {
        core.updateTargets();
        const bool voiced = core.voicedNow();
        const float P = core.period();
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
            v.psola.ratioIsOne = std::fabs (v.ratio - 1.0f) < 1.0e-6f;
            // Link on: grains are read at the pitch ratio. Link off: grains keep the envelope (f = 1) and the envelope stage moves it.
            const float f = p.link ? clampv (v.ratio, 0.25f, 4.0f) : 1.0f;
            if (v.on) { meanLogRatio += std::log2 (v.ratio); ++counted; }
            v.psola.setTargets (std::log2 (P / v.ratio), std::log2 (f), ! v.psola.alive || snapPending);
            if (snapPending) v.gSm.snap (v.gSm.getTarget());
        }
        if (counted > 0) meanLogRatio /= (float) counted;

        // Link on: the shared envelope stage follows the bypassed (unvoiced / transient) part, alpha = ratio^b (Ruling 7); with a chord
        // the mean of the voices' ratios (one filter serves them all)
        const float alpha = p.link ? clampv (std::exp2 (meanLogRatio * core.bypassWeight()), 0.5f, 2.0f) : clampv (std::exp2 (p.formant / 12.0f), 0.5f, 2.0f);
        // Formant alone no longer leaves the identity path: the envelope stage does it (Ruling A2).
        const bool identity = p.mode == Mode::transpose && ! chord && std::fabs (p.pitch) < 0.005f;

        logASm.setTarget (std::log2 (alpha));
        idSm.setTarget (identity ? 1.0f : 0.0f);
        if (snapPending)
        {
            logASm.snap (logASm.getTarget());
            idSm.snap (idSm.getTarget());
            core.snapTargets();
            vocSm.snap (vocSm.getTarget());
            vocAlphaSm.snap (vocAlphaSm.getTarget());
            snapPending = false;
        }
    }

    static float midiToHz (float note) { return 440.0f * std::exp2 ((note - 69.0f) / 12.0f); }
};
} // namespace ptfx
