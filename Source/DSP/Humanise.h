// ProTunez FX Toys — humanising for harmony voices (v0.6 Task 6, Rulings 8 and 9). Pure C++ (no JUCE).
// PinkDrift: 1/f-like slow wander by the Voss-McCartney method (Voss and Clarke 1978; McCartney's row-update variant): three rows of
// random values, row k redrawn every 2^(k+1) ticks (chosen by the trailing zeros of a tick counter), summed and joined linearly between
// ticks. With tickHz = 8 the rows change at 4, 2 and 1 Hz, so the spectrum falls roughly as 1/f from about 0.4 to 4 Hz
// (Ruling: a 0.1-3 Hz band would leave the 3 s windows of the tests with wildly different RMS; measured 5 % / 95 % of 3 s windows: 0.63 / 1.34 x).
// VoiceVariation: the fixed per-voice draws (onset lag, own vibrato rate and depth, glide time, noise seeds) from a seeded LCG,
// so every voice index sounds the same on every run and no two voices share a draw.
#pragma once

#include <cmath>
#include <cstdint>

namespace ptfx
{
class PinkDrift
{
public:
    /** 1 / 0.95: the measured long-run RMS of three summed uniform rows joined linearly (tickHz 8) is 0.95, so next() has unit RMS. */
    static constexpr float kNorm = 1.05f;

    void seed (std::uint32_t s)
    {
        lcg = s * 2654435761u + 0x9E3779B9u;
        counter = 0;
        for (auto& r : rows) r = draw();
        prev = target = (rows[0] + rows[1] + rows[2]) * kNorm;
        ph = 0.0f;
    }
    /** `ctrlHz` = how often next() is called; `tickHz` = the fastest row's redraw rate x 2. */
    void prepare (double ctrlHz, double tickHz) { step = (float) (tickHz / ctrlHz); }
    float next()
    {
        ph += step;
        while (ph >= 1.0f)
        {
            ph -= 1.0f;
            ++counter;
            const std::uint32_t c = counter;
            int idx = 0;
            while (idx < 3 && ((c >> idx) & 1u) == 0u) ++idx;
            if (idx < 3) rows[idx] = draw();
            prev = target;
            target = (rows[0] + rows[1] + rows[2]) * kNorm;
        }
        return prev + ph * (target - prev);
    }

private:
    float draw()
    {
        lcg = lcg * 1664525u + 1013904223u;
        return (float) (lcg >> 8) * (2.0f / 16777216.0f) - 1.0f;
    }
    std::uint32_t lcg = 1, counter = 0;
    float rows[3] {}, prev = 0.0f, target = 0.0f, ph = 0.0f, step = 0.01f;
};

struct VoiceVariation
{
    float lagMs = 8.0f;     // onset lag at Variation 100 %: 8-40 ms, the four voices in four different 8 ms bands (at least 4.8 ms apart)
    float vibRateHz = 5.5f; // own vibrato rate 4.5-6.5 Hz
    float vibDepth = 0.8f;  // own vibrato depth, 0.6-1.0 x the lead's measured vibrato
    float glideMs = 50.0f;  // glide per note change, 30-80 ms
    std::uint32_t driftSeed = 1, wanderSeed = 2;

    static VoiceVariation forVoice (int index)
    {
        static constexpr int slot[4] = { 1, 3, 0, 2 };
        std::uint32_t x = (std::uint32_t) (index + 1) * 0x9E3779B1u + 12345u;
        auto u = [&x]
        {
            x = x * 1664525u + 1013904223u;
            return (float) (x >> 8) / 16777216.0f;
        };
        VoiceVariation v;
        v.lagMs = 8.0f + 8.0f * ((float) slot[index & 3] + 0.3f + 0.4f * u());
        v.vibRateHz = 4.5f + 2.0f * u();
        v.vibDepth = 0.6f + 0.4f * u();
        v.glideMs = 30.0f + 50.0f * u();
        v.driftSeed = x ^ 0xA511E9B3u;
        v.wanderSeed = x * 747796405u + 2891336453u;
        return v;
    }
};
} // namespace ptfx
