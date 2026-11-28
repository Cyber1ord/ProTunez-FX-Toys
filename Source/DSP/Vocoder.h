// ProTunez FX Toys — channel vocoder for the Voice Morph Robot mode.
// Pure C++ (no JUCE). A Dudley-style channel vocoder (Dudley 1939; see also Gold and Rabiner): the modulator (the voice)
// goes through a bank of 20 band-pass filters, each band's level is followed by a rectifier and a low-pass, and that
// level scales the same band of a carrier. The carrier is one band-limited sawtooth per held note (PolyBLEP,
// Valimaki and Huovilainen 2007), so the voice's vowels are heard on the notes that are played.
#pragma once

#include "Common.h"
#include <algorithm>
#include <cmath>

namespace ptfx
{
class ChannelVocoder
{
public:
    static constexpr int kBands = 20;
    static constexpr int kOscs = 8; // 4 held notes plus the ones still fading out

    void prepare (double sampleRate)
    {
        sr = sampleRate;
        const double top = std::min (8000.0, 0.45 * sr / 2.0); // analysis bands end at 8 kHz; with Formant +12 the carrier bands stay under 0.45 sr
        const double lo = 100.0, ratio = std::pow (top / lo, 1.0 / (double) (kBands - 1));
        for (int b = 0; b < kBands; ++b)
        {
            anaHz[b] = (float) (lo * std::pow (ratio, (double) b));
            anaA[b].set (Biquad::Type::bandPass, anaHz[b], kQa, 0.0f, sr);
            anaB[b] = anaA[b];
            eq[b].prepare (sr, 20.0f);
            eq[b].snap (0.0f);
        }
        envCoeff = 1.0f - (float) std::exp (-2.0 * (double) kPi * 35.0 / sr);
        for (auto& o : oscs) { o.note = -1; o.wanted = false; o.phase = 0.0; o.gain.prepare (sr, 20.0f); o.gain.snap (0.0f); }
        alpha = -1.0f;
        eqValid = false;
        setFormant (1.0f);
        reset();
    }

    /** Clears the filters, the envelopes and the oscillator phases. The notes set with setNotes stay. */
    void reset()
    {
        clearFilters();
        for (auto& o : oscs) { o.phase = 0.0; o.gain.snap (o.wanted ? o.gain.getTarget() : 0.0f); }
        for (int b = 0; b < kBands; ++b) eq[b].snap (eq[b].getTarget());
    }

    /** Clears the filters and envelopes only (oscillator phases keep running), so the vocoder can start cold without a bump. */
    void clearFilters()
    {
        for (int b = 0; b < kBands; ++b)
        {
            anaA[b].reset(); anaB[b].reset(); synA[b].reset(); synB[b].reset();
            env1[b] = env2[b] = 0.0f;
        }
    }

    /** The carrier: one PolyBLEP saw per note, each at 1/sqrt(count). A note that stays keeps its oscillator (and phase);
        a note that goes fades out over 20 ms before its oscillator is free again. */
    void setNotes (const int* notes, int count)
    {
        count = clampv (count, 0, 4);
        if (count == 0) eqValid = false; // the next first key starts with its equalisation in place
        for (auto& o : oscs) o.wanted = false;
        const float g = count > 0 ? 1.0f / std::sqrt ((float) count) : 0.0f;
        for (int i = 0; i < count; ++i)
        {
            Osc* o = nullptr;
            for (auto& c : oscs) if (c.note == notes[i] && ! c.wanted) { o = &c; break; }
            if (o == nullptr)
            {
                for (auto& c : oscs) if (c.note < 0) { o = &c; break; }
                if (o == nullptr) // all busy fading out: take the quietest
                {
                    o = &oscs[0];
                    for (auto& c : oscs) if (! c.wanted && (o->wanted || c.gain.get() < o->gain.get())) o = &c;
                }
                o->gain.snap (0.0f);
                o->note = notes[i];
                o->inc = std::min (0.45, 440.0 * std::pow (2.0, ((double) notes[i] - 69.0) / 12.0) / sr);
            }
            o->wanted = true;
            o->gain.setTarget (g);
        }
        for (auto& o : oscs) if (! o.wanted) o.gain.setTarget (0.0f);
        updateEq();
    }

