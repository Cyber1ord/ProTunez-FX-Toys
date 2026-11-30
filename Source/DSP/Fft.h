// ProTunez FX Toys — iterative radix-2 complex FFT (Cooley & Tukey 1965). Pure C++ (no JUCE).
// Tables are built in prepare(); forward() and inverse() work in place and never allocate.
#pragma once

#include <cmath>
#include <utility>
#include <vector>

namespace ptfx
{
class Fft
{
public:
    /** n must be a power of two (64..65536). */
    void prepare (int n)
    {
        int size = 64;
        while (size < n && size < 65536) size <<= 1;
        count = size;
        int bits = 0;
        while ((1 << bits) < count) ++bits;
        rev.assign ((size_t) count, 0);
        for (int i = 0; i < count; ++i)
        {
            int r = 0;
            for (int b = 0; b < bits; ++b)
                if (i & (1 << b)) r |= 1 << (bits - 1 - b);
            rev[(size_t) i] = r;
        }
        cosT.assign ((size_t) count / 2, 0.0f);
        sinT.assign ((size_t) count / 2, 0.0f);
        for (int i = 0; i < count / 2; ++i)
        {
            const double a = -6.283185307179586476925 * (double) i / (double) count;
            cosT[(size_t) i] = (float) std::cos (a);
            sinT[(size_t) i] = (float) std::sin (a);
        }
    }

    /** X[k] = sum x[n] exp (-2 pi i k n / N), in place. */
    void forward (float* re, float* im) const { transform (re, im, false); }

    /** x[n] = 1/N sum X[k] exp (+2 pi i k n / N), in place. */
    void inverse (float* re, float* im) const
    {
        transform (re, im, true);
        const float s = 1.0f / (float) count;
        for (int i = 0; i < count; ++i) re[i] *= s, im[i] *= s;
    }

    int size() const { return count; }

private:
    int count = 0;
    std::vector<int> rev;
    std::vector<float> cosT, sinT;

    void transform (float* re, float* im, bool inv) const
    {
        for (int i = 0; i < count; ++i)
        {
            const int j = rev[(size_t) i];
            if (j > i) { std::swap (re[i], re[j]); std::swap (im[i], im[j]); }
        }
        const float sgn = inv ? -1.0f : 1.0f; // inverse conjugates the twiddles
        for (int len = 2; len <= count; len <<= 1)
        {
            const int half = len / 2, stride = count / len;
            for (int base = 0; base < count; base += len)
                for (int k = 0; k < half; ++k)
                {
                    const float wr = cosT[(size_t) (k * stride)], wi = sgn * sinT[(size_t) (k * stride)];
                    const int a = base + k, b = a + half;
                    const float tr = re[b] * wr - im[b] * wi, ti = re[b] * wi + im[b] * wr;
                    re[b] = re[a] - tr;
                    im[b] = im[a] - ti;
                    re[a] += tr;
                    im[a] += ti;
                }
        }
    }
};
} // namespace ptfx
