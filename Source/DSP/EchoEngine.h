// ProTunez FX Toys — the "Clear" echo engines (v0.6 Task 11).
// Seven engines that keep their highs: every read of the echo line goes through the windowed-sinc SincReader, every
// filter in the loop is flat to 0.45 * sr (4th-order low-passes), the Cut filters switch off at their end stops, and saturation is
// bypassed at 0 (the highs are saturated less than the mids through a pre/de-emphasis pair when it is on).
//   1 Clear Tape   tape with pre/de-emphasis around the saturator, gap loss at 0.45 * sr, head bump, wow and flutter
//   2 Clear Analog bucket-brigade style: emphasis, soft clip, clock jitter, anti-alias at 18 kHz, gated clock noise on the output
//   3 Pitch        rotating-head shifter in the loop (shimmer) or on the output only
//   4 Voice Pitch  Voice Morph's PSOLA voice (formants kept) once, before the line
//   5 Reverse      each echo-time segment read backwards, raised-cosine cross-fades
//   6 Ghost        single-sideband frequency shifter in the loop: every repeat moves by Shift Hz
//   7 Ratio        four taps at T, T r, T r^2, T r^3 (or T, 2T, 3T, 4T for 1:1)
// Echo owns one instance; Style (engine 0) never touches it.
#pragma once

#include "Analog.h"
#include "Common.h"
#include "HeadShifter.h"
#include "Hilbert.h"
#include "Morph.h"
#include "SincReader.h"
#include <cmath>
#include <vector>

namespace ptfx
{
class EchoEngines
{
public:
    enum Engine { style = 0, clearTape, clearAnalog, pitch, voicePitch, reverse, ghostEngine, ratio, numEngines };
    static constexpr int kNumRatios = 6;
    static constexpr int kChunk = 1024;
    static float ratioValue (int idx)
    {
        static const float r[kNumRatios] = { 2.0f, 1.5f, 4.0f / 3.0f, 1.25f, 1.6180340f, 1.0f };
        return r[clampv (idx, 0, kNumRatios - 1)];
    }
    static const char* engineName (int e)
    {
        static const char* n[numEngines] = { "Style", "Clear Tape", "Clear Analog", "Pitch", "Voice Pitch", "Reverse", "Ghost", "Ratio" };
        return n[clampv (e, 0, (int) numEngines - 1)];
    }

    struct Cfg
    {
        int engine = style;
        float semitones = 12.0f, fineCents = 0.0f;
        bool pitchLoop = true;
        float ghostHz = 0.0f;
        int ratioIdx = 1;
        float windowMs = 80.0f;
        float saturation = 0.0f;
        float lowCutHz = 20.0f, highCutHz = 20000.0f;
    };

    void prepare (double sampleRate, int maxLineSamples)
    {
        sr = sampleRate;
        SincReader::warm();
        v.allocate (maxLineSamples);
        in.allocate (maxLineSamples);
        offs.allocate ((int) (0.03 * sr) + 8 + SincReader::minDelay());
        shifter.prepare (sr);
        freqShift.prepare (sr);
        morph.prepare (sr, kChunk);
        vpL.assign ((size_t) kChunk, 0.0f); vpR.assign ((size_t) kChunk, 0.0f);
        envRel = (float) std::exp (-1.0 / (0.05 * sr));
        cfgApplied = false;
        lastVpSt = -999.0f;
        prepared = true;
        configure (cfg);
        reset();
    }

    void reset()
    {
        v.reset(); in.reset(); offs.reset();
        shifter.reset(); freqShift.reset(); morph.reset();
        for (auto* f : { &lc[0], &lc[1], &hc[0], &hc[1], &preE, &deE, &gap[0], &gap[1], &aa[0], &aa[1], &bump }) f->reset();
        dcb.reset();
        satEnv = 0.0f;
        lfoA = lfoB = 0.0; wowRate = 1.0f;
        cnt = 1 << 30; headSel = 0;
        for (auto& h : heads) h = Head {};
        nzEnv = 0.0f;
    }

