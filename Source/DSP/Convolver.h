// ProTunez FX Toys — non-uniform partitioned FFT convolution (v0.6 Task 18, Ruling 15). Pure C++ (no JUCE).
// Method: partitioned overlap-save convolution with a uniform head and a longer-partition tail (Gardner 1995, "Efficient convolution
// without input-output delay"; Garcia 2002, "Optimal filter partition for efficient convolution with short input/output delay";
// Wefers 2015, "Partitioned convolution algorithms for real-time auralization"). Written from those papers; no third-party code.
//   Head: partitions of B samples (FFT 2B) cover the IR from 0 to 16 B and are done in every block.
//   Tail: partitions of 8 B (FFT 16 B) cover the rest. The tail's forward FFT is done in the head block after its input block is
//         complete, its multiply-accumulates are spread over the next 6 head blocks and its inverse FFT is done in the 8th block, so no
//         block does much more than the average (Task 18 test 3). The result is needed 16 B after the input, which leaves one block spare.
// Stereo input is two real signals in one complex FFT (l + i r), split into two half spectra afterwards, and the two outputs are packed
// the same way into one inverse FFT. The convolver delays its output by exactly B samples (latency() == B).
// Kernels (IrKernel) are built on any thread other than the audio thread; the audio thread only reads them.
#pragma once
#include "Common.h"
#include "Fft.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#if defined(__GNUC__) || defined(__clang__)
 #define PTFX_RESTRICT __restrict__
#else
 #define PTFX_RESTRICT __restrict
#endif

namespace ptfx
{
namespace convolver
{
constexpr int kHeadParts = 16; // the head covers IR samples [0, 16 B)
constexpr int kTailRatio = 8;  // a tail partition is 8 B long
constexpr int kTailSlices = 6; // the tail's multiply-accumulates are spread over this many blocks

inline std::uint64_t fftOps (int n) { int lg = 0; while ((1 << lg) < n) ++lg; return (std::uint64_t) (n / 2) * (std::uint64_t) lg; }
inline bool validPartition (int B) { return B >= 32 && B <= 4096 && (B & (B - 1)) == 0; }
} // namespace convolver

/** An impulse response as partition spectra. 1 channel = mono (the same kernel on both sides), 2 = stereo (left and right kernels, no
    crossing), 4 = true stereo in the order LL, LR, RL, RR (index = input * 2 + output). Build off the audio thread. */
struct IrKernel
{
    int channels = 0, length = 0, B = 0;
    int sets = 0;          // distinct spectra per partition: 1, 2 or 4
    int map[2][2] = { { -1, -1 }, { -1, -1 } }; // (input, output) -> set, or -1 when that path is silent
    int headParts = 0, tailParts = 0, headBins = 0, tailBins = 0;
    std::vector<float> headRe, headIm, tailRe, tailIm; // [partition][set][bin]

    const float* headSpec (const std::vector<float>& v, int part) const { return v.data() + (size_t) part * (size_t) sets * (size_t) headBins; }
    const float* tailSpec (const std::vector<float>& v, int part) const { return v.data() + (size_t) part * (size_t) sets * (size_t) tailBins; }

