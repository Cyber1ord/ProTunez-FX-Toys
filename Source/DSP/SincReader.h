// ProTunez FX Toys — band-limited fractional-delay reading (v0.6 Task 11).
// Kaiser-windowed sinc (Smith & Gossett 1984; Kaiser 1966): 40 taps, 256 phases per sample, linear between phases.
// Reads a delay line at any fractional delay and keeps the highs (flat within 0.1 dB to 0.45 * sr).
// With scale > 1 the kernel is stretched (cut-off at 0.5 / scale of the sample rate) so a read that moves faster than the
// line is written (an up-shift) is low-passed before it is sampled: no aliasing.
#pragma once

#include "Common.h"
#include <cmath>
#include <vector>

namespace ptfx
{
/** Circular buffer for mono signals. reset() just forgets what was written (instant, like DelayLine). */
class Ring
{
public:
    void allocate (int maxSamples)
    {
        int size = 1;
        while (size < maxSamples + 4) size <<= 1;
        buf.assign ((size_t) size, 0.0f);
        mask = size - 1;
        writePos = filled = 0;
    }
    void reset() { filled = 0; }
    void push (float x)
    {
        buf[(size_t) writePos] = x;
        writePos = (writePos + 1) & mask;
        if (filled <= mask) ++filled;
    }
    /** Sample written `delay` samples ago (1 = latest push). 0 before the last reset. */
    float read (int delay) const { return delay < 1 || delay > filled ? 0.0f : buf[(size_t) ((writePos - delay) & mask)]; }
    /** Unchecked: only for 1 <= delay <= filled. */
    float at (int delay) const { return buf[(size_t) ((writePos - delay) & mask)]; }
    int available() const { return filled; }
    int capacity() const { return mask - 3; }
    /** Raw access for fast readers (Crystal Echo): the buffer, its index mask and the next write index. */
    const float* raw() const { return buf.data(); }
    int indexMask() const { return mask; }
    int writeIndex() const { return writePos; }

private:
    std::vector<float> buf { 0.0f };
    int mask = 0, writePos = 0, filled = 0;
};

class SincReader
{
public:
    static constexpr int kHalf = 20;      // taps on each side of the read position
    static constexpr int kPhases = 256;   // table steps per sample
    static constexpr float kBeta = 6.0f;  // Kaiser window shape

    /** Builds the table now (call from prepare, so the audio thread never does it). */
    static void warm() { table(); }

    /** Smallest delay (in samples) that can be read without touching the future. */
    static constexpr int minDelay() { return kHalf; }
    /** Input samples the kernel needs on each side at this scale. */
    static int reach (double scale) { return (int) std::ceil ((double) kHalf * std::max (1.0, scale)) + 1; }

    /** Same result as read() within float rounding, about 3x faster: fixed-point kernel positions, no per-tap branches on the fast path.
        Only for delays that keep every tap inside the filled part of the ring (delay >= reach (scale), delay + kHalf * scale <= available). */
    static float readFast (const Ring& r, double delay, double scale)
    {
        const float* tab = table().data();
        const double s = std::max (1.0, scale);
        const int i = (int) std::floor (delay);
        const double f = delay - (double) i;
        const int jLo = (int) std::ceil (-(double) kHalf * s - f), jHi = (int) std::floor ((double) kHalf * s - f);
        const double x0 = (((double) jLo + f) / s + (double) kHalf) * (double) kPhases;
        std::int64_t xi = (std::int64_t) (x0 * 65536.0);
        const std::int64_t dx = (std::int64_t) ((double) kPhases / s * 65536.0);
        const float* b = r.raw();
        const int mask = r.indexMask();
        const int n = jHi - jLo + 1;
        // sample for tap j is at index (writeIndex - (i - j)) & mask; consecutive taps are consecutive indices
        const int first = (r.writeIndex() - (i - jLo)) & mask;
        float acc0 = 0.0f, acc1 = 0.0f;
        const float inv = 1.0f / 65536.0f;
        int k = 0;
        if (first + n <= mask + 1)
        {
            const float* src = b + first;
            for (; k + 1 < n; k += 2)
            {
                const int ip0 = (int) (xi >> 16); const float a0 = (float) (xi & 0xFFFF) * inv; xi += dx;
                const int ip1 = (int) (xi >> 16); const float a1 = (float) (xi & 0xFFFF) * inv; xi += dx;
                acc0 += (tab[ip0] + a0 * (tab[ip0 + 1] - tab[ip0])) * src[k];
                acc1 += (tab[ip1] + a1 * (tab[ip1 + 1] - tab[ip1])) * src[k + 1];
            }
        }
        for (; k < n; ++k)
        {
            const int ip = (int) (xi >> 16); const float a = (float) (xi & 0xFFFF) * inv; xi += dx;
            acc0 += (tab[ip] + a * (tab[ip + 1] - tab[ip])) * b[(first + k) & mask];
        }
        return (acc0 + acc1) * (float) (1.0 / s);
    }

    /** Value of the signal `delay` samples ago (fractional). scale = 1: plain interpolation. */
    static float read (const Ring& r, double delay, double scale = 1.0)
    {
        const float* tab = table().data();
        const double s = std::max (1.0, scale);
        const int i = (int) std::floor (delay);
        const double f = delay - (double) i;
        // input positions m = i - j (delay index) with kernel argument u = (j + f) / s, |u| < kHalf
        const int jLo = (int) std::ceil (-(double) kHalf * s - f), jHi = (int) std::floor ((double) kHalf * s - f);
        const double step = (double) kPhases / s;
        double x = (((double) jLo + f) / s + (double) kHalf) * (double) kPhases;
        float acc = 0.0f;
        const bool fast = i - jHi >= 1 && i - jLo <= r.available();
        for (int j = jLo; j <= jHi; ++j, x += step)
        {
            const int ip = std::max (0, (int) x);
            const float a = (float) (x - (double) ip);
            const float w = tab[ip] + a * (tab[ip + 1] - tab[ip]);
            acc += w * (fast ? r.at (i - j) : r.read (i - j));
        }
        return acc * (float) (1.0 / s);
    }

private:
    static const std::vector<float>& table()
    {
        static const std::vector<float> t = [] {
            const int n = 2 * kHalf * kPhases + 2;
            std::vector<float> v ((size_t) n, 0.0f);
            auto i0 = [] (double x) { double s = 1.0, t2 = 1.0; for (int k = 1; k < 40; ++k) { t2 *= (x / (2.0 * k)) * (x / (2.0 * k)); s += t2; } return s; };
            const double pi = 3.14159265358979323846;
            for (int k = 0; k < n; ++k)
            {
                const double u = (double) k / (double) kPhases - (double) kHalf;
                const double sinc = std::fabs (u) < 1.0e-12 ? 1.0 : std::sin (pi * u) / (pi * u);
                const double q = u / (double) kHalf;
                const double win = std::fabs (q) >= 1.0 ? 1.0 / i0 ((double) kBeta) : i0 ((double) kBeta * std::sqrt (1.0 - q * q)) / i0 ((double) kBeta);
                v[(size_t) k] = (float) (sinc * win);
            }
            return v;
        }();
        return t;
    }
};
} // namespace ptfx
