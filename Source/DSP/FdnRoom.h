// ProTunez FX Toys — FdnRoom: offline room-impulse-response synthesis for the bundled Space IRs (v0.6 Task 20, Ruling 16). Pure C++ (no JUCE).
// Methods (all published): late reverberation by a 16-line feedback delay network (Jot & Chaigne 1991, "Digital delay networks for designing
// artificial reverberators") with a Householder feedback matrix (Householder 1958; Jot 1992), per-line first-order absorption filters whose gain
// at DC and at Nyquist is set from the wanted RT60 at those two frequencies (Jot's condition: a line of m samples loses 60 dB in RT60 seconds when
// its pass gain is 10^(-3 m / (sr RT60))); early reflections by the image-source method for a rectangular room (Allen & Berkley 1979).
// Everything is double precision, driven by a seeded LCG and written for one-off rendering, so a render is deterministic on a given platform.
// Written for this project; no recorded or third-party impulse response and no vendor code or constants.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace ptfx
{
class FdnRoom
{
public:
    static constexpr int kLines = 16;

    struct Settings
    {
        double rtLow = 1.0;        // RT60 in seconds at DC (the per-line absorption filters' low end)
        double hfRatio = 0.5;      // RT60 at Nyquist / RT60 at DC (0.05 .. 1)
        double delayLoMs = 10.0;   // the 16 delay lines are prime sample counts spread between these
        double delayHiMs = 40.0;
        double roomX = 8.0, roomY = 6.0, roomZ = 3.0;       // metres
        double srcX = 0.3, srcY = 0.4, srcZ = 0.4;          // source and listener positions as fractions of the room
        double lstX = 0.65, lstY = 0.6, lstZ = 0.35;
        double earSpacing = 0.18;  // metres between the two virtual ears (along x)
        double wallBeta = 0.8;     // pressure reflection coefficient of every wall
        double erMs = 80.0;        // early reflections run to here (raised-cosine out over the last 30 %)
        double erGain = 1.0;       // early reflections level
        double lateGain = 1.0;     // FDN level
        std::uint32_t seed = 1;
    };

    /** Renders `length` samples at `sr` into l and r (unnormalised). The last 10 % of the render is a raised-cosine fade to exactly 0. */
    static void render (const Settings& s, double sr, size_t length, std::vector<float>& l, std::vector<float>& r)
    {
        std::vector<double> er[2] = { std::vector<double> (length, 0.0), std::vector<double> (length, 0.0) };
        std::vector<double> late[2] = { std::vector<double> (length, 0.0), std::vector<double> (length, 0.0) };
        earlyReflections (s, sr, er);
        feedbackNetwork (s, sr, late);

        // Level of the late field: its energy density matches the early field's in 40..70 % of the early window (so the two join without a step).
        const size_t a = (size_t) (0.4 * s.erMs * 0.001 * sr), b = std::min (length, (size_t) (0.7 * s.erMs * 0.001 * sr));
        double eE = 0.0, eL = 0.0;
        for (size_t i = a; i < b; ++i)
            for (int c = 0; c < 2; ++c) { eE += er[c][i] * er[c][i]; eL += late[c][i] * late[c][i]; }
        const double match = (eE > 1.0e-30 && eL > 1.0e-30) ? std::sqrt (eE / eL) : 1.0;

        l.assign (length, 0.0f);
        r.assign (length, 0.0f);
        const size_t fade = std::max<size_t> (1, length / 10);
        for (size_t i = 0; i < length; ++i)
        {
            double w = 1.0;
            if (i + fade >= length)
            {
                const double j = (double) (i + fade - length + 1); // 1 .. fade
                w = 0.5 * (1.0 + std::cos (3.14159265358979323846 * j / (double) fade));
            }
            l[i] = (float) (w * (s.erGain * er[0][i] + s.lateGain * match * late[0][i]));
            r[i] = (float) (w * (s.erGain * er[1][i] + s.lateGain * match * late[1][i]));
        }
    }

private:
    struct Lcg
    {
        std::uint32_t state;
        explicit Lcg (std::uint32_t seed) : state (seed * 2654435761u + 12345u) { next(); next(); }
        std::uint32_t next() { state = state * 1664525u + 1013904223u; return state; }
        double uniform() { return (double) (next() >> 8) / 16777216.0; } // [0, 1)
    };

    static bool isPrime (long n)
    {
        if (n < 2) return false;
        for (long d = 2; d * d <= n; ++d) if (n % d == 0) return false;
        return true;
    }

    /** Early reflections: image sources of a rectangular room (Allen & Berkley 1979), two virtual ears, time 0 = the direct sound (not included). */
    static void earlyReflections (const Settings& s, double sr, std::vector<double> (&out)[2])
    {
        const double c = 343.0, L[3] = { s.roomX, s.roomY, s.roomZ };
        const double src[3] = { s.srcX * s.roomX, s.srcY * s.roomY, s.srcZ * s.roomZ };
        const double lst[3] = { s.lstX * s.roomX, s.lstY * s.roomY, s.lstZ * s.roomZ };
        const double dc = std::sqrt ((src[0] - lst[0]) * (src[0] - lst[0]) + (src[1] - lst[1]) * (src[1] - lst[1]) + (src[2] - lst[2]) * (src[2] - lst[2]));
        const double reach = c * s.erMs * 0.001 + dc + s.earSpacing;
        const int N = (int) std::ceil (reach / (2.0 * std::min ({ L[0], L[1], L[2] }))) + 1;
        const size_t n = out[0].size();
        for (int ear = 0; ear < 2; ++ear)
        {
            const double e[3] = { lst[0] + (ear == 0 ? -0.5 : 0.5) * s.earSpacing, lst[1], lst[2] };
            for (int nx = -N; nx <= N; ++nx)
                for (int ny = -N; ny <= N; ++ny)
                    for (int nz = -N; nz <= N; ++nz)
                        for (int p = 0; p < 2; ++p)
                            for (int q = 0; q < 2; ++q)
                                for (int u = 0; u < 2; ++u)
                                {
                                    const int hits = std::abs (2 * nx - p) + std::abs (2 * ny - q) + std::abs (2 * nz - u);
                                    if (hits == 0) continue; // the direct sound
                                    const double ix = (1 - 2 * p) * src[0] + 2.0 * nx * L[0] - e[0];
                                    const double iy = (1 - 2 * q) * src[1] + 2.0 * ny * L[1] - e[1];
                                    const double iz = (1 - 2 * u) * src[2] + 2.0 * nz * L[2] - e[2];
                                    const double dist = std::sqrt (ix * ix + iy * iy + iz * iz);
                                    const double ms = std::max (0.0, (dist - dc) / c * 1000.0);
                                    if (ms >= s.erMs) continue;
                                    const double fadeStart = 0.7 * s.erMs;
                                    const double w = ms <= fadeStart ? 1.0 : 0.5 * (1.0 + std::cos (3.14159265358979323846 * (ms - fadeStart) / (s.erMs - fadeStart)));
                                    const double amp = w * std::pow (s.wallBeta, hits) * dc / std::max (dist, 0.1);
                                    const double pos = ms * 0.001 * sr;
                                    const size_t i0 = (size_t) pos;
                                    const double fr = pos - (double) i0;
                                    if (i0 < n) out[ear][i0] += amp * (1.0 - fr);
                                    if (i0 + 1 < n) out[ear][i0 + 1] += amp * fr;
                                }
        }
    }

    /** The 16-line Jot FDN with a Householder matrix; one unit impulse in at sample 0, two decorrelated outputs. */
    static void feedbackNetwork (const Settings& s, double sr, std::vector<double> (&out)[2])
    {
        constexpr int N = kLines;
        Lcg rng (s.seed);
        long m[N];
        long prev = 0;
        for (int i = 0; i < N; ++i)
        {
            const double ms = s.delayLoMs + (s.delayHiMs - s.delayLoMs) * ((double) i + 0.5 + 0.4 * (rng.uniform() - 0.5)) / (double) N;
            long v = std::max<long> (prev + 1, (long) std::llround (ms * 0.001 * sr));
            while (! isPrime (v)) ++v;   // distinct primes: no two lines share a factor
            m[i] = prev = v;
        }
        std::vector<double> buf[N];
        double gDc[N], p[N], z[N], inG[N], outL[N], outR[N];
        std::size_t idx[N];
        for (int i = 0; i < N; ++i)
        {
            buf[i].assign ((size_t) m[i], 0.0);
            const double gd = std::pow (10.0, -3.0 * (double) m[i] / (sr * s.rtLow));
            const double gn = std::pow (10.0, -3.0 * (double) m[i] / (sr * s.rtLow * std::max (0.05, std::min (1.0, s.hfRatio))));
            const double rr = gn / gd;           // gain at Nyquist / gain at DC of a one-pole low-pass
            gDc[i] = gd;
            p[i] = (1.0 - rr) / (1.0 + rr);
            z[i] = 0.0;
            idx[i] = 0;
            inG[i] = (rng.next() & 1u ? 1.0 : -1.0) / 4.0;
            outL[i] = (rng.next() & 1u ? 1.0 : -1.0) / 4.0;
            outR[i] = (rng.next() & 1u ? 1.0 : -1.0) / 4.0;
        }
        const size_t n = out[0].size();
        double y[N], f[N];
        for (size_t t = 0; t < n; ++t)
        {
            double sum = 0.0, oL = 0.0, oR = 0.0;
            for (int i = 0; i < N; ++i)
            {
                y[i] = buf[i][idx[i]];
                oL += outL[i] * y[i];
                oR += outR[i] * y[i];
                z[i] = gDc[i] * (1.0 - p[i]) * y[i] + p[i] * z[i];  // absorption: DC gain gDc, Nyquist gain gDc (1 - p) / (1 + p)
                if (std::fabs (z[i]) < 1.0e-250) z[i] = 0.0;
                f[i] = z[i];
                sum += f[i];
            }
            out[0][t] = oL;
            out[1][t] = oR;
            const double h = 2.0 * sum / (double) N;   // Householder: A = I - (2/N) 1 1^T
            for (int i = 0; i < N; ++i)
            {
                buf[i][idx[i]] = f[i] - h + (t == 0 ? inG[i] : 0.0);
                if (++idx[i] == buf[i].size()) idx[i] = 0;
            }
        }
    }
};
}