    /** Moves the carrier's band centres (the voice's formants) by alpha, 0.5..2. */
    void setFormant (float a)
    {
        a = clampv (a, 0.5f, 2.0f);
        if (std::fabs (a - alpha) < 1.0e-4f) return;
        alpha = a;
        for (int b = 0; b < kBands; ++b)
        {
            synHz[b] = std::min (anaHz[b] * alpha, (float) (0.45 * sr));
            synA[b].set (Biquad::Type::bandPass, synHz[b], kQ, 0.0f, sr);
            synB[b].set (Biquad::Type::bandPass, synHz[b], kQ, 0.0f, sr); // set() keeps the filter state: no click when the centres move
        }
        updateEq();
    }

    /** Centre of carrier band b in Hz (analysis centre times the Formant factor). */
    float bandCentreHz (int b) const { return synHz[clampv (b, 0, kBands - 1)]; }

    /** One sample: mono voice in, mono vocoder out. */
    float process (float modulator)
    {
        float carrier = 0.0f;
        for (auto& o : oscs)
        {
            if (o.note < 0) continue;
            const float g = o.gain.next();
            if (! o.wanted && g < 1.0e-4f) { o.note = -1; o.gain.snap (0.0f); continue; }
            const float t = (float) o.phase, dt = (float) o.inc;
            carrier += g * (2.0f * t - 1.0f - polyBlep (t, dt));
            o.phase += o.inc;
            if (o.phase >= 1.0) o.phase -= 1.0;
        }

        float out = 0.0f;
        for (int b = 0; b < kBands; ++b)
        {
            const float a = anaB[b].process (anaA[b].process (modulator));
            env1[b] = undenorm (env1[b] + envCoeff * (std::fabs (a) - env1[b]));
            env2[b] = undenorm (env2[b] + envCoeff * (env1[b] - env2[b]));
            out += synB[b].process (synA[b].process (carrier)) * env2[b] * eq[b].next();
        }
        return out;
    }

private:
    static constexpr float kQa = 4.3f;     // analysis bands: 1/3 octave, cross at their -3 dB points
    static constexpr float kQ = 2.4f;      // carrier bands: wider, so a low note still has a harmonic in every band
    static constexpr float kMakeup = 1.6f; // the rectified mean of a sine is 0.64 of its peak: this puts each band's level near the voice's

    struct Osc { int note = -1; bool wanted = false; double phase = 0.0, inc = 0.0; Smoothed gain; };

    /** Carrier band equalisation. A saw's harmonics fall as 2/(pi k), so the carrier's power in a band depends on the notes and
        on the band: with at most one harmonic in the band it is (2/pi^2)/k^2 (k = band centre / f0), with m = 0.64 k / Q harmonics
        in it m times that. Each band is scaled by 1/sqrt (mean power of the notes) so the voice's spectral shape, not the saw's tilt,
        is what is heard. Only while a note is held, so a fading carrier keeps its level. */
    void updateEq()
    {
        int n = 0;
        double hz[kOscs];
        for (auto& o : oscs) if (o.note >= 0 && o.wanted) hz[n++] = o.inc * sr;
        if (n == 0) return;
        for (int b = 0; b < kBands; ++b)
        {
            double P = 0.0;
            for (int i = 0; i < n; ++i)
            {
                const double k = std::max (1.0, (double) synHz[b] / hz[i]);
                P += (2.0 / (9.869604401089358 * k * k)) * std::max (1.0, 0.64 * k / (double) kQ);
            }
            eq[b].setTarget (kMakeup * (float) std::sqrt ((double) n / P));
            if (! eqValid) eq[b].snap (eq[b].getTarget());
        }
        eqValid = true;
    }

    static float polyBlep (float t, float dt)
    {
        if (t < dt) { t /= dt; return t + t - t * t - 1.0f; }
        if (t > 1.0f - dt) { t = (t - 1.0f) / dt; return t * t + t + t + 1.0f; }
        return 0.0f;
    }

    double sr = 48000.0;
    float alpha = 1.0f, envCoeff = 0.01f;
    float anaHz[kBands] {}, synHz[kBands] {}, env1[kBands] {}, env2[kBands] {};
    Smoothed eq[kBands];
    bool eqValid = false;
    Biquad anaA[kBands], anaB[kBands], synA[kBands], synB[kBands];
    Osc oscs[kOscs];
};
} // namespace ptfx