    /** ir: ch channel pointers of len samples. Returns nullptr for unsupported channel counts, lengths or partition sizes. */
    static std::unique_ptr<IrKernel> build (const float* const* ir, int ch, int len, int B)
    {
        if (ir == nullptr || (ch != 1 && ch != 2 && ch != 4) || len <= 0 || ! convolver::validPartition (B)) return nullptr;
        auto k = std::make_unique<IrKernel>();
        k->channels = ch; k->length = len; k->B = B; k->sets = ch;
        if (ch == 1) { k->map[0][0] = k->map[1][1] = 0; }
        else if (ch == 2) { k->map[0][0] = 0; k->map[1][1] = 1; }
        else for (int i = 0; i < 2; ++i) for (int o = 0; o < 2; ++o) k->map[i][o] = i * 2 + o;

        const int headLen = convolver::kHeadParts * B, P = convolver::kTailRatio * B;
        k->headParts = std::min (convolver::kHeadParts, (len + B - 1) / B);
        k->tailParts = len > headLen ? (len - headLen + P - 1) / P : 0;
        k->headBins = B + 1; k->tailBins = P + 1;
        k->headRe.assign ((size_t) k->headParts * (size_t) ch * (size_t) k->headBins, 0.0f);
        k->headIm = k->headRe;
        k->tailRe.assign ((size_t) k->tailParts * (size_t) ch * (size_t) k->tailBins, 0.0f);
        k->tailIm = k->tailRe;

        Fft fh, ft;
        fh.prepare (2 * B);
        ft.prepare (2 * P);
        std::vector<float> re ((size_t) 2 * P), im ((size_t) 2 * P);
        const auto part = [&] (const Fft& fft, int N, int hop, int bins, int from, int c, float* dRe, float* dIm)
        {
            std::fill (re.begin(), re.begin() + N, 0.0f);
            std::fill (im.begin(), im.begin() + N, 0.0f);
            const int cnt = std::max (0, std::min (hop, len - from));
            if (cnt > 0) std::memcpy (re.data(), ir[c] + from, (size_t) cnt * sizeof (float));
            fft.forward (re.data(), im.data());
            std::memcpy (dRe, re.data(), (size_t) bins * sizeof (float));
            std::memcpy (dIm, im.data(), (size_t) bins * sizeof (float));
        };
        for (int p = 0; p < k->headParts; ++p)
            for (int c = 0; c < ch; ++c)
            {
                const size_t o = ((size_t) p * (size_t) ch + (size_t) c) * (size_t) k->headBins;
                part (fh, 2 * B, B, k->headBins, p * B, c, k->headRe.data() + o, k->headIm.data() + o);
            }
        for (int p = 0; p < k->tailParts; ++p)
            for (int c = 0; c < ch; ++c)
            {
                const size_t o = ((size_t) p * (size_t) ch + (size_t) c) * (size_t) k->tailBins;
                part (ft, 2 * P, P, k->tailBins, headLen + p * P, c, k->tailRe.data() + o, k->tailIm.data() + o);
            }
        return k;
    }
};

class PartitionedConvolver
{
public:
    /** B: head partition (power of two, 32..4096). maxIrSeconds sizes the input spectra history (the longest kernel this instance can run). */
    void prepare (double sampleRate, int B_, double maxIrSeconds = 20.0)
    {
        B = convolver::validPartition (B_) ? B_ : 1024;
        const std::int64_t maxIr = (std::int64_t) std::ceil (std::max (0.1, maxIrSeconds) * sampleRate);
        const int P = convolver::kTailRatio * B;
        const int maxTail = (int) std::max<std::int64_t> (1, (maxIr - (std::int64_t) convolver::kHeadParts * B + P - 1) / P);
        head.prepare (B, convolver::kHeadParts);
        tail.prepare (P, maxTail);
        ringMask = 1;
        while (ringMask < 32 * B) ringMask <<= 1;
        --ringMask;
        ringL.assign ((size_t) ringMask + 1, 0.0f); ringR = ringL;
        tmpL.assign ((size_t) 2 * P, 0.0f); tmpR = tmpL;
        for (auto* v : { &curL, &curR, &nxtL, &nxtR }) v->assign ((size_t) B, 0.0f);
        for (auto& v : tailRes) v.assign ((size_t) 2 * P, 0.0f);
        kernel = nullptr;
        reset();
    }

    /** Silences everything (history, results, counters). The kernel pointer is kept. */
    void reset()
    {
        head.clear(); tail.clear();
        for (auto* v : { &ringL, &ringR, &curL, &curR, &nxtL, &nxtR }) std::fill (v->begin(), v->end(), 0.0f);
        for (auto& v : tailRes) std::fill (v.begin(), v.end(), 0.0f);
        tailGroup[0] = tailGroup[1] = -1;
        written = 0; fill = 0; blockCount = 0; ops = 0; heardAny = false; tailActive = false; tailK = nullptr;
        readyBlock = -1;
    }

    /** Audio thread (or before audio starts). A new kernel takes effect at the next block for the head and at the next group of 8 blocks for the
        tail, so a kernel set while sound is playing is complete (ready()) only about 24 blocks later; Space waits for that before it fades. */
    void setKernel (const IrKernel* k)
    {
        if (k != nullptr && (k->B != B || k->headParts <= 0)) k = nullptr;
        kernel = k;
        if (k == nullptr) { tailK = nullptr; tailActive = false; return; }
        if (! heardAny) { readyBlock = blockCount - 1; return; } // nothing has been played yet, so nothing is missing
        if (k->tailParts == 0) { readyBlock = blockCount; return; }
        const std::int64_t latchAt = std::max<std::int64_t> (8, (blockCount + 7) / 8 * 8); // the next group starts here (phase 0)
        readyBlock = latchAt + 8;                                                          // the first block whose tail input is complete
    }
    const IrKernel* currentKernel() const { return kernel; }

    /** True when the kernel has been in for long enough that every output block from now on contains all of its partitions. */
    bool ready() const { return kernel != nullptr && blockCount > readyBlock; }
    /** True once any non-zero input has gone in since the last reset(). */
    bool heard() const { return heardAny; }

