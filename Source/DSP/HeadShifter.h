// ProTunez FX Toys — rotating-head pitch shifter (v0.6 Task 11).
// Two read heads sweep a Window-ms stretch of a delay line at (1 - ratio) samples per sample, half a window apart, and are
// cross-faded with sin^2 / cos^2 so the jump of one head is hidden under the other (the classic delay-line pitch shifter).
// Reads use the band-limited SincReader; for an up-shift the kernel is stretched so nothing above the new Nyquist is read.
#pragma once

#include "SincReader.h"
#include <cmath>

namespace ptfx
{
class HeadShifter
{
public:
    static constexpr double kMaxWindowMs = 250.0;

    void prepare (double sampleRate)
    {
        sr = sampleRate;
        SincReader::warm();
        ring.allocate ((int) (kMaxWindowMs * 0.001 * sr) + SincReader::reach (kMaxScale) + 64);
        setShift (0.0f, 80.0f);
        reset();
    }
    void reset() { ring.reset(); phase = 0.0; }

    /** semitones (with cents folded in) and the window in ms. */
    void setShift (float semitones, float windowMs)
    {
        ratio = std::pow (2.0, (double) semitones / 12.0);
        scale = ratio > 1.0 ? kGuard * ratio : 1.0;
        window = std::max (64.0, (double) windowMs * 0.001 * sr);
        base = (double) SincReader::reach (scale);
    }
    /** Mean delay of the output against the input, in samples (what the loop time must give back). */
    double meanDelay() const { return base + 0.5 * window; }
    double ratioNow() const { return ratio; }

    float process (float x)
    {
        ring.push (x);
        phase += (1.0 - ratio) / window;
        phase -= std::floor (phase);
        const double pa = phase, pb = phase + 0.5 - std::floor (phase + 0.5);
        const double sa = std::sin (3.14159265358979323846 * pa), sb = std::sin (3.14159265358979323846 * pb);
        const float wa = (float) (sa * sa), wb = (float) (sb * sb);
        float y = 0.0f;
        if (wa > 1.0e-6f) y += wa * SincReader::read (ring, base + window * pa, scale);
        if (wb > 1.0e-6f) y += wb * SincReader::read (ring, base + window * pb, scale);
        return y;
    }

private:
    static constexpr double kGuard = 1.2;    // kernel stretch beyond the ratio: the stop band starts below the new Nyquist
    static constexpr double kMaxScale = 1.2 * 4.0;
    Ring ring;
    double sr = 48000.0, ratio = 1.0, scale = 1.0, window = 3840.0, base = 20.0, phase = 0.0;
};
} // namespace ptfx