    void configure (const Cfg& c)
    {
        const bool engineChanged = ! cfgApplied || c.engine != cfg.engine;
        cfg = c;
        cfgApplied = true;
        sat = clampv (c.saturation, 0.0f, 1.0f);
        lcOn = c.lowCutHz > 20.5f;
        hcOn = c.highCutHz < 19900.0f;
        for (int k = 0; k < 2; ++k)
        {
            lc[k].set (Biquad::Type::highPass, clampv (c.lowCutHz, 20.0f, 2000.0f), 0.707f, 0.0f, sr);
            hc[k].set (Biquad::Type::lowPass, clampv (c.highCutHz, 500.0f, 20000.0f), 0.707f, 0.0f, sr);
        }
        preE.set (Biquad::Type::highShelf, 3000.0f, 0.7f, 6.0f, sr);
        deE.set (Biquad::Type::highShelf, 3000.0f, 0.7f, -6.0f, sr);
        bump.set (Biquad::Type::peak, 70.0f, 1.3f, 1.5f, sr);
        const float gapHz = 0.45f * (float) sr, aaHz = std::min (18000.0f, 0.45f * (float) sr);
        gap[0].set (Biquad::Type::lowPass, gapHz, 0.5412f, 0.0f, sr);   // 4th-order Butterworth: flat to the top
        gap[1].set (Biquad::Type::lowPass, gapHz, 1.3066f, 0.0f, sr);
        aa[0].set (Biquad::Type::lowPass, aaHz, 0.5412f, 0.0f, sr);
        aa[1].set (Biquad::Type::lowPass, aaHz, 1.3066f, 0.0f, sr);
        const float st = c.semitones + c.fineCents * 0.01f;
        shifter.setShift (clampv (st, -24.0f, 24.0f), clampv (c.windowMs, 20.0f, 250.0f));
        freqShift.setShiftHz (clampv (c.ghostHz, -500.0f, 500.0f));
        vpSt = clampv (st, -12.0f, 12.0f);
        if (vpSt != lastVpSt)
        {
            lastVpSt = vpSt;
            Morph::Params mp;
            mp.pitch = vpSt; mp.formant = 0.0f; mp.link = false; mp.mode = Morph::Mode::transpose; mp.drive = 0.0f; mp.mix = 1.0f;
            morph.setParams (mp);
        }
        if (engineChanged && prepared) { v.reset(); in.reset(); offs.reset(); shifter.reset(); freqShift.reset(); morph.reset(); cnt = 1 << 30; for (auto& h : heads) h = Head {}; }
    }

    int engine() const { return cfg.engine; }
    int voiceLatency() const { return morph.latency(); }

    /** The shortest echo time (samples) an engine can give: its own in-loop delay plus 1 ms (Ruling 12). */
    double minTimeSamples() const
    {
        const double ms = 0.001 * sr;
        switch (cfg.engine)
        {
            case pitch:      return shifter.meanDelay() + ms;
            case voicePitch: return (double) morph.latency() + ms;
            default:         return (double) (SincReader::minDelay() + 2);
        }
    }

    /** Voice Pitch only: runs Voice Morph over the mono sum of the block. Result in voiceOut(). */
    void voiceBlock (const float* l, const float* r, int n)
    {
        for (int i = 0; i < n; ++i) vpL[(size_t) i] = vpR[(size_t) i] = 0.5f * (l[i] + r[i]);
        morph.process (vpL.data(), vpR.data(), n);
    }
    const float* voiceOut() const { return vpL.data(); }

    /** One sample. x = input (already gained; 0 when frozen). T = echo time in samples. Returns the mono echo; the second
        output is the L/R-offset copy for width (equal to the first when offsetSamples is too small to read). */
    float tick (float x, float T, float fb, bool freeze, float offsetSamples, float& echoR)
    {
        const float f = freeze ? 1.0f : fb;
        const double maxT = (double) v.capacity() - 2.0 * (double) SincReader::minDelay();
        T = (float) clampv ((double) T, minTimeSamples(), maxT);
        float e = 0.0f;
        switch (cfg.engine)
        {
            case clearTape:   e = tickTape (x, T, f, freeze); break;
            case clearAnalog: e = tickAnalog (x, T, f, freeze); break;
            case pitch:       e = tickPitch (x, T, f, freeze); break;
            case voicePitch:  e = tickVoice (x, T, f, freeze); break;
            case reverse:     e = tickReverse (x, T, f, freeze); break;
            case ghostEngine: e = tickGhost (x, T, f, freeze); break;
            case ratio:       e = tickRatio (x, T, f, freeze); break;
            default: break;
        }
        // L/R offset copy for width (read before the push: delay in samples)
        float r = e;
        if (offsetSamples >= (float) SincReader::minDelay()) r = SincReader::read (offs, (double) offsetSamples);
        offs.push (e);
        echoR = r;
        return e;
    }

private:
    struct Head { bool on = false; int j = 0, len = 0, w = 0; };