    void process (const float* inL, const float* inR, float* outL, float* outR, int n)
    {
        ops = 0;
        while (n > 0)
        {
            const int c = std::min (n, B - fill);
            bool nz = false;
            for (int i = 0; i < c; ++i)
            {
                const size_t w = (size_t) ((written + i) & ringMask);
                ringL[w] = inL[i]; ringR[w] = inR[i];
                nz |= (inL[i] != 0.0f) | (inR[i] != 0.0f);
            }
            heardAny |= nz;
            std::memcpy (outL, curL.data() + fill, (size_t) c * sizeof (float));
            std::memcpy (outR, curR.data() + fill, (size_t) c * sizeof (float));
            written += c; fill += c; n -= c;
            inL += c; inR += c; outL += c; outR += c;
            if (fill == B) { processBlock(); fill = 0; }
        }
    }

    int latency() const { return B; }
    /** Operations (FFT butterflies plus complex multiply-accumulates) done in the last process() call: deterministic, for the spreading test. */
    std::uint64_t opsThisBlock() const { return ops; }

private:
    struct Level
    {
        int P = 0, N = 0, bins = 0, cap = 0;
        Fft fft;
        std::vector<float> fdlRe, fdlIm, accRe, accIm, zr, zi;

        void prepare (int hop, int entries)
        {
            P = hop; N = 2 * hop; bins = hop + 1; cap = entries;
            fft.prepare (N);
            fdlRe.assign ((size_t) cap * 2 * (size_t) bins, 0.0f); fdlIm = fdlRe;
            accRe.assign ((size_t) 2 * (size_t) bins, 0.0f); accIm = accRe;
            zr.assign ((size_t) N, 0.0f); zi = zr;
        }
        void clear()
        {
            for (auto* v : { &fdlRe, &fdlIm, &accRe, &accIm, &zr, &zi }) std::fill (v->begin(), v->end(), 0.0f);
        }
        float* fRe (int e, int ch) { return fdlRe.data() + ((size_t) e * 2 + (size_t) ch) * (size_t) bins; }
        float* fIm (int e, int ch) { return fdlIm.data() + ((size_t) e * 2 + (size_t) ch) * (size_t) bins; }

        /** l, r: N samples. Stores the two half spectra in entry e. */
        void forward (const float* l, const float* r, int e)
        {
            std::memcpy (zr.data(), l, (size_t) N * sizeof (float));
            std::memcpy (zi.data(), r, (size_t) N * sizeof (float));
            fft.forward (zr.data(), zi.data());
            float* lr = fRe (e, 0); float* li = fIm (e, 0); float* rr = fRe (e, 1); float* ri = fIm (e, 1);
            for (int k = 0; k < bins; ++k)
            {
                const int kk = (N - k) & (N - 1);
                const float ar = zr[(size_t) k], ai = zi[(size_t) k], br = zr[(size_t) kk], bi = -zi[(size_t) kk]; // b = conj Z[N-k]
                lr[k] = 0.5f * (ar + br); li[k] = 0.5f * (ai + bi);    // (a + b) / 2
                rr[k] = 0.5f * (ai - bi); ri[k] = -0.5f * (ar - br);   // (a - b) / 2i
            }
        }
        void zeroAcc() { std::fill (accRe.begin(), accRe.end(), 0.0f); std::fill (accIm.begin(), accIm.end(), 0.0f); }

        /** acc[o] += X[e][i] * H[set (i, o)] for every path; kRe/kIm point at the partition's first set. Returns the multiply-accumulates done. */
        std::uint64_t mac (int e, const float* kRe, const float* kIm, const int (&map)[2][2])
        {
            std::uint64_t cnt = 0;
            for (int o = 0; o < 2; ++o)
                for (int i = 0; i < 2; ++i)
                {
                    const int s = map[i][o];
                    if (s < 0) continue;
                    const float* PTFX_RESTRICT xr = fRe (e, i); const float* PTFX_RESTRICT xi = fIm (e, i);
                    const float* PTFX_RESTRICT hr = kRe + (size_t) s * (size_t) bins; const float* PTFX_RESTRICT hi = kIm + (size_t) s * (size_t) bins;
                    float* PTFX_RESTRICT ar = accRe.data() + (size_t) o * (size_t) bins; float* PTFX_RESTRICT ai = accIm.data() + (size_t) o * (size_t) bins;
                    for (int k = 0; k < bins; ++k)
                    {
                        ar[k] += xr[k] * hr[k] - xi[k] * hi[k];
                        ai[k] += xr[k] * hi[k] + xi[k] * hr[k];
                    }
                    cnt += (std::uint64_t) bins;
                }
            return cnt;
        }

