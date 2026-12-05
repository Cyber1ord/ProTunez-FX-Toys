// ProTunez FX Toys — Space, a convolution reverb (v0.6 Task 18). Pure C++ (no JUCE).
// The sound comes from PartitionedConvolver (Convolver.h: partitioned overlap-save FFT convolution, Gardner 1995; Garcia 2002; Wefers 2015).
// Around it: a pre-delay, a 50 ms kernel cross-fade, mid/side width, 12 dB/oct low and high cuts, a ducker that follows the dry sound and a
// spectral hold of the wet sound (SpectralFreeze, Task 13) as the "Freeze" switch.
// Kernels (IrKernel) are made by another thread and handed over with setKernel(); the audio thread never allocates or frees one: a kernel it
// has finished with comes back through takeRetired() and is freed by the caller.
// A new kernel runs on the idle one of two convolvers that has been listening to the input all along. It is complete only after the tail
// pipeline has filled (about 24 head blocks, 0.5 s), so the cross-fade starts then (Ruling, Task 18) and the old sound plays until it does.
// Latency: exactly B (partitionFor), and the dry path is delayed by the same B, so the mix lines up.
#pragma once
#include "Common.h"
#include "Convolver.h"
#include "SpectralFreeze.h"
#include "VoiceCore.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace ptfx
{
class Space : public Effect
{
public:
    struct Params
    {
        float preDelayMs = 0.0f;     // 0..250
        float width = 1.0f;          // 0..2 (1 = as the IR)
        float lowCutHz = 20.0f;      // off at <= 20.5
        float highCutHz = 20000.0f;  // off at >= 19900
        float duck = 0.0f;           // 0..1
        float inDb = 0.0f, outDb = 0.0f;
        float mix = 0.35f;           // 0..1
        bool freeze = false;
    };

    /** The head partition: the largest power of two not above the shared latency L (Ruling 15). */
    static int partitionFor (double sr)
    {
        const int L = std::max (36, VoiceCore::latencyFor (sr));
        int b = 1;
        while (b * 2 <= L) b *= 2;
        return b;
    }

    void setParams (const Params& p)
    {
        params = p;
        inSm.setTarget (dbToGain (clampv (p.inDb, -24.0f, 24.0f)));
        outSm.setTarget (dbToGain (clampv (p.outDb, -24.0f, 24.0f)));
        widthSm.setTarget (clampv (p.width, 0.0f, 2.0f));
        mixSm.setTarget (clampv (p.mix, 0.0f, 1.0f));
        preSm.setTarget (clampv (p.preDelayMs, 0.0f, 250.0f));
        if (prepared) { setCuts(); sf.setHold (p.freeze); }
        if (! prepared) { inSm.snap (inSm.getTarget()); outSm.snap (outSm.getTarget()); widthSm.snap (widthSm.getTarget()); mixSm.snap (mixSm.getTarget()); preSm.snap (preSm.getTarget()); }
    }

    void prepare (double sampleRate, int maxBlockSize) override
    {
        sr = sampleRate;
        B = partitionFor (sr);
        block = std::max (1, maxBlockSize);
        for (auto& c : conv) c.prepare (sr, B);
        sf.prepare (sr, block);
        fadeLen = std::max (1, (int) std::lround (0.050 * sr));
        for (auto* v : { &xl, &xr, &wl, &wr, &w1l, &w1r, &fl, &fr, &env, &dl, &dr }) v->assign ((size_t) block, 0.0f);
        int sz = 1;
        while (sz < 2 * B) sz <<= 1;
        dryMask = sz - 1;
        dryL.assign ((size_t) sz, 0.0f); dryR = dryL;
        pre[0].allocate ((int) std::ceil (0.25 * sr) + 8); pre[1].allocate ((int) std::ceil (0.25 * sr) + 8);
        for (auto* s : { &inSm, &outSm, &widthSm, &mixSm, &preSm, &duckSm }) s->prepare (sr, 20.0f);
        duckAtt = (float) std::exp (-1.0 / (0.005 * sr));
        duckRel = (float) std::exp (-1.0 / (0.3 * sr));
        prepared = true;
        setParams (params);
        for (auto* s : { &inSm, &outSm, &widthSm, &mixSm, &preSm }) s->snap (s->getTarget());
        duckSm.snap (1.0f);
        reset();
    }

    void reset() override
    {
        if (fading_) finishSwap();
        for (auto& c : conv) c.reset();
        sf.reset();
        std::fill (dryL.begin(), dryL.end(), 0.0f); std::fill (dryR.begin(), dryR.end(), 0.0f);
        dryPos = 0;
        pre[0].reset(); pre[1].reset();
        for (auto* f : { &hp[0], &hp[1], &lp[0], &lp[1] }) f->reset();
        duckEnv = 0.0f;
        duckSm.snap (1.0f);
        warming = false;
        ops = 0;
    }

    int latency() const override { return prepared ? B : partitionFor (sr); }

    /** Message thread: hands over a kernel (it must outlive its use: wait for takeRetired()). Returns a kernel that was waiting and has been
        replaced before the audio thread took it (the caller frees it), or nullptr. */
    const IrKernel* setKernel (const IrKernel* k) { return pending.exchange (k, std::memory_order_acq_rel); }

    /** Message thread: a kernel the audio thread has finished with, or nullptr. Call until it returns nullptr. */
    const IrKernel* takeRetired()
    {
        const unsigned r = retiredRead.load (std::memory_order_relaxed);
        if (r == retiredWrite.load (std::memory_order_acquire)) return nullptr;
        const IrKernel* k = retired[r % kRetired];
        retiredRead.store (r + 1, std::memory_order_release);
        return k;
    }

    int swapCount() const { return swaps.load (std::memory_order_relaxed); }
    /** Any thread: a kernel is waiting, warming up or cross-fading (the audio thread refreshes this at the end of every chunk). */
    bool busy() const { return pending.load (std::memory_order_acquire) != nullptr || busyFlag.load (std::memory_order_relaxed); }
    bool fading() const { return fading_; }
    std::uint64_t opsThisBlock() const { return ops; }
    const SpectralFreeze& spectral() const { return sf; }

    void process (float* left, float* right, int n) override
    {
        ops = 0;
        for (int done = 0; done < n; done += block)
        {
            const int m = std::min (block, n - done);
            chunk (left + done, right + done, m);
        }
    }

private:
    static constexpr unsigned kRetired = 8;

    Params params;
    PartitionedConvolver conv[2];
    int cur = 0;                  // the convolver that is heard
    bool warming = false, fading_ = false;
    int fadePos = 0, fadeLen = 2400;
    std::atomic<const IrKernel*> pending { nullptr };
    const IrKernel* retired[kRetired] = {};
    std::atomic<unsigned> retiredRead { 0 }, retiredWrite { 0 };
    std::atomic<int> swaps { 0 };
    std::atomic<bool> busyFlag { false };

    SpectralFreeze sf;
    DelayLine pre[2];
    Biquad hp[2], lp[2];
    bool hpOn = false, lpOn = false;
    Smoothed inSm, outSm, widthSm, mixSm, preSm, duckSm;
    std::vector<float> xl, xr, wl, wr, w1l, w1r, fl, fr, env, dl, dr, dryL, dryR;
    int dryMask = 0, dryPos = 0, block = 256, B = 1024;
    float duckEnv = 0.0f, duckAtt = 0.9f, duckRel = 0.999f;
    double sr = 48000.0;
    bool prepared = false;
    std::uint64_t ops = 0;

    void setCuts()
    {
        hpOn = params.lowCutHz > 20.5f;
        lpOn = params.highCutHz < 19900.0f;
        for (auto& f : hp) f.set (Biquad::Type::highPass, clampv (params.lowCutHz, 20.0f, 1000.0f), 0.70710678f, 0.0f, sr);
        for (auto& f : lp) f.set (Biquad::Type::lowPass, clampv (params.highCutHz, 1000.0f, 20000.0f), 0.70710678f, 0.0f, sr);
    }

    void pushRetired (const IrKernel* k)
    {
        if (k == nullptr) return;
        const unsigned w = retiredWrite.load (std::memory_order_relaxed);
        if (w - retiredRead.load (std::memory_order_acquire) >= kRetired) return; // the caller is not collecting: the kernel stays owned by it
        retired[w % kRetired] = k;
        retiredWrite.store (w + 1, std::memory_order_release);
    }

    void finishSwap()
    {
        const int old = 1 - cur;
        pushRetired (conv[cur].currentKernel());
        conv[cur].setKernel (nullptr);
        cur = old;
        fading_ = false;
        fadePos = 0;
        swaps.fetch_add (1, std::memory_order_relaxed);
    }

    /** Start of a chunk: take a waiting kernel, start the cross-fade once the new kernel is complete. */
    void manageKernels()
    {
        if (! warming && ! fading_)
        {
            if (const IrKernel* k = pending.exchange (nullptr, std::memory_order_acq_rel))
            {
                if (conv[cur].currentKernel() == nullptr && ! conv[cur].heard()) { conv[cur].setKernel (k); swaps.fetch_add (1, std::memory_order_relaxed); }
                else { conv[1 - cur].setKernel (k); warming = true; }
            }
        }
        if (warming && conv[1 - cur].ready())
        {
            warming = false;
            fading_ = true;
            fadePos = 0;
        }
    }

    void chunk (float* l, float* r, int m)
    {
        manageKernels();

        // dry (delayed by B, so it lines up with the wet), the duck follower on it, and the pre-delayed convolver input
        for (int i = 0; i < m; ++i)
        {
            const size_t rd = (size_t) ((dryPos - B) & dryMask), wr_ = (size_t) (dryPos & dryMask);
            dl[(size_t) i] = dryL[rd]; dr[(size_t) i] = dryR[rd];
            dryL[wr_] = l[i]; dryR[wr_] = r[i];
            ++dryPos;
            const float g = inSm.next();
            pre[0].push (l[i] * g); pre[1].push (r[i] * g);
            const float d = std::max (1.0f, preSm.next() * 0.001f * (float) sr + 1.0f);
            xl[(size_t) i] = pre[0].readFrac (d); xr[(size_t) i] = pre[1].readFrac (d);
        }

        conv[cur].process (xl.data(), xr.data(), wl.data(), wr.data(), m);
        conv[1 - cur].process (xl.data(), xr.data(), w1l.data(), w1r.data(), m);
        ops += conv[0].opsThisBlock() + conv[1].opsThisBlock();
        if (fading_)
            for (int i = 0; i < m; ++i)
            {
                const float g = std::min (1.0f, (float) fadePos / (float) fadeLen);
                wl[(size_t) i] += g * (w1l[(size_t) i] - wl[(size_t) i]);
                wr[(size_t) i] += g * (w1r[(size_t) i] - wr[(size_t) i]);
                ++fadePos;
            }
        if (fading_ && fadePos >= fadeLen) finishSwap();
        busyFlag.store (warming || fading_, std::memory_order_relaxed);

        // freeze: the wet sound is held and replaces itself while the hold is on
        sf.process (wl.data(), wr.data(), fl.data(), fr.data(), m, env.data());

        const bool useHp = hpOn, useLp = lpOn;
        for (int i = 0; i < m; ++i)
        {
            const float e = env[(size_t) i];
            float yl = wl[(size_t) i] * (1.0f - e) + fl[(size_t) i];
            float yr = wr[(size_t) i] * (1.0f - e) + fr[(size_t) i];

            const float w = widthSm.next();
            const float mid = 0.5f * (yl + yr), side = 0.5f * (yl - yr) * w;
            yl = mid + side; yr = mid - side;
            if (useHp) { yl = hp[0].process (yl); yr = hp[1].process (yr); }
            if (useLp) { yl = lp[0].process (yl); yr = lp[1].process (yr); }

            const float lvl = std::max (std::fabs (dl[(size_t) i]), std::fabs (dr[(size_t) i]));
            duckEnv = undenorm (lvl > duckEnv ? lvl + duckAtt * (duckEnv - lvl) : lvl + duckRel * (duckEnv - lvl));
            const float over = clampv ((gainToDb (duckEnv) + 40.0f) / 10.0f, 0.0f, 1.0f);
            duckSm.setTarget (1.0f - clampv (params.duck, 0.0f, 1.0f) * over * (1.0f - dbToGain (-18.0f)));
            const float wg = outSm.next() * duckSm.next(), mx = mixSm.next();
            l[i] = undenorm (dl[(size_t) i] * (1.0f - mx) + yl * wg * mx);
            r[i] = undenorm (dr[(size_t) i] * (1.0f - mx) + yr * wg * mx);
        }
    }
};
} // namespace ptfx
