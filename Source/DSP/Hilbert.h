// ProTunez FX Toys — single-sideband frequency shifter (v0.6 Task 11).
// A pair of IIR all-pass chains whose outputs stay 90 degrees apart (the polyphase all-pass Hilbert transformer;
// Gerzon 1973; Gazsi 1985; Renfors & Saramaki 1987), then the Weaver/Hartley single-sideband sum
// out = I cos (w t) - Q sin (w t). Every frequency moves by the same number of Hz, the mirror image is down by 40 dB or more.
// The coefficients were fitted for this plug-in (minimax on the phase difference, 5 sections per path, 40 Hz to 0.45 * fs at 44.1 kHz).
#pragma once

#include "Common.h"
#include <cmath>

namespace ptfx
{
/** y[n] = a (x[n] + y[n-2]) - x[n-2]: a first-order all-pass in z^-2. */
struct Allpass2
{
    float a = 0.0f, x1 = 0.0f, x2 = 0.0f, y1 = 0.0f, y2 = 0.0f;
    float process (float x)
    {
        const float y = a * (x + y2) - x2;
        x2 = x1; x1 = x; y2 = y1; y1 = undenorm (y);
        return y;
    }
    void reset() { x1 = x2 = y1 = y2 = 0.0f; }
};

class HilbertPair
{
public:
    static constexpr int kSections = 5;
    HilbertPair()
    {
        static const float cI[kSections] = { 0.0881696843f, 0.5275022271f, 0.9488351896f, 0.9871553865f, 0.8319482377f };
        static const float cQ[kSections] = { 0.298333451f, 0.709894636f, 0.9060591394f, 0.973092442f, 0.9962133526f };
        for (int k = 0; k < kSections; ++k) { pi[k].a = cI[k]; pq[k].a = cQ[k]; }
    }
    void reset() { for (int k = 0; k < kSections; ++k) { pi[k].reset(); pq[k].reset(); } qDelay = 0.0f; }
    /** i and q are 90 degrees apart (q lags i by 90 degrees for positive frequencies, or leads: see FrequencyShifter). */
    void process (float x, float& i, float& q)
    {
        float a = x, b = qDelay;
        qDelay = x;
        for (int k = 0; k < kSections; ++k) { a = pi[k].process (a); b = pq[k].process (b); }
        i = a; q = b;
    }

private:
    Allpass2 pi[kSections], pq[kSections];
    float qDelay = 0.0f;
};

class FrequencyShifter
{
public:
    void prepare (double sampleRate) { sr = sampleRate; reset(); }
    void reset() { hil.reset(); re = 1.0; im = 0.0; }
    void setShiftHz (float hz) { const double w = 2.0 * 3.14159265358979323846 * (double) hz / sr; cr = std::cos (w); ci = std::sin (w); }
    float process (float x)
    {
        float i, q;
        hil.process (x, i, q);
        const float y = (float) ((double) i * re - (double) q * im);
        const double nr = re * cr - im * ci, ni = re * ci + im * cr;
        const double norm = 1.5 - 0.5 * (nr * nr + ni * ni); // keeps |phasor| = 1
        re = nr * norm; im = ni * norm;
        return y;
    }

private:
    HilbertPair hil;
    double sr = 48000.0, re = 1.0, im = 0.0, cr = 1.0, ci = 0.0;
};
} // namespace ptfx
