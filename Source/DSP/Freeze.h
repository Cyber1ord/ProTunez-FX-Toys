// ProTunez FX Toys — Freeze effect (v0.6 Task 13). Pure C++ (no JUCE).
// The spectral hold (SpectralFreeze: phase vocoder with identity phase locking, Flanagan & Golden 1966; Laroche & Dolson 1999)
// layered over, or replacing, the live input. The beat-synced stutter (Stutter.h, Task 14) runs after the hold; both can run together. Latency 0 (Ruling 13).
#pragma once
#include "Common.h"
#include "SpectralFreeze.h"
#include "Stutter.h"
#include <algorithm>
#include <vector>

namespace ptfx
{
class Freeze : public Effect
{
public:
    struct Params
    {
        bool hold = false;
        float captureMs = 250.0f, drift = 0.2f, toneDbPerOct = 0.0f, attackMs = 80.0f, releaseMs = 400.0f, levelDb = 0.0f;
        float live = 1.0f;  // 0..1: live input level while frozen (1 = layer, 0 = replace)
        float mix = 1.0f;   // 0..1
        Stutter::Params stutter;
    };

    void setParams (const Params& p)
    {
        params = p;
        SpectralFreeze::Params s;
        s.captureMs = p.captureMs; s.drift = p.drift; s.toneDbPerOct = p.toneDbPerOct;
        s.attackMs = p.attackMs; s.releaseMs = p.releaseMs; s.levelDb = p.levelDb;
        sf.setParams (s);
        sf.setHold (p.hold);
        st.setParams (p.stutter);
        mixSm.setTarget (p.mix);
        liveSm.setTarget (p.live);
        if (! prepared) { mixSm.snap (p.mix); liveSm.snap (p.live); }
    }

    void prepare (double sampleRate, int maxBlock) override
    {
        block = std::max (1, maxBlock);
        sf.prepare (sampleRate, block);
        st.prepare (sampleRate, block);
        wl.assign ((size_t) block, 0.0f); wr = wl; env = wl;
        mixSm.prepare (sampleRate, 20.0f); liveSm.prepare (sampleRate, 20.0f);
        prepared = true;
        setParams (params);
        mixSm.snap (params.mix); liveSm.snap (params.live);
    }

    void reset() override { sf.reset(); st.reset(); mixSm.snap (params.mix); liveSm.snap (params.live); }
    int latency() const override { return 0; }
    void setTransport (const Transport& t) override { st.setTransport (t); }
    void stutterPress() { st.press(); }
    void stutterRelease() { st.release(); }
    float meter() const override { return sf.envelope(); }

    void process (float* l, float* r, int n) override
    {
        for (int done = 0; done < n; done += block)
        {
            const int m = std::min (block, n - done);
            float* pl = l + done; float* pr = r + done;
            sf.process (pl, pr, wl.data(), wr.data(), m, env.data());
            for (int i = 0; i < m; ++i)
            {
                const float mix = mixSm.next(), live = liveSm.next();
                const float dry = 1.0f - env[(size_t) i] * (1.0f - live);
                pl[i] = (1.0f - mix) * pl[i] + mix * (dry * pl[i] + wl[(size_t) i]);
                pr[i] = (1.0f - mix) * pr[i] + mix * (dry * pr[i] + wr[(size_t) i]);
            }
            st.process (pl, pr, m);
        }
    }

    const SpectralFreeze& spectral() const { return sf; }
    const Stutter& stutter() const { return st; }

private:
    Params params;
    SpectralFreeze sf;
    Stutter st;
    Smoothed mixSm, liveSm;
    std::vector<float> wl, wr, env;
    int block = 256;
    bool prepared = false;
};
} // namespace ptfx
