// ProTunez FX Toys — beat-synced stutter (v0.6 Task 14). Pure C++ (no JUCE).
// A slice repeater: one slice of the input, one grid note long, starts on the host grid (Ruling 14) and is played N times.
// Repeat 0 is the live input itself (it is being recorded, so the stutter adds no latency); repeats 1..N-1 play the
// recorded slice with a per-repeat decay, a pitch glide and optional reversal, then the live sound returns (Ruling 20: Hold
// and MIDI start at the press on a free grid at the host tempo, the bar triggers need a playing transport).
// Methods: beat-synchronous looping and gated slice repetition as in any sampler or beat-repeat; band-limited resampling by
// a Kaiser-windowed sinc (Smith & Gossett 1984) for the glide (the kernel is stretched when a repeat reads faster than it
// was written); 2 ms raised-cosine edges (Hann ramp) so no slice edge clicks.
#pragma once
#include "Common.h"
#include "SincReader.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace ptfx
{
class Stutter
{
public:
    enum class Trigger { hold = 0, everyBar, every2Bars, every4Bars, midi };
    struct Params
    {
        bool on = false;
        int note = 3;                       // 0..6: 1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32, 1/64
        Trigger trig = Trigger::hold;
        int repeats = 8;                    // 1..64
        float gate = 0.9f, glideSt = 0, decayDb = 0;
        bool reverse = false;
    };

    static constexpr int kNumNotes = 7;

    /** Length of one slice in samples (not rounded); the 7 note values are in beats of 1/4 note. */
    static double sliceSamples (int note, double bpm, double sr)
    {
        static const double beats[kNumNotes] = { 1.0, 0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125, 0.0625 };
        return beats[clampv (note, 0, kNumNotes - 1)] * 60.0 / bpm * sr;
    }

    void setParams (const Params& p) { params = p; }

    void prepare (double sampleRate, int /*maxBlock*/)
    {
        sr = sampleRate;
        SincReader::warm();
        pad = SincReader::reach (4.0) + 3;
        maxSlice = (int) std::ceil (2.0 * sr) + 2;      // 1/4 note at 30 BPM
        ringL.allocate (maxSlice + 2 * pad + 8);
        ringR.allocate (maxSlice + 2 * pad + 8);
        edge = std::max (1, (int) std::lround (0.002 * sr));
        reset();
    }

    void reset()
    {
        state = State::idle; rep = 0; t = 0; e = 0; pendingPress = false;
        ringL.reset(); ringR.reset();
        repIdx.store (-1);
    }

    void setTransport (const Transport& tp) { tr = tp; ppqBlock = tp.ppq; }

    void press() { pendingPress = true; }
    void release()
    {
        pendingPress = false;
        if (state == State::active) { state = State::ending; e = 0; }
    }

    int repeatIndex() const { return repIdx.load(); }
    bool active() const { return state != State::idle; }
    int clampedSlices() const { return clamped; }
    int outOfSliceReads() const { return badReads; }

    void process (float* l, float* r, int n)
    {
        if (! params.on)
        {
            if (state == State::active) { state = State::ending; e = 0; }
            pendingPress = false;
        }
        const double bpm = tr.bpm > 0.0 ? tr.bpm : 120.0, bps = bpm / (60.0 * sr);
        int trigAt = -1;
        if (state == State::idle && params.on)
        {
            if (pendingPress && (params.trig == Trigger::hold || params.trig == Trigger::midi)) trigAt = 0;
            else if (tr.playing && (params.trig == Trigger::everyBar || params.trig == Trigger::every2Bars || params.trig == Trigger::every4Bars))
            {
                const double grid = params.trig == Trigger::everyBar ? 4.0 : params.trig == Trigger::every2Bars ? 8.0 : 16.0;
                const double k = std::ceil (ppqBlock / grid - 1.0e-9);
                const double off = std::ceil ((k * grid - ppqBlock) / bps - 1.0e-6);
                if (off < (double) n) trigAt = (int) std::max (0.0, off);
            }
        }
        pendingPress = false;

        if (state != State::idle || trigAt >= 0)
        {
            for (int i = 0; i < n; ++i)
            {
                if (state == State::idle)
                {
                    if (i != trigAt) continue;
                    begin (bpm);
                }
                const float inL = l[i], inR = r[i];
                float sl = 0.0f, sr2 = 0.0f;
                produce (inL, inR, sl, sr2);
                if (state == State::active) { l[i] = sl; r[i] = sr2; }
                else
                {
                    const float a = (float) e / (float) edge;
                    l[i] = inL * a + sl * (1.0f - a);
                    r[i] = inR * a + sr2 * (1.0f - a);
                    if (++e >= edge) { state = State::idle; repIdx.store (-1); }
                }
            }
        }
        ppqBlock += (double) n * bps;
    }

private:
    enum class State { idle, active, ending };

    void begin (double bpm)
    {
        run = params;
        double sd = sliceSamples (run.note, bpm, sr);
        S = (int) std::llround (sd);
        if (S > maxSlice) { S = maxSlice; ++clamped; }
        S = std::max (S, 16);
        N = clampv (run.repeats, 1, 64);
        gateLen = clampv ((int) std::llround ((double) clampv (run.gate, 0.0f, 1.0f) * S), 1, S);
        glide = clampv (run.glideSt, -24.0f, 24.0f);
        ringL.reset(); ringR.reset();
        for (int i = 0; i < pad; ++i) { ringL.push (0.0f); ringR.push (0.0f); }
        rep = 0; t = 0; gain = 1.0f; ratio = 1.0;
        setRepeatLength();
        state = State::active; e = 0;
        repIdx.store (0);
    }

    /** Raised-cosine edges around the sounding part of a repeat (repLen samples: the gate, or less when a glide up or a
        reverse read runs out of slice first). Repeat 0 is the live input, so it has no fade-in. */
    void setRepeatLength()
    {
        const int readable = ratio <= 1.0 ? S : std::max (1, (int) std::floor ((double) (S - 1) / ratio));
        repLen = std::max (1, std::min (gateLen, readable));
        fade = std::max (1, std::min (edge, repLen / 2));
    }

    float window (int tt, int j) const
    {
        if (tt >= repLen) return 0.0f;
        float w = 1.0f;
        if (j > 0 && tt < fade) w *= 0.5f - 0.5f * std::cos (kPi * (float) tt / (float) fade);
        const int g0 = repLen - fade;
        if (tt >= g0) w *= 0.5f + 0.5f * std::cos (kPi * (float) (tt - g0) / (float) fade);
        return w;
    }

    void read (double p, float& a, float& b)
    {
        if (p < 0.0 || p > (double) (S - 1)) { a = b = 0.0f; return; }   // a glide up runs out of slice: silence
        const double d = (double) (pad + S) - p;
        if (d < (double) (pad + 1) - 1.0e-9 || d > (double) (pad + S) + 1.0e-9) { ++badReads; a = b = 0.0f; return; }
        if (ratio == 1.0)
        {
            const int di = (int) std::lround (d);
            a = ringL.at (di); b = ringR.at (di);
        }
        else
        {
            const double sc = std::max (1.0, ratio);
            a = SincReader::read (ringL, d, sc); b = SincReader::read (ringR, d, sc);
        }
    }

    void produce (float inL, float inR, float& sl, float& sr2)
    {
        if (rep >= N) { sl = sr2 = 0.0f; return; }
        const float w = window (t, rep);
        if (rep == 0)
        {
            ringL.push (inL); ringR.push (inR);
            sl = inL * w; sr2 = inR * w;
        }
        else
        {
            float a, b;
            const double step = (double) t * ratio;
            read (run.reverse ? (double) (S - 1) - step : step, a, b);
            const float g = w * gain;
            sl = a * g; sr2 = b * g;
        }
        if (++t >= S)
        {
            if (rep == 0) for (int i = 0; i < pad; ++i) { ringL.push (0.0f); ringR.push (0.0f); }
            ++rep; t = 0;
            if (rep >= N) { if (state == State::active) { state = State::ending; e = 0; } }
            else
            {
                gain = std::pow (10.0f, -std::max (0.0f, run.decayDb) * (float) rep / 20.0f);
                ratio = std::fabs (glide) < 1.0e-6f ? 1.0 : std::pow (2.0, (double) glide * (double) rep / (double) N / 12.0);
                setRepeatLength();
                repIdx.store (rep);
            }
        }
    }

    Params params, run;
    Transport tr;
    double sr = 48000.0, ppqBlock = 0.0, ratio = 1.0;
    Ring ringL, ringR;
    int pad = 90, maxSlice = 96002, edge = 96, S = 0, N = 0, gateLen = 0, repLen = 1, fade = 1, rep = 0, t = 0, e = 0, clamped = 0, badReads = 0;
    float gain = 1.0f, glide = 0.0f;
    State state = State::idle;
    bool pendingPress = false;
    std::atomic<int> repIdx { -1 };
};
} // namespace ptfx