    static float safety (float x)
    {
        const float a = std::fabs (x);
        if (a <= 0.8f) return x;
        return std::copysign (0.8f + 0.4f * std::tanh ((a - 0.8f) / 0.4f), x);
    }
    float satf (float x) const
    {
        const float d = 1.0f + sat * 4.0f;
        return std::tanh (x * d) / d;
    }
    /** Cuts (when set away from their end stops) and DC blocker. */
    float filters (float x)
    {
        if (lcOn) x = lc[1].process (lc[0].process (x));
        if (hcOn) x = hc[1].process (hc[0].process (x));
        return x;
    }
    /** Last stage of the loop. Anything below -200 dBFS is let go, so a recirculating tail ends in exact silence
        (the all-pass chains of Ghost sustain a rounding-noise cycle near 1e-14 otherwise). */
    float tail (float x) { x = safety (dcb.process (x)); return std::fabs (x) < 1.0e-10f ? 0.0f : x; }
    float emphSat (float x) { return sat > 0.001f ? deE.process (satf (preE.process (x))) : x; }

    float tickTape (float x, float T, float f, bool freeze)
    {
        stepWow();
        const float mod = freeze ? 0.0f : 0.0004f * (float) std::sin (6.2831853 * lfoA) + 0.00015f * (float) std::sin (6.2831853 * lfoB);
        const float tap = SincReader::read (v, (double) T * (1.0 + (double) mod));
        float u = filters (x + f * tap);
        if (! freeze) { u = emphSat (u); u = bump.process (gap[1].process (gap[0].process (u))); }
        v.push (tail (u));
        return gateNoise (tap, 0.0f);
    }

    float tickAnalog (float x, float T, float f, bool freeze)
    {
        stepLfo (3.0);
        const float mod = freeze ? 0.0f : 0.0003f * (float) std::sin (6.2831853 * lfoA) + 0.0001f * (float) std::sin (6.2831853 * lfoB);
        const float tap = SincReader::read (v, (double) T * (1.0 + (double) mod));
        float u = filters (x + f * tap);
        if (! freeze) { u = emphSat (u); u = aa[1].process (aa[0].process (u)); }
        v.push (tail (u));
        return gateNoise (tap, dbToGain (-80.0f));
    }

    float tickPitch (float x, float T, float f, bool freeze)
    {
        const double D = std::max ((double) T - shifter.meanDelay(), (double) (SincReader::minDelay() + 2));
        const float tap = SincReader::read (v, D);
        if (cfg.pitchLoop)
        {
            float u = filters (x + f * tap);
            u = emphSat (u);
            v.push (tail (freeze ? u : shifter.process (u)));
            return tap;
        }
        float u = filters (x + f * tap);
        v.push (tail (emphSat (u)));
        return shifter.process (tap);
    }

    float tickVoice (float x, float T, float f, bool freeze)
    {
        const double D = std::max ((double) T - (double) morph.latency(), (double) (SincReader::minDelay() + 2));
        const float e1 = SincReader::read (in, D);
        in.push (x);
        const float tap = SincReader::read (v, (double) T);
        float u = filters (e1 + f * tap);
        u = freeze ? u : emphSat (u);
        const float y = tail (u);
        v.push (y);
        return y;
    }

