// ProTunez FX Toys — Crystal Echo granular engine (v0.6 Task 16). Pure C++ (no JUCE).
// Published methods only: granular synthesis on a circular buffer (Truax 1988; Roads 2001), Kaiser-windowed sinc interpolation
// (Kaiser 1966; Smith & Gossett 1984, SincReader.h), overlap-add with window-sum normalisation, a YIN-style period estimate
// (de Cheveigne & Kawahara 2002) to keep consecutive grains phase-coherent (the waveform-similarity idea of Verhelst & Roelands 1993
// without a search: the read position is stepped by whole periods) and to snap grain pitch to a key and scale.
//   - Grains start every splice / density samples. Each reads its splice at speed v = 2^(cents / 1200), forward or backward.
//     A grain never reads the write head: its delay is at least the interpolator's reach plus splice * (v - 1) (Ruling 15 of Task 16).
//   - An up-shift reads through the SincReader stretched by 1.2 v (low-pass below the new Nyquist), as the Echo Pitch engine does.
//   - Windows: Smooth (Hann; a raised-cosine trapezoid below Density 2), Square (Tukey 0.25), Pluck (attack then exponential decay).
//     Output = sum (w x) / max (sum w, 0.3 * nominal sum), so identical grains (Pitch 0) give back the input at any Density.
//   - Recycle: Stack writes the wet sound back into the buffer (every pass is re-pitched); Clean sends it round a separate pitch-0 delay (pitched once).
// Latency 0: grains only read the past.
#pragma once
#include "Common.h"
#include "SincReader.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace ptfx
{
class CrystalEcho : public Effect
{
public:
    enum Direction { forward = 0, reverse, randomDir };
    enum Scale { major = 0, minor, pentatonic, minorPentatonic, wholeTone, octavesFifths, numScales };
    enum Window { smooth = 0, square, pluck };
    enum RecycleMode { stack = 0, clean };
    static constexpr int kGrains = 128; // per channel

    struct Params
    {
        float pitchCents = 1200.0f, spliceMs = 180.0f, delayMs = 0.0f, recycle = 0.3f, mix = 0.4f, thresholdDb = -60.0f;
        float gateDuck = 0.0f; // -1 (duck) .. +1 (gate)
        int direction = reverse;
        float density = 2.0f, sprayMs = 0.0f, pitchSprayCents = 0.0f;
        bool quantize = false;
        int key = 0, scale = major, window = smooth;
        float spread = 0.5f;
        bool hold = false;
        int recycleMode = stack;
        float pitchLRCents = 0.0f, spliceLR = 0.0f, delayLRMs = 0.0f, attackMs = 5.0f, releaseMs = 150.0f, lowCutHz = 20.0f, highCutHz = 20000.0f, inDb = 0.0f, outDb = 0.0f;
    };

    /** One grain as the screen draws it. */
    struct GrainInfo { float pos, cents; };

    void setParams (const Params& p)
    {
        params = p;
        params.density = clampv (p.density, 1.0f, 8.0f);
        params.recycle = clampv (p.recycle, 0.0f, 1.0f);
        params.pitchCents = clampv (p.pitchCents, -2400.0f, 2400.0f);
        mixSm.setTarget (clampv (p.mix, 0.0f, 1.0f));
        inSm.setTarget (dbToGain (p.inDb));
        outSm.setTarget (dbToGain (p.outDb));
        if (! prepared) { mixSm.snap (mixSm.getTarget()); inSm.snap (inSm.getTarget()); outSm.snap (outSm.getTarget()); }
        updateFilters();
        if (prepared) updateNMin();
    }

    void prepare (double sampleRate, int) override
    {
        sr = sampleRate;
        SincReader::warm();
        cap = (int) (12.0 * sr);
        for (int c = 0; c < 2; ++c)
        {
            ring[c].allocate (cap);
            rf[c][0].allocate (cap / 2 + 8); rf[c][1].allocate (cap / 4 + 8);
            loop[c].allocate ((int) (3.0 * sr));
            side[c].grains.assign ((size_t) kGrains, Grain());
        }
        probe.prepare (sr);
        designFir (0, 73, 0.225); designFir (1, 121, 0.110);
        tab.assign (kTab + 2, 0.0f);
        for (int i = 0; i < kTab + 2; ++i) tab[(size_t) i] = (float) (0.5 - 0.5 * std::cos (3.14159265358979323846 * (double) i / (double) kTab));
        mixSm.prepare (sr, 20.0f); inSm.prepare (sr, 20.0f); outSm.prepare (sr, 20.0f);
        prepared = true;
        setParams (params);
        updateNMin();
        mixSm.snap (mixSm.getTarget()); inSm.snap (inSm.getTarget()); outSm.snap (outSm.getTarget());
        reset();
    }

    void reset() override
    {
        for (int c = 0; c < 2; ++c)
        {
            ring[c].reset(); loop[c].reset(); rf[c][0].reset(); rf[c][1].reset(); writes[c] = 0;
            for (Grain& g : side[c].grains) g.active = false;
            side[c].started = false; side[c].off = 0.0; side[c].lastV = 0.0; side[c].lastDir = -1;
            hp[c].reset(); lp[c].reset();
        }
        probe.reset();
        env = 0.0f; clock = 0; rng = 0x9E3779B9u; dropped = 0; future = 0;
    }

    int latency() const override { return 0; }
    float meter() const override { return gateGain; }

    void process (float* l, float* r, int n) override
    {
        const Params& p = params;
        const bool held = p.hold;
        const float fb = p.recycle;
        const bool cleanMode = p.recycleMode == clean;
        const float ca = 1.0f - (float) std::exp (-1.0 / (0.001 * std::max (0.1f, p.attackMs) * sr));
        const float cr = 1.0f - (float) std::exp (-1.0 / (0.001 * std::max (1.0f, p.releaseMs) * sr));
        for (int i = 0; i < n; ++i)
        {
            const double now = (double) clock++;
            const float inG = inSm.next(), outG = outSm.next(), mix = mixSm.next();
            float x[2] = { l[i] * inG, r[i] * inG };
            if (! held) probe.push (0.5f * (x[0] + x[1]));

            // gate / duck from the input level
            const float level = std::max (std::fabs (x[0]), std::fabs (x[1]));
            env = undenorm (env + (level > env ? ca : cr) * (level - env));
            const float dbv = 20.0f * std::log10 (env + 1.0e-9f);
            const float a = clampv ((dbv - p.thresholdDb + 3.0f) / 6.0f, 0.0f, 1.0f);
            const float gd = clampv (p.gateDuck, -1.0f, 1.0f);
            gateGain = gd >= 0.0f ? 1.0f - gd * (1.0f - a) : 1.0f + gd * a;

            float wet[2] = { 0.0f, 0.0f };
            for (int c = 0; c < 2; ++c) renderSide (c, now, held, wet);

            float out[2];
            for (int c = 0; c < 2; ++c)
            {
                float tot = wet[c];
                if (cleanMode)
                {
                    const int ll = loopLength (c);
                    const float lo = loop[c].read (ll);
                    tot += lo;
                    loop[c].push (undenorm (softLimit (fb * tot)));
                }
                float t = tot;
                if (useLow) t = hp[c].process (t);
                if (useHigh) t = lp[c].process (t);
                if (! held)
                    pushMain (c, cleanMode ? x[c] : x[c] + softLimit (fb * t));
                out[c] = outG * ((1.0f - mix) * x[c] + mix * t * gateGain);
            }
            l[i] = out[0]; r[i] = out[1];
        }
    }

    int activeGrains() const { int k = 0; for (int c = 0; c < 2; ++c) for (const Grain& g : side[c].grains) k += g.active ? 1 : 0; return k; }
    int droppedGrains() const { return dropped; }
    int futureReads() const { return future; }
    float inputHz() const { return probe.period > 0.0 ? (float) (sr / probe.period) : 0.0f; }
    /** The grains of one channel for the screen (position 0..1 through the grain, pitch in cents). */
    int grainInfo (int c, GrainInfo* out, int maxN) const
    {
        int k = 0;
        for (const Grain& g : side[c].grains)
            if (g.active && k < maxN) out[k++] = { (float) (g.age / g.len), g.cents };
        return k;
    }

    /** Nearest allowed note (MIDI number, fractional input) of a key and scale. */
    static int snapMidi (double m, int key, int scale)
    {
        static const int masks[numScales] = { 0xAB5, 0x5AD, 0x295, 0x4A9, 0x555, 0x081 };
        const int mask = masks[clampv (scale, 0, (int) numScales - 1)];
        const int r = (int) std::lround (m);
        int best = r; double bd = 1.0e9;
        for (int n = r - 8; n <= r + 8; ++n)
        {
            const int pc = (((n - key) % 12) + 12) % 12;
            if (! (mask & (1 << pc))) continue;
            const double d = std::fabs ((double) n - m);
            if (d < bd - 1.0e-9) { bd = d; best = n; }
        }
        return best;
    }

private:
    static constexpr int kTab = 512;

    struct Grain
    {
        bool active = false;
        double delay = 0.0, dd = 0.0, age = 0.0, len = 1.0, scale = 1.0, dec = 1.0, decR = 1.0;
        float gl = 1.0f, gr = 0.0f, fin = 0.5f, fout = 0.5f, cents = 0.0f;
        int reach = 21, rsel = 0;
        double minD = 22.0;
    };
    struct Side
    {
        std::vector<Grain> grains;
        double nextT = 0.0, off = 0.0, lastV = 0.0;
        int lastDir = -1;
        bool started = false;
    };

    /** YIN-style period of the mono input (de Cheveigne & Kawahara 2002) on a 12 kHz decimated copy, refined at full rate. */
    struct Probe
    {
        double period = 0.0;
        void prepare (double sr)
        {
            dec = std::max (1, (int) std::lround (sr / 12000.0));
            maxLag = (int) (sr / 60.0); minLag = (int) (sr / 1500.0);
            M = std::max ((int) (sr * 0.025), maxLag) / dec * dec;
            N = M + maxLag + 2 * dec + 8;
            int cap = 1; while (cap < N + 1) cap <<= 1;
            hist.assign ((size_t) cap, 0.0f); mask = cap - 1;
            full.assign ((size_t) N, 0.0f);
            y.assign ((size_t) (N / dec + 2), 0.0f);
            d.assign ((size_t) (maxLag / dec + 3), 0.0);
            dn = d;
            hop = std::max (64, (int) (sr * 0.02));
            reset();
        }
        void reset() { std::fill (hist.begin(), hist.end(), 0.0f); w = 0; have = 0; cnt = 0; period = 0.0; }
        void push (float x)
        {
            hist[(size_t) w] = x; w = (w + 1) & mask;
            if (have < N) ++have;
            if (++cnt >= hop) { cnt = 0; if (have >= N) estimate(); }
        }

    private:
        std::vector<float> hist, full, y;
        std::vector<double> d, dn;
        int dec = 4, maxLag = 800, minLag = 32, M = 1200, N = 2000, mask = 0, w = 0, have = 0, cnt = 0, hop = 960;
        void estimate()
        {
            const int start = w - N;
            for (int i = 0; i < N; ++i) full[(size_t) i] = hist[(size_t) ((start + i) & mask)];
            const int dsz = N / dec;
            for (int i = 0; i < dsz; ++i)
            {
                float s = 0.0f;
                for (int k = 0; k < dec; ++k) s += full[(size_t) (i * dec + k)];
                y[(size_t) i] = s / (float) dec;
            }
            const int Md = M / dec, maxD = std::min (maxLag / dec, dsz - Md - 1), minD = std::max (2, minLag / dec);
            double e = 0.0;
            for (int j = 0; j < Md; ++j) e += (double) y[(size_t) j] * y[(size_t) j];
            if (e / Md < 1.0e-8 || maxD < minD + 2) { period = 0.0; return; }
            double cum = 0.0;
            for (int t = 1; t <= maxD; ++t)
            {
                double s = 0.0;
                for (int j = 0; j < Md; ++j) { const double q = (double) y[(size_t) j] - y[(size_t) (j + t)]; s += q * q; }
                d[(size_t) t] = s; cum += s;
                dn[(size_t) t] = cum > 0.0 ? s * t / cum : 1.0;
            }
            int found = -1; double gmin = 1.0e9; int gt = -1;
            for (int t = minD; t < maxD; ++t)
            {
                if (dn[(size_t) t] < gmin) { gmin = dn[(size_t) t]; gt = t; }
                if (dn[(size_t) t] < 0.15)
                {
                    int u = t;
                    while (u + 1 < maxD && dn[(size_t) u + 1] < dn[(size_t) u]) ++u;
                    found = u; break;
                }
            }
            if (found < 0 && gmin < 0.25) found = gt;
            if (found < 2 || found >= maxD) { period = 0.0; return; }
            auto parab = [] (double a, double b, double c) { const double den = a - 2.0 * b + c; return std::fabs (den) < 1.0e-30 ? 0.0 : clampv (0.5 * (a - c) / den, -1.0, 1.0); };
            const double p0 = ((double) found + parab (d[(size_t) found - 1], d[(size_t) found], d[(size_t) found + 1])) * dec;
            // refine at full rate around p0
            const int c0 = (int) std::lround (p0), lo = std::max (2, c0 - dec - 1), hi = std::min (c0 + dec + 1, N - M - 2);
            if (hi - lo < 2) { period = p0; return; }
            double bestD = 1.0e30; int bl = lo;
            double dv[64];
            const int cnt2 = std::min (hi - lo + 1, 64);
            for (int k = 0; k < cnt2; ++k)
            {
                const int lag = lo + k;
                double s = 0.0;
                for (int j = 0; j < M; ++j) { const double q = (double) full[(size_t) j] - full[(size_t) (j + lag)]; s += q * q; }
                dv[k] = s;
                if (s < bestD) { bestD = s; bl = lag; }
            }
            const int bk = bl - lo;
            period = bk > 0 && bk < cnt2 - 1 ? (double) bl + parab (dv[bk - 1], dv[bk], dv[bk + 1]) : (double) bl;
        }
    };

    Params params;
    Side side[2];
    Ring ring[2], loop[2], rf[2][2]; // rf: the buffer low-passed and decimated by 2 and by 4 (reads of big up-shifts, Ruling 1 of Task 16)
    std::vector<float> fir[2];
    int firGd[2] = { 36, 60 };
    std::int64_t writes[2] = { 0, 0 };
    Probe probe;
    Biquad hp[2], lp[2];
    Smoothed mixSm, inSm, outSm;
    std::vector<float> tab;
    double sr = 48000.0;
    int cap = 1;
    std::int64_t clock = 0;
    std::uint32_t rng = 0x9E3779B9u;
    float env = 0.0f, gateGain = 1.0f;
    int dropped = 0, future = 0;
    bool prepared = false, useLow = false, useHigh = false;
    float nMinCached = 0.3f;

    void designFir (int k, int n, double fc)
    {
        fir[k].assign ((size_t) n, 0.0f);
        auto i0 = [] (double x) { double sum = 1.0, t2 = 1.0; for (int q = 1; q < 40; ++q) { t2 *= (x / (2.0 * q)) * (x / (2.0 * q)); sum += t2; } return sum; };
        const double pi = 3.14159265358979323846, mid = 0.5 * (n - 1);
        double sum = 0.0;
        std::vector<double> h ((size_t) n);
        for (int i = 0; i < n; ++i)
        {
            const double u = (double) i - mid, q = u / mid;
            const double sinc = std::fabs (u) < 1.0e-12 ? 2.0 * fc : std::sin (2.0 * pi * fc * u) / (pi * u);
            h[(size_t) i] = sinc * i0 (6.0 * std::sqrt (std::max (0.0, 1.0 - q * q))) / i0 (6.0);
            sum += h[(size_t) i];
        }
        for (int i = 0; i < n; ++i) fir[k][(size_t) i] = (float) (h[(size_t) i] / sum);
        firGd[k] = (n - 1) / 2;
    }
    void pushMain (int c, float v)
    {
        ring[c].push (v);
        ++writes[c];
        for (int k = 0; k < 2; ++k)
        {
            const int F = k == 0 ? 2 : 4;
            if (writes[c] % F != 0) continue;
            const int n = (int) fir[k].size();
            float s = 0.0f;
            if (ring[c].available() >= n)
            {
                const float* b = ring[c].raw(); const int mask = ring[c].indexMask(), wi = ring[c].writeIndex();
                for (int i = 0; i < n; ++i) s += fir[k][(size_t) i] * b[(wi - 1 - i) & mask];
            }
            else for (int i = 0; i < n; ++i) s += fir[k][(size_t) i] * ring[c].read (1 + i);
            rf[c][k].push (s);
        }
    }
    static float softLimit (float x)
    {
        const float a = std::fabs (x);
        if (a <= 0.9f) return x;
        const float s = 0.9f + 0.1f * (float) std::tanh ((a - 0.9f) / 0.1f);
        return x < 0.0f ? -s : s;
    }
    float uni() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return (float) (rng >> 8) * (1.0f / 8388608.0f) - 1.0f; } // -1..1
    float uni01() { return 0.5f * (uni() + 1.0f); }
    float T (float x) const // raised-cosine half fade, x in 0..1
    {
        const float f = x * (float) kTab;
        const int i = std::min ((int) f, kTab - 1);
        return tab[(size_t) i] + (f - (float) i) * (tab[(size_t) i + 1] - tab[(size_t) i]);
    }
    int loopLength (int c) const
    {
        const double lr = c == 0 ? -0.5 : 0.5;
        const double ds = std::max (0.0, (double) params.delayMs + lr * params.delayLRMs) * 0.001 * sr;
        const double sp = spliceSamples (c);
        return std::max (24, std::min ((int) std::max (ds + (double) SincReader::reach (1.0), sp), loop[c].capacity()));
    }
    double spliceSamples (int c) const
    {
        const double lr = c == 0 ? -0.5 : 0.5;
        return std::max (0.004 * sr, (double) params.spliceMs * 0.001 * sr * (1.0 + lr * params.spliceLR));
    }
    void updateFilters()
    {
        useLow = params.lowCutHz > 20.5f; useHigh = params.highCutHz < 19900.0f;
        for (int c = 0; c < 2; ++c)
        {
            hp[c].set (Biquad::Type::highPass, params.lowCutHz, 0.707f, 0.0f, sr);
            lp[c].set (Biquad::Type::lowPass, params.highCutHz, 0.707f, 0.0f, sr);
        }
    }

    void updateNMin()
    {
        const float f = params.window == pluck ? 0.05f : (params.window == square ? 0.125f : clampv (1.0f - 1.0f / params.density, 0.0f, 0.5f));
        const float fo = params.window == pluck ? 0.02f : f;
        const double mean = std::max (0.05, meanWindow (f, fo, params.window == pluck ? 0.99 : 1.0, 1.0));
        nMinCached = (float) (0.3 * (double) params.density * mean);
    }
    double meanWindow (float fin, float fout, double decayR, double len) const
    {
        double s = 0.0;
        const int m = 256;
        double dec = 1.0;
        for (int i = 0; i < m; ++i)
        {
            const double u = ((double) i + 0.5) / m;
            const double a = fin > 0.0f ? T ((float) std::min (1.0, u / fin)) : 1.0, b = fout > 0.0f ? T ((float) std::min (1.0, (1.0 - u) / fout)) : 1.0;
            if (decayR < 1.0 && u > 0.05) dec = std::exp (-5.0 * (u - 0.05) / 0.95);
            s += a * b * dec;
        }
        (void) len;
        return s / m;
    }

    void spawn (int c, double age0, bool held)
    {
        Side& sd = side[c];
        Grain* g = nullptr;
        for (Grain& q : sd.grains) if (! q.active) { g = &q; break; }
        const double len = spliceSamples (c);
        const double D = params.density;
        sd.nextT += 0.0; // (advanced by the caller using h)
        if (! g) { ++dropped; return; }

        int dir = params.direction;
        if (dir == randomDir) dir = uni() > 0.0f ? forward : reverse;
        const float lrc = c == 0 ? -0.5f : 0.5f;
        float cents = params.pitchCents + lrc * params.pitchLRCents + (params.pitchSprayCents > 0.0f ? uni() * params.pitchSprayCents : 0.0f);
        cents = clampv (cents, -2400.0f, 2400.0f);
        double v = std::pow (2.0, (double) cents / 1200.0);
        if (params.quantize && probe.period > 0.0)
        {
            const double fIn = sr / probe.period;
            const double m = 69.0 + 12.0 * std::log2 (fIn * v / 440.0);
            const int note = snapMidi (m, params.key, params.scale);
            v = std::pow (2.0, ((double) note - 69.0) / 12.0) * 440.0 / fIn;
            v = clampv (v, 0.25, 4.0);
        }
        const int rsel = v <= 2.0 ? 0 : (v <= 3.4 ? 1 : 2);
        const int Fd = rsel == 0 ? 1 : (rsel == 1 ? 2 : 4);
        const double vr = v / (double) Fd;
        const double scale = vr > 1.0 ? 1.2 * vr : 1.0;
        const int reach = SincReader::reach (scale);
        const double minD = rsel == 0 ? (double) reach + 1.0 : (double) (firGd[rsel - 1] + Fd * reach + Fd + 1);
        const double h = len / D;
        const double delaySamples = std::max (0.0, (double) params.delayMs + lrc * params.delayLRMs) * 0.001 * sr;
        double base = delaySamples;
        if (dir == forward) base += held ? len * v : len * std::max (0.0, v - 1.0);
        double d0 = minD + base;
        if (params.sprayMs > 0.0f) d0 += uni01() * params.sprayMs * 0.001 * sr;
        const bool coherent = probe.period > 0.0 && params.sprayMs <= 0.0f && params.pitchSprayCents <= 0.0f && ! held && params.direction != randomDir && ! params.quantize;
        if (coherent && sd.lastDir == dir && std::fabs (sd.lastV - v) < 1.0e-12)
        {
            const double cc = dir == forward ? 1.0 - v : 1.0 + v;
            sd.off = std::fmod (sd.off + h * cc, probe.period);
            if (sd.off < 0.0) sd.off += probe.period;
            d0 += sd.off;
        }
        else sd.off = 0.0;
        sd.lastV = v; sd.lastDir = dir;

        g->active = true; g->len = len; g->scale = scale; g->reach = reach; g->cents = cents; g->rsel = rsel; g->minD = minD;
        g->dd = dir == forward ? 1.0 - v : 1.0 + v;
        g->delay = d0 + age0 * (g->dd - (held ? 1.0 : 0.0));
        g->age = age0;
        const float spread = clampv (params.spread, 0.0f, 1.0f);
        const float pan = clampv ((c == 0 ? -1.0f : 1.0f) * (1.0f - spread) + uni() * spread, -1.0f, 1.0f);
        g->gl = 0.5f * (1.0f - pan); g->gr = 0.5f * (1.0f + pan);
        switch (params.window)
        {
            case square: g->fin = g->fout = 0.125f; g->decR = 1.0; break;
            case pluck: g->fin = 0.05f; g->fout = 0.02f; g->decR = std::exp (-5.0 / (0.95 * len)); break;
            default: g->fin = g->fout = clampv (1.0f - 1.0f / (float) D, 0.0f, 0.5f); g->decR = 1.0; break;
        }
        g->dec = 1.0;
        sd.nextT += 0.0;
        (void) h;
    }

    void renderSide (int c, double now, bool held, float* wet)
    {
        Side& sd = side[c];
        if (! sd.started) { sd.started = true; sd.nextT = now; }
        const double len0 = spliceSamples (c), h = len0 / params.density;
        while (sd.nextT <= now)
        {
            spawn (c, now - sd.nextT, held);
            sd.nextT += h;
        }
        float accL = 0.0f, accR = 0.0f, nsum = 0.0f;
        bool any = false;
        for (Grain& g : sd.grains)
        {
            if (! g.active) continue;
            any = true;
            const double u = g.age / g.len;
            if (u >= 1.0) { g.active = false; continue; }
            float w = 1.0f;
            if (g.fin > 0.0f) w *= T ((float) std::min (1.0, u / g.fin));
            if (g.fout > 0.0f) w *= T ((float) std::min (1.0, (1.0 - u) / g.fout));
            if (g.decR < 1.0)
            {
                if (u > 0.05) g.dec *= g.decR;
                w *= (float) g.dec;
            }
            double dl = g.delay;
            if (dl < g.minD - 1.0) { if (! held) ++future; dl = g.minD - 1.0; }
            float xs;
            if (g.rsel == 0)
            {
                const double dmax = (double) (ring[c].capacity() - g.reach - 4);
                if (dl > dmax) dl = dmax;
                // a ring that has not yet been filled reads zeros past its start: the checked reader handles that
                xs = dl + (double) g.reach + 2.0 <= (double) ring[c].available() ? SincReader::readFast (ring[c], dl, g.scale) : SincReader::read (ring[c], dl, g.scale);
            }
            else
            {
                const int k = g.rsel - 1, F = k == 0 ? 2 : 4;
                const int q = (int) (writes[c] % F);
                Ring& rr = rf[c][k];
                double d2 = 1.0 + (dl - (double) q - 1.0 - (double) firGd[k]) / (double) F;
                d2 = std::max (d2, (double) g.reach);
                d2 = std::min (d2, (double) (rr.capacity() - g.reach - 4));
                xs = d2 + (double) g.reach + 2.0 <= (double) rr.available() ? SincReader::readFast (rr, d2, g.scale) : SincReader::read (rr, d2, g.scale);
            }
            const float wx = w * xs;
            accL += wx * g.gl; accR += wx * g.gr; nsum += w;
            g.delay += g.dd - (held ? 1.0 : 0.0);
            g.age += 1.0;
        }
        if (! any) return;
        const float nMin = nMinCached;
        const float inv = 1.0f / std::max (nsum, nMin);
        wet[0] += accL * inv; wet[1] += accR * inv;
    }
};
} // namespace ptfx