        /** Packs the two accumulated outputs into one spectrum, inverts, and writes the valid half (the last P samples) to oL, oR. */
        void inverse (float* oL, float* oR)
        {
            const float* ar = accRe.data(); const float* ai = accIm.data();
            const float* br = accRe.data() + bins; const float* bi = accIm.data() + bins;
            zr[0] = ar[0]; zi[0] = br[0];            // DC and Nyquist are real for a real signal
            zr[(size_t) P] = ar[P]; zi[(size_t) P] = br[P];
            for (int k = 1; k < P; ++k)
            {
                zr[(size_t) k] = ar[k] - bi[k];      // Y = A + iB
                zi[(size_t) k] = ai[k] + br[k];
                zr[(size_t) (N - k)] = ar[k] + bi[k]; // Y[N-k] = conj A + i conj B
                zi[(size_t) (N - k)] = -ai[k] + br[k];
            }
            fft.inverse (zr.data(), zi.data());
            std::memcpy (oL, zr.data() + P, (size_t) P * sizeof (float));
            std::memcpy (oR, zi.data() + P, (size_t) P * sizeof (float));
        }
    };

    int B = 1024;
    Level head, tail;
    const IrKernel* kernel = nullptr;
    const IrKernel* tailK = nullptr; // the kernel the tail group in flight runs with (latched at phase 0)
    bool tailActive = false, heardAny = false;
    std::vector<float> ringL, ringR, tmpL, tmpR, curL, curR, nxtL, nxtR;
    std::vector<float> tailRes[2]; // [group & 1]: 2 channels of P samples
    std::int64_t tailGroup[2] = { -1, -1 };
    std::int64_t written = 0, blockCount = 0, readyBlock = -1;
    std::int64_t ringMask = 0;
    int fill = 0;
    std::uint64_t ops = 0;

    void gather (std::int64_t from, int len)
    {
        for (int i = 0; i < len; ++i)
        {
            const size_t w = (size_t) ((from + i) & ringMask);
            tmpL[(size_t) i] = ringL[w]; tmpR[(size_t) i] = ringR[w];
        }
    }

    void processBlock()
    {
        const std::int64_t j = blockCount; // the output block (times jB .. (j+1)B - 1 of the convolution) computed now
        const IrKernel* k = kernel;
        const int P = tail.P;

        // ---- head
        gather (written - 2 * B, 2 * B);
        head.forward (tmpL.data(), tmpR.data(), (int) (j & (convolver::kHeadParts - 1)));
        ops += convolver::fftOps (head.N);
        if (k != nullptr)
        {
            head.zeroAcc();
            for (int p = 0; p < k->headParts; ++p)
                ops += head.mac ((int) ((j - p) & (convolver::kHeadParts - 1)), k->headSpec (k->headRe, p), k->headSpec (k->headIm, p), k->map);
            head.inverse (nxtL.data(), nxtR.data());
            ops += convolver::fftOps (head.N);
        }
        else
        {
            std::fill (nxtL.begin(), nxtL.end(), 0.0f);
            std::fill (nxtR.begin(), nxtR.end(), 0.0f);
        }

        // ---- the tail result for this block (group m was finished one block early)
        if (j >= 16)
        {
            const std::int64_t m = j / 8 - 2;
            const int b = (int) (m & 1);
            if (tailGroup[b] == m)
            {
                const float* tl = tailRes[b].data() + (size_t) (j % 8) * (size_t) B;
                const float* tr = tailRes[b].data() + (size_t) P + (size_t) (j % 8) * (size_t) B;
                for (int i = 0; i < B; ++i) { nxtL[(size_t) i] += tl[i]; nxtR[(size_t) i] += tr[i]; }
            }
        }

        // ---- the tail's share of this block: group m = j / 8 - 1 runs over the blocks j = 8 (m + 1) .. 8 (m + 1) + 7
        if (j >= 8)
        {
            const std::int64_t m = j / 8 - 1;
            const int ph = (int) (j % 8);
            if (ph == 0)
            {
                gather ((m - 1) * (std::int64_t) P, 2 * P);
                tail.forward (tmpL.data(), tmpR.data(), (int) (m % tail.cap));
                ops += convolver::fftOps (tail.N);
                tailK = k;
                tailActive = tailK != nullptr && tailK->tailParts > 0;
            }
            else if (tailActive)
            {
                const int nt = std::min (tailK->tailParts, tail.cap);
                if (ph == 1) tail.zeroAcc();
                if (ph <= convolver::kTailSlices)
                {
                    const int s = ph - 1;
                    for (int p = s * nt / convolver::kTailSlices; p < (s + 1) * nt / convolver::kTailSlices; ++p)
                    {
                        const int e = (int) (((m - p) % tail.cap + tail.cap) % tail.cap);
                        ops += tail.mac (e, tailK->tailSpec (tailK->tailRe, p), tailK->tailSpec (tailK->tailIm, p), tailK->map);
                    }
                }
                else // phase 7
                {
                    const int b = (int) (m & 1);
                    tail.inverse (tailRes[b].data(), tailRes[b].data() + (size_t) P);
                    tailGroup[b] = m;
                    ops += convolver::fftOps (tail.N);
                }
            }
        }

        std::swap (curL, nxtL);
        std::swap (curR, nxtR);
        ++blockCount;
    }
};
} // namespace ptfx