    float tickReverse (float x, float T, float f, bool freeze)
    {
        const int cap = v.capacity();
        int W = std::max (8, (int) std::lround (0.001 * (double) cfg.windowMs * sr));
        int S = std::max (64, (int) std::lround ((double) T));
        S = std::min (S, (cap - 4) / 2 - W - 2);
        W = std::min (W, S / 2);
        if (++cnt >= S)
        {
            cnt = 0;
            headSel ^= 1;
            heads[headSel] = Head { true, 0, S + W, W };
        }
        float out = 0.0f;
        for (auto& h : heads)
        {
            if (! h.on) continue;
            const float p = 1.5707963f;
            float w = 1.0f;
            if (h.j < h.w) { const float s = std::sin (p * (float) h.j / (float) h.w); w *= s * s; }
            const int tailStart = h.len - h.w;
            if (h.j >= tailStart) { const float c = std::cos (p * (float) (h.j - tailStart) / (float) h.w); w *= c * c; }
            out += w * v.read (2 * h.j + 1);
            if (++h.j >= h.len) h.on = false;
        }
        float u = filters (x + f * out);
        if (! freeze) u = emphSat (u);
        v.push (tail (u));
        return out;
    }

    float tickGhost (float x, float T, float f, bool freeze)
    {
        const float tap = SincReader::read (v, (double) T);
        float u = filters (x + f * tap);
        u = emphSat (u);
        v.push (tail (freqShift.process (u)));
        (void) freeze;
        return tap;
    }

    float tickRatio (float x, float T, float f, bool freeze)
    {
        const float r = ratioValue (cfg.ratioIdx);
        const double maxD = (double) v.capacity() - (double) SincReader::minDelay() - 2.0;
        double t[4]; float lv[4];
        int n = 0;
        double tk = (double) T;
        for (int k = 0; k < 4; ++k)
        {
            const double tt = cfg.ratioIdx == kNumRatios - 1 ? (double) T * (double) (k + 1) : tk;
            if (tt > maxD) break;
            t[n] = tt; lv[n++] = std::pow (0.8f, (float) k);
            tk *= (double) r;
        }
        float out = 0.0f, loop = 0.0f;
        for (int k = 0; k < n; ++k)
        {
            const float s = SincReader::read (v, t[k]);
            out += lv[k] * s;
            if (k == n - 1) loop = s;
        }
        float u = filters (x + f * loop);
        if (! freeze) u = emphSat (u);
        v.push (tail (u));
        return out;
    }

    /** Noise goes on the wet output only and follows the echo level, so it is exactly silent after the tail. */
    float gateNoise (float e, float noiseLin)
    {
        if (noiseLin <= 0.0f) return e;
        nzEnv = undenorm (std::max (std::fabs (e), nzEnv * envRel));
        const float gate = clampv ((nzEnv - 0.0003f) / 0.0027f, 0.0f, 1.0f);
        return gate > 0.0f ? e + noiseLin * gate * clampv (nzEnv / 0.1f, 0.25f, 1.0f) * noise.white() : e;
    }

    void stepLfo (double rateHz)
    {
        lfoA += rateHz / sr; lfoA -= std::floor (lfoA);
        lfoB += 1.37 * rateHz / sr * 2.9; lfoB -= std::floor (lfoB);
    }
    void stepWow()
    {
        wowRate = clampv (wowRate + 0.004f * std::sqrt (48000.0f / (float) sr) * wowNoise.white(), 0.5f, 1.5f);
        stepLfo (0.7 * (double) wowRate);
    }

    Cfg cfg;
    bool cfgApplied = false, prepared = false;
    double sr = 48000.0;
    Ring v, in, offs;
    Biquad lc[2], hc[2], gap[2], aa[2], preE, deE, bump;
    DCBlocker dcb;
    HeadShifter shifter;
    FrequencyShifter freqShift;
    Morph morph;
    std::vector<float> vpL, vpR;
    NoiseSource noise, wowNoise;
    bool lcOn = false, hcOn = false;
    float sat = 0.0f, satEnv = 0.0f, nzEnv = 0.0f, envRel = 0.999f, wowRate = 1.0f, vpSt = 0.0f, lastVpSt = -999.0f;
    double lfoA = 0.0, lfoB = 0.0;
    int cnt = 1 << 30, headSel = 0;
    Head heads[2];
};
} // namespace ptfx
