// Tune Graph mode (v0.6 Tasks 8-10): pitch capture against host time, splitting of the capture into notes, and freehand drawn pitch
// curves. JUCE-free.
//
// Methods (all published, nothing taken from a product):
//  * PitchLog: a single-producer / single-consumer ring of fixed capacity. The audio thread only writes (wait-free, no allocation); the
//    message thread drains. When the consumer falls behind the oldest entries are overwritten and counted (v0.6 Ruling 10).
//  * Note segmentation: median-of-5 smoothing of the pitch track in MIDI units (a standard glitch filter), onset / offset from the
//    tracker's voicing, and a split when the smoothed pitch leaves the running note median by more than 0.6 semitone for 40 ms
//    (a hysteresis note-change detector, the same idea as the correction's note choice). The split is placed where the track
//    crosses halfway between the old and the new note. Notes shorter than 60 ms are merged into the touching neighbour closest in pitch.
//  * Freehand curves (Task 10): the mouse path is resampled onto a fixed 5 ms grid by linear interpolation (the textbook way to turn an
//    irregularly sampled path into a uniform one), pitch rounded to 1 cent (or to the nearest semitone with SNAP). The audio thread
//    reads the grid with linear interpolation in cents.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace ptfx
{
/** One pitch-tracker result: the host sample of the analysis window's centre, the pitch (0 = unvoiced) and the confidence. */
struct PitchPoint { std::int64_t host; float hz; float conf; };

/** A note block on the host timeline. start / end are host samples (end exclusive); target starts equal to detected. */
struct GraphNote { std::int64_t start, end; float detectedMidi, targetMidi; float speedMs = 25, keepVibrato = 1.0f; };

/** Number of grid points in the curves at most this many are kept (about 22 minutes of drawn curve at 5 ms). */
constexpr int kMaxCurvePoints = 1 << 18;

/** A freehand pitch curve (Task 10): MIDI values on a fixed grid, `stepSamples` apart from host sample `start`. Spans of different curves
    in one list never overlap (applyStroke trims). Between grid points the target is linear in cents; the span ends at the last point. */
struct DrawnCurve
{
    std::int64_t start = 0;
    int stepSamples = 240;
    std::vector<float> midi;
    std::int64_t end() const { return start + (std::int64_t) stepSamples * (std::int64_t) (midi.empty() ? 0 : midi.size() - 1); }
};
struct StrokePoint { std::int64_t host; float midi; };

inline int curvePointCount (const std::vector<DrawnCurve>& v)
{
    std::int64_t n = 0;
    for (const auto& c : v) n += (std::int64_t) c.midi.size();
    return (int) std::min<std::int64_t> (n, 1 << 30);
}

namespace graph_detail
{
inline float roundCents (double m) { return (float) (std::round (std::min (127.0, std::max (0.0, m)) * 100.0) / 100.0); }
inline float roundSemis (double m) { return (float) std::round (std::min (127.0, std::max (0.0, m))); }

/** Cuts the points whose host lies in [from, to] out of `c`; what is left before and after goes to `out`. A curve that has no point
    in the range is kept whole. */
inline void cutCurve (const DrawnCurve& c, std::int64_t from, std::int64_t to, std::vector<DrawnCurve>& out)
{
    const std::int64_t N = (std::int64_t) c.midi.size(), st = c.stepSamples;
    if (N == 0 || st <= 0) return;
    const std::int64_t kL = from <= c.start ? 0 : std::min (N, (from - c.start + st - 1) / st);   // points before `from`
    const std::int64_t kR = to < c.start ? 0 : std::min (N, (to - c.start) / st + 1);              // points up to and including `to`
    if (kR <= kL) { out.push_back (c); return; }                                                    // nothing inside the range
    if (kL > 0)
    {
        DrawnCurve l;
        l.start = c.start;
        l.stepSamples = c.stepSamples;
        l.midi.assign (c.midi.begin(), c.midi.begin() + (std::ptrdiff_t) kL);
        out.push_back (std::move (l));
    }
    if (kR < N)
    {
        DrawnCurve r;
        r.start = c.start + kR * st;
        r.stepSamples = c.stepSamples;
        r.midi.assign (c.midi.begin() + (std::ptrdiff_t) kR, c.midi.end());
        out.push_back (std::move (r));
    }
}
} // namespace graph_detail

/** One mouse stroke to a grid curve (message thread). Grid = round (0.005 * sr) samples, from the earliest host in the stroke. Segments
    are written in the order they were drawn, so a point earlier in time than the last one overwrites the grid values it covers and adds
    none. Values are linear between mouse points, rounded to 1 cent, or to the nearest whole semitone when `snapSemitone`. */
inline DrawnCurve resampleStroke (const StrokePoint* p, int n, double sr, bool snapSemitone)
{
    using namespace graph_detail;
    DrawnCurve c;
    c.stepSamples = std::max (1, (int) std::llround (0.005 * sr));
    if (p == nullptr || n <= 0) return c;
    std::int64_t lo = p[0].host, hi = p[0].host;
    for (int i = 1; i < n; ++i) { lo = std::min (lo, p[i].host); hi = std::max (hi, p[i].host); }
    const std::int64_t N = (hi - lo) / c.stepSamples + 1;
    std::vector<double> v ((size_t) N, std::nan (""));
    const auto put = [&] (std::int64_t k, double x) { v[(size_t) k] = x; };
    if (n == 1 || hi == lo) put (0, (double) p[n - 1].midi);
    for (int i = 1; i < n; ++i)
    {
        const std::int64_t h0 = p[i - 1].host, h1 = p[i].host;
        const double m0 = (double) p[i - 1].midi, m1 = (double) p[i].midi;
        const std::int64_t a = std::min (h0, h1), b = std::max (h0, h1);
        const std::int64_t k0 = (a - lo + c.stepSamples - 1) / c.stepSamples, k1 = (b - lo) / c.stepSamples;
        for (std::int64_t k = k0; k <= k1; ++k)
        {
            const std::int64_t h = lo + k * c.stepSamples;
            put (k, h1 == h0 ? m1 : m0 + (m1 - m0) * (double) (h - h0) / (double) (h1 - h0));
        }
    }
    double last = (double) p[0].midi;
    c.start = lo;
    c.midi.resize ((size_t) N);
    for (std::int64_t k = 0; k < N; ++k)
    {
        if (! std::isnan (v[(size_t) k])) last = v[(size_t) k];
        c.midi[(size_t) k] = snapSemitone ? roundSemis (last) : roundCents (last);
    }
    return c;
}

/** Adds a stroke: the later stroke wins where spans overlap (older curves are trimmed). Refused (false, list unchanged) if the list
    would hold more than `maxPoints` grid points. Message thread. */
inline bool applyStroke (std::vector<DrawnCurve>& curves, DrawnCurve stroke, int maxPoints = kMaxCurvePoints)
{
    if (stroke.midi.empty() || stroke.stepSamples <= 0) return true;
    std::vector<DrawnCurve> out;
    for (const auto& c : curves) graph_detail::cutCurve (c, stroke.start, stroke.end(), out);
    out.push_back (std::move (stroke));
    std::stable_sort (out.begin(), out.end(), [] (const DrawnCurve& a, const DrawnCurve& b) { return a.start < b.start; });
    if (curvePointCount (out) > maxPoints) return false;
    curves = std::move (out);
    return true;
}

/** Removes every grid point whose host lies in [from, to]. A range that holds no grid point changes nothing. */
inline void eraseRange (std::vector<DrawnCurve>& curves, std::int64_t from, std::int64_t to)
{
    std::vector<DrawnCurve> out;
    for (const auto& c : curves) graph_detail::cutCurve (c, from, to, out);
    curves = std::move (out);
}

class PitchLog
{
public:
    static constexpr int kDefaultCapacity = 1 << 18;

    /** Allocates the ring (rounded up to a power of two). Not for the audio thread. */
    void prepare (int capacity = kDefaultCapacity)
    {
        std::uint64_t c = 16;
        while (c < (std::uint64_t) std::max (capacity, 16)) c <<= 1;
        slots.reset (new Slot[(size_t) c]);
        cap = c;
        write.store (0);
        read.store (0);
        lost.store (0);
    }

    /** Consumer side: forgets everything logged so far, including the dropped count. */
    void clear()
    {
        read.store (write.load (std::memory_order_acquire), std::memory_order_relaxed);
        lost.store (0, std::memory_order_relaxed);
    }

    /** Producer side (audio thread): wait-free, no allocation. */
    void push (const PitchPoint& p) noexcept
    {
        if (cap == 0) return;
        const std::uint64_t w = write.load (std::memory_order_relaxed);
        Slot& s = slots[(size_t) (w & (cap - 1))];
        std::uint32_t hz, cf;
        std::memcpy (&hz, &p.hz, 4);
        std::memcpy (&cf, &p.conf, 4);
        s.host.store ((std::uint64_t) p.host, std::memory_order_relaxed);
        s.val.store (((std::uint64_t) cf << 32) | hz, std::memory_order_relaxed);
        write.store (w + 1, std::memory_order_release);
    }

    /** Consumer side (message thread): copies up to `maxN` entries in host order and returns how many. */
    int drain (PitchPoint* out, int maxN)
    {
        if (cap == 0 || maxN <= 0) return 0;
        std::uint64_t r = read.load (std::memory_order_relaxed);
        const std::uint64_t w = write.load (std::memory_order_acquire);
        if (w - r > cap)
        {
            lost.fetch_add (w - r - cap, std::memory_order_relaxed);
            r = w - cap;
        }
        const int m = (int) std::min<std::uint64_t> ((std::uint64_t) maxN, w - r);
        for (int i = 0; i < m; ++i) load (r + (std::uint64_t) i, out[i]);
        // The producer may have lapped the oldest entries while they were copied: those are torn, drop them.
        const std::uint64_t w2 = write.load (std::memory_order_acquire);
        int torn = 0;
        if (w2 > cap && r < w2 - cap) torn = (int) std::min<std::uint64_t> ((std::uint64_t) m, w2 - cap - r);
        if (torn > 0)
        {
            lost.fetch_add ((std::uint64_t) torn, std::memory_order_relaxed);
            std::copy (out + torn, out + m, out);
        }
        read.store (r + (std::uint64_t) m, std::memory_order_relaxed);
        return m - torn;
    }

    /** Entries lost to overflow (overwritten before they were drained). */
    std::uint64_t dropped() const
    {
        const std::uint64_t w = write.load (std::memory_order_acquire), r = read.load (std::memory_order_relaxed);
        return lost.load (std::memory_order_relaxed) + (cap != 0 && w - r > cap ? w - r - cap : 0);
    }
    std::uint64_t pushed() const { return write.load (std::memory_order_acquire); }
    int capacity() const { return (int) cap; }

private:
    struct Slot { std::atomic<std::uint64_t> host { 0 }, val { 0 }; };
    void load (std::uint64_t idx, PitchPoint& o) const
    {
        const Slot& s = slots[(size_t) (idx & (cap - 1))];
        const std::uint64_t h = s.host.load (std::memory_order_relaxed), v = s.val.load (std::memory_order_relaxed);
        o.host = (std::int64_t) h;
        const std::uint32_t hz = (std::uint32_t) (v & 0xFFFFFFFFu), cf = (std::uint32_t) (v >> 32);
        std::memcpy (&o.hz, &hz, 4);
        std::memcpy (&o.conf, &cf, 4);
    }

    std::unique_ptr<Slot[]> slots;
    std::uint64_t cap = 0;
    std::atomic<std::uint64_t> write { 0 }, read { 0 }, lost { 0 };
};

namespace graph_detail
{
inline float medianOf (std::vector<float> v)
{
    if (v.empty()) return 0.0f;
    const size_t k = v.size() / 2;
    std::nth_element (v.begin(), v.begin() + (std::ptrdiff_t) k, v.end());
    const float hi = v[k];
    if (v.size() % 2 == 1) return hi;
    const float lo = *std::max_element (v.begin(), v.begin() + (std::ptrdiff_t) k);
    return 0.5f * (lo + hi);
}
struct Seg { int a, b; }; // [a, b) in the voiced-point list; contiguous with the next segment when `touch`
} // namespace graph_detail

/** Splits a pitch capture (host order) into notes. Message thread (allocates). */
inline std::vector<GraphNote> segmentNotes (const PitchPoint* p, int n, double sr)
{
    using namespace graph_detail;
    std::vector<GraphNote> out;
    if (p == nullptr || n <= 0) return out;
    const auto ms = [sr] (double x) { return x * 1.0e-3 * sr; };

    // hop = the usual spacing of entries
    std::vector<float> d;
    for (int i = 1; i < n; ++i) if (p[i].host > p[i - 1].host) d.push_back ((float) (p[i].host - p[i - 1].host));
    const double hop = d.empty() ? 256.0 * sr / 48000.0 : (double) medianOf (d);

    // the voiced points
    std::vector<std::int64_t> host;
    std::vector<float> raw;
    for (int i = 0; i < n; ++i)
    {
        if (! (p[i].hz > 0.0f) || ! std::isfinite (p[i].hz)) continue;
        if (! host.empty() && p[i].host <= host.back()) continue;
        host.push_back (p[i].host);
        raw.push_back (69.0f + 12.0f * std::log2 (p[i].hz / 440.0f));
    }
    const int V = (int) host.size();
    if (V == 0) return out;

    // runs: a break is >= 30 ms unvoiced
    std::vector<std::pair<int, int>> runs;
    {
        int a = 0;
        for (int i = 1; i <= V; ++i)
            if (i == V || (double) (host[(size_t) i] - host[(size_t) i - 1]) - hop >= ms (30.0))
            {
                runs.push_back ({ a, i });
                a = i;
            }
    }

    // median-of-5 inside each run
    std::vector<float> sm ((size_t) V);
    for (const auto& r : runs)
        for (int i = r.first; i < r.second; ++i)
        {
            const int lo = std::max (r.first, i - 2), hi = std::min (r.second - 1, i + 2);
            sm[(size_t) i] = medianOf (std::vector<float> (raw.begin() + lo, raw.begin() + hi + 1));
        }

    // pitch-change splits inside each run
    std::vector<Seg> segs;
    std::vector<char> touchNext; // segs[i] runs straight into segs[i + 1]
    for (const auto& r : runs)
    {
        std::vector<float> vals; // smoothed values of the current note
        int noteA = r.first, cand = -1;
        auto addRange = [&] (int a, int b) { for (int k = a; k < b; ++k) vals.push_back (sm[(size_t) k]); };
        for (int j = r.first; j < r.second; ++j)
        {
            if (vals.empty() && cand < 0) { vals.push_back (sm[(size_t) j]); continue; }
            const float med = medianOf (vals), dev = sm[(size_t) j] - med;
            if (std::fabs (dev) > 0.6f)
            {
                if (cand >= 0 && (sm[(size_t) cand] - med) * dev < 0.0f) { addRange (cand, j); cand = -1; } // other direction: restart
                if (cand < 0) cand = j;
                if ((double) (host[(size_t) j] - host[(size_t) cand]) + hop >= ms (40.0))
                {
                    const int lo = std::max (cand, j - 2);
                    const float nm = medianOf (std::vector<float> (sm.begin() + lo, sm.begin() + j + 1));
                    int k = cand;
                    while (k < j && std::fabs (sm[(size_t) k] - nm) >= std::fabs (sm[(size_t) k] - med)) ++k;
                    segs.push_back ({ noteA, k });
                    touchNext.push_back (1);
                    noteA = k;
                    vals.clear();
                    addRange (k, j + 1);
                    cand = -1;
                }
            }
            else
            {
                if (cand >= 0) { addRange (cand, j); cand = -1; }
                vals.push_back (sm[(size_t) j]);
            }
        }
        segs.push_back ({ noteA, r.second });
        touchNext.push_back (0);
    }

    // notes shorter than 60 ms merge into the touching neighbour closest in pitch (alone: dropped)
    auto noteMedian = [&] (const Seg& s) { return medianOf (std::vector<float> (sm.begin() + s.a, sm.begin() + s.b)); };
    auto lengthOf = [&] (const Seg& s) { return (double) (host[(size_t) s.b - 1] - host[(size_t) s.a]) + hop; };
    bool changed = true;
    while (changed)
    {
        changed = false;
        for (size_t i = 0; i < segs.size(); ++i)
        {
            if (lengthOf (segs[i]) >= ms (60.0)) continue;
            const bool hasPrev = i > 0 && touchNext[i - 1], hasNext = i + 1 < segs.size() && touchNext[i];
            if (! hasPrev && ! hasNext)
            {
                segs.erase (segs.begin() + (std::ptrdiff_t) i);
                touchNext.erase (touchNext.begin() + (std::ptrdiff_t) i);
                changed = true;
                break;
            }
            const float m = noteMedian (segs[i]);
            const bool usePrev = hasPrev && (! hasNext || std::fabs (noteMedian (segs[i - 1]) - m) <= std::fabs (noteMedian (segs[i + 1]) - m));
            if (usePrev)
            {
                segs[i - 1].b = segs[i].b;
                touchNext[i - 1] = touchNext[i];
                segs.erase (segs.begin() + (std::ptrdiff_t) i);
                touchNext.erase (touchNext.begin() + (std::ptrdiff_t) i);
            }
            else
            {
                segs[i + 1].a = segs[i].a;
                segs.erase (segs.begin() + (std::ptrdiff_t) i);
                touchNext.erase (touchNext.begin() + (std::ptrdiff_t) i);
            }
            changed = true;
            break;
        }
    }

    const std::int64_t halfHop = (std::int64_t) std::llround (0.5 * hop);
    for (size_t i = 0; i < segs.size(); ++i)
    {
        const Seg& s = segs[i];
        GraphNote g {};
        g.start = host[(size_t) s.a] - halfHop;
        g.end = host[(size_t) s.b - 1] + halfHop;
        if (i > 0 && touchNext[i - 1]) g.start = out.back().end;
        if (touchNext[i] && i + 1 < segs.size()) g.end = (host[(size_t) s.b - 1] + host[(size_t) segs[i + 1].a]) / 2;
        g.detectedMidi = medianOf (std::vector<float> (raw.begin() + s.a, raw.begin() + s.b));
        g.targetMidi = g.detectedMidi;
        out.push_back (g);
    }
    return out;
}

/** Text form (message thread). Version 1: "PTG1 <sample rate, double bits> <count>" then one line per note: start end detected target speed
    keep (integers in decimal, floats as the hex of their IEEE bits). Exact round trip. */
inline std::string serialise (const std::vector<GraphNote>& notes, double sr)
{
    std::string s;
    char buf[160];
    std::uint64_t srb;
    std::memcpy (&srb, &sr, 8);
    std::snprintf (buf, sizeof buf, "PTG1 %016llx %zu\n", (unsigned long long) srb, notes.size());
    s += buf;
    auto bits = [] (float f) { std::uint32_t u; std::memcpy (&u, &f, 4); return (unsigned) u; };
    for (const auto& n : notes)
    {
        std::snprintf (buf, sizeof buf, "%lld %lld %08x %08x %08x %08x\n", (long long) n.start, (long long) n.end, bits (n.detectedMidi), bits (n.targetMidi),
                       bits (n.speedMs), bits (n.keepVibrato));
        s += buf;
    }
    return s;
}

/** Version 2 (Task 10): "PTG2 <rate bits> <notes> <curves>", the note lines of version 1, then per curve a line "<start> <step> <points>" and a
    line with the points (hex IEEE bits). Without curves this writes version 1, so a graph without drawing stays readable by older builds. */
inline std::string serialise (const std::vector<GraphNote>& notes, const std::vector<DrawnCurve>& curves, double sr)
{
    if (curves.empty()) return serialise (notes, sr);
    std::string v1 = serialise (notes, sr);
    const size_t nl = v1.find ('\n');
    std::string s;
    char buf[160];
    std::uint64_t srb;
    std::memcpy (&srb, &sr, 8);
    std::snprintf (buf, sizeof buf, "PTG2 %016llx %zu %zu\n", (unsigned long long) srb, notes.size(), curves.size());
    s += buf;
    s.append (v1, nl + 1, std::string::npos);
    for (const auto& c : curves)
    {
        std::snprintf (buf, sizeof buf, "%lld %d %zu\n", (long long) c.start, c.stepSamples, c.midi.size());
        s += buf;
        for (size_t i = 0; i < c.midi.size(); ++i)
        {
            std::uint32_t u;
            std::memcpy (&u, &c.midi[i], 4);
            std::snprintf (buf, sizeof buf, i == 0 ? "%08x" : " %08x", (unsigned) u);
            s += buf;
        }
        s += '\n';
    }
    return s;
}

/** Reads version 1 or 2. Returns false (and leaves `out` and `curves` empty) for anything malformed, truncated, over 4096 notes or over
    kMaxCurvePoints points, or for curves that are unsorted or overlap. A version 1 text gives no curves. */
inline bool parse (const std::string& text, std::vector<GraphNote>& out, std::vector<DrawnCurve>& curvesOut, double& sr)
{
    out.clear();
    curvesOut.clear();
    std::istringstream in (text);
    std::string magic, srHex;
    size_t count = 0, nCurves = 0;
    if (! (in >> magic >> srHex)) return false;
    const bool v2 = magic == "PTG2";
    if (! (v2 || magic == "PTG1") || srHex.size() != 16) return false;
    if (! (in >> count) || count > 4096) return false;
    if (v2 && (! (in >> nCurves) || nCurves > (size_t) kMaxCurvePoints)) return false;
    char* end = nullptr;
    const std::uint64_t srb = std::strtoull (srHex.c_str(), &end, 16);
    if (end == nullptr || *end != '\0') return false;
    double s;
    std::memcpy (&s, &srb, 8);
    if (! std::isfinite (s) || s <= 0.0) return false;
    auto fl = [] (const std::string& t, float& f)
    {
        if (t.size() != 8) return false;
        char* e = nullptr;
        const unsigned long u = std::strtoul (t.c_str(), &e, 16);
        if (e == nullptr || *e != '\0') return false;
        const std::uint32_t b = (std::uint32_t) u;
        std::memcpy (&f, &b, 4);
        return std::isfinite (f);
    };
    std::vector<GraphNote> v;
    for (size_t i = 0; i < count; ++i)
    {
        long long a, b;
        std::string d, t, sp, k;
        GraphNote g {};
        if (! (in >> a >> b >> d >> t >> sp >> k) || ! fl (d, g.detectedMidi) || ! fl (t, g.targetMidi) || ! fl (sp, g.speedMs) || ! fl (k, g.keepVibrato) || b <= a) return false;
        g.start = a;
        g.end = b;
        v.push_back (g);
    }
    std::vector<DrawnCurve> cv;
    long long total = 0;
    for (size_t i = 0; i < nCurves; ++i)
    {
        long long st;
        int step;
        size_t np;
        if (! (in >> st >> step >> np) || step <= 0 || step > 1000000 || np == 0 || (total += (long long) np) > kMaxCurvePoints) return false;
        DrawnCurve c;
        c.start = st;
        c.stepSamples = step;
        c.midi.resize (np);
        for (size_t k = 0; k < np; ++k)
        {
            std::string t;
            if (! (in >> t) || ! fl (t, c.midi[k])) return false;
        }
        if (! cv.empty() && c.start <= cv.back().end()) return false;
        cv.push_back (std::move (c));
    }
    std::string extra;
    if (in >> extra) return false;
    out = std::move (v);
    curvesOut = std::move (cv);
    sr = s;
    return true;
}

/** Version 1 reader (notes only; a version 2 text is accepted and its curves are dropped). */
inline bool parse (const std::string& text, std::vector<GraphNote>& out, double& sr)
{
    std::vector<DrawnCurve> ignored;
    return parse (text, out, ignored, sr);
}

/** Converts host positions from one session rate to another (rounded to the nearest sample). */
inline void rescale (std::vector<GraphNote>& notes, double fromSr, double toSr)
{
    if (fromSr <= 0.0 || toSr <= 0.0 || fromSr == toSr) return;
    const double k = toSr / fromSr;
    for (auto& n : notes)
    {
        n.start = (std::int64_t) std::llround ((double) n.start * k);
        n.end = (std::int64_t) std::llround ((double) n.end * k);
    }
}

/** Curves to another session rate: the start moves with the rate and the points are re-gridded onto the 5 ms grid of the new rate by linear
    interpolation (so the grid stays 5 ms and values stay on the 1-cent grid). The span ends within one new grid step of where it was. */
inline void rescale (std::vector<DrawnCurve>& curves, double fromSr, double toSr)
{
    if (fromSr <= 0.0 || toSr <= 0.0 || fromSr == toSr) return;
    const double k = toSr / fromSr;
    const int step = std::max (1, (int) std::llround (0.005 * toSr));
    for (auto& c : curves)
    {
        if (c.midi.empty()) continue;
        const std::int64_t start = (std::int64_t) std::llround ((double) c.start * k), end = (std::int64_t) std::llround ((double) c.end() * k);
        DrawnCurve r;
        r.start = start;
        r.stepSamples = step;
        const std::int64_t N = (end - start) / step + 1;
        r.midi.resize ((size_t) N);
        const double oldN = (double) (c.midi.size() - 1);
        for (std::int64_t j = 0; j < N; ++j)
        {
            const double pos = c.midi.size() == 1 ? 0.0 : std::min (oldN, ((double) (j * step) / k) / (double) c.stepSamples);
            const size_t i0 = (size_t) pos, i1 = std::min (i0 + 1, c.midi.size() - 1);
            const double w = pos - (double) i0;
            r.midi[(size_t) j] = graph_detail::roundCents ((double) c.midi[i0] + w * ((double) c.midi[i1] - (double) c.midi[i0]));
        }
        c = std::move (r);
    }
}

/** Re-tracking a range (open question 3 d): the notes whose middle lies in [from, to) are replaced by `fresh`; all other notes keep
    every field. Fresh notes are trimmed so nothing overlaps a kept neighbour. The list stays sorted. */
inline void replaceNotesInRange (std::vector<GraphNote>& notes, const std::vector<GraphNote>& fresh, std::int64_t from, std::int64_t to)
{
    std::vector<GraphNote> kept;
    for (const auto& n : notes)
    {
        const std::int64_t mid = n.start + (n.end - n.start) / 2;
        if (! (mid >= from && mid < to)) kept.push_back (n);
    }
    std::vector<GraphNote> merged = kept;
    for (GraphNote g : fresh)
    {
        for (const auto& k : kept)
        {
            if (k.end <= g.start || k.start >= g.end) continue;
            if (k.start <= g.start) g.start = k.end; else g.end = std::min (g.end, k.start);
        }
        if (g.end > g.start) merged.push_back (g);
    }
    std::stable_sort (merged.begin(), merged.end(), [] (const GraphNote& a, const GraphNote& b) { return a.start < b.start; });
    notes = std::move (merged);
}


/** The read-only note list the audio thread looks targets up in (built on the message thread; Task 9 hands it over). */
class GraphSnapshot
{
public:
    static constexpr int kMaxNotes = 4096;
    static constexpr int kMaxCurvePoints = ptfx::kMaxCurvePoints;

    /** Sorts notes by start and keeps the first kMaxNotes. Curves are sorted by start and kept whole, in order, while they fit in kMaxCurvePoints. */
    void set (std::vector<GraphNote> v, std::vector<DrawnCurve> c = {})
    {
        std::stable_sort (v.begin(), v.end(), [] (const GraphNote& a, const GraphNote& b) { return a.start < b.start; });
        if ((int) v.size() > kMaxNotes) v.resize ((size_t) kMaxNotes);
        notes = std::move (v);
        std::stable_sort (c.begin(), c.end(), [] (const DrawnCurve& a, const DrawnCurve& b) { return a.start < b.start; });
        curves.clear();
        points = 0;
        for (auto& k : c)
        {
            if (k.midi.empty() || k.stepSamples <= 0) continue;
            if (points + (int) k.midi.size() > kMaxCurvePoints) break;
            if (! curves.empty() && k.start <= curves.back().end()) continue; // overlapping spans are not allowed: the earlier one stays
            points += (int) k.midi.size();
            curves.push_back (std::move (k));
        }
    }
    int size() const { return (int) notes.size(); }
    int curvePoints() const { return points; }
    int curveCount() const { return (int) curves.size(); }
    /** The note that contains `host`, or nullptr. Binary search. */
    const GraphNote* noteAt (std::int64_t host) const
    {
        auto it = std::upper_bound (notes.begin(), notes.end(), host, [] (std::int64_t h, const GraphNote& n) { return h < n.start; });
        if (it == notes.begin()) return nullptr;
        --it;
        return host < it->end ? &*it : nullptr;
    }
    /** True and the drawn pitch (MIDI, linear between grid points) when `host` lies inside a drawn curve's span. Binary search; no allocation. */
    bool curveAt (std::int64_t host, float& midi) const
    {
        auto it = std::upper_bound (curves.begin(), curves.end(), host, [] (std::int64_t h, const DrawnCurve& c) { return h < c.start; });
        if (it == curves.begin()) return false;
        --it;
        if (host > it->end()) return false;
        const std::int64_t rel = host - it->start;
        const std::int64_t i = rel / it->stepSamples;
        if (i >= (std::int64_t) it->midi.size() - 1) { midi = it->midi.back(); return true; }
        const float w = (float) ((double) (rel - i * it->stepSamples) / (double) it->stepSamples);
        midi = it->midi[(size_t) i] + w * (it->midi[(size_t) i + 1] - it->midi[(size_t) i]);
        return true;
    }
    /** The target (MIDI) at `host`: a drawn curve wins, then the edited note; outside both the sung pitch is returned (the voice passes unchanged). */
    float targetMidiAt (std::int64_t host, float sungMidi) const
    {
        float m;
        if (curveAt (host, m)) return m;
        const GraphNote* n = noteAt (host);
        return n != nullptr ? n->targetMidi : sungMidi;
    }

private:
    std::vector<GraphNote> notes;
    std::vector<DrawnCurve> curves;
    int points = 0;
};

/** Graph editing model (Task 9): the note list plus a 32-step undo / redo stack. JUCE-free; the screen drives it and hands the result to the
    plug-in. A drag is one step (`beginEdit` once, then `setTarget` as often as needed); split, join and snapAll are one step each.
    A new edit after an undo clears the redo list. */
class GraphEditor
{
public:
    static constexpr int kUndoSteps = 32;

    /** Replaces the notes (and drops all curves) without an undo step and forgets the undo / redo history. */
    void load (std::vector<GraphNote> v) { load (std::move (v), {}); }
    /** Replaces notes and curves without an undo step and forgets the undo / redo history. */
    void load (std::vector<GraphNote> v, std::vector<DrawnCurve> c)
    {
        list = std::move (v);
        curveList = std::move (c);
        undoStack.clear();
        redoStack.clear();
    }
    const std::vector<GraphNote>& notes() const { return list; }
    const std::vector<DrawnCurve>& curves() const { return curveList; }

    /** One drawn stroke (a resampled curve) = one undoable step. Refused, with no step, when the curves would pass the cap; the refusal is counted. */
    bool addStroke (DrawnCurve stroke)
    {
        if (stroke.midi.empty()) return false;
        auto next = curveList;
        if (! applyStroke (next, std::move (stroke)))
        {
            ++refused;
            return false;
        }
        beginEdit();
        curveList = std::move (next);
        return true;
    }
    /** Erases the drawn curve between two host samples (inclusive) = one step; false (no step) when nothing was there. */
    bool eraseCurves (std::int64_t from, std::int64_t to)
    {
        auto next = curveList;
        eraseRange (next, std::min (from, to), std::max (from, to));
        if (curvePointCount (next) == curvePointCount (curveList) && next.size() == curveList.size()) return false;
        beginEdit();
        curveList = std::move (next);
        return true;
    }
    int refusedStrokes() const { return refused; }

    /** Starts one undoable edit: remembers the current notes and curves. */
    void beginEdit()
    {
        undoStack.push_back ({ list, curveList });
        if ((int) undoStack.size() > kUndoSteps) undoStack.erase (undoStack.begin());
        redoStack.clear();
    }

    /** The target in MIDI, rounded to 1 cent and kept in 0..127. No undo step of its own (call beginEdit first). */
    void setTarget (int i, float midi)
    {
        if (valid (i)) list[(size_t) i].targetMidi = std::round (std::min (127.0f, std::max (0.0f, midi)) * 100.0f) * 0.01f;
    }
    void setSpeed (int i, float ms) { if (valid (i)) list[(size_t) i].speedMs = std::min (500.0f, std::max (0.0f, ms)); }
    void setKeep (int i, float keep) { if (valid (i)) list[(size_t) i].keepVibrato = std::min (1.0f, std::max (0.0f, keep)); }

    /** Cuts the note that contains `host` (strictly inside it) in two; both halves keep the note's values. One step. */
    bool split (std::int64_t host)
    {
        for (size_t i = 0; i < list.size(); ++i)
            if (host > list[i].start && host < list[i].end)
            {
                beginEdit();
                GraphNote second = list[i];
                list[i].end = host;
                second.start = host;
                list.insert (list.begin() + (std::ptrdiff_t) i + 1, second);
                return true;
            }
        return false;
    }
    /** Joins note i and the next one into one note with note i's values. One step. */
    bool join (int i)
    {
        if (! valid (i) || ! valid (i + 1)) return false;
        beginEdit();
        list[(size_t) i].end = list[(size_t) i + 1].end;
        list.erase (list.begin() + (std::ptrdiff_t) i + 1);
        return true;
    }
    /** Every target goes to the nearest note of the scale (bit 0 = C; ties go up). An empty scale does nothing. One step. */
    void snapAll (unsigned scaleMask)
    {
        scaleMask &= 0xFFFu;
        if (scaleMask == 0) return;
        beginEdit();
        for (auto& n : list)
        {
            const int base = (int) std::floor (n.targetMidi);
            int best = base;
            float bestD = 1.0e9f;
            for (int m = base - 13; m <= base + 14; ++m)
            {
                if ((scaleMask & (1u << (((m % 12) + 12) % 12))) == 0) continue;
                const float d = std::fabs ((float) m - n.targetMidi);
                if (d <= bestD) { bestD = d; best = m; }
            }
            n.targetMidi = (float) best;
        }
    }

    bool undo()
    {
        if (undoStack.empty()) return false;
        redoStack.push_back ({ std::move (list), std::move (curveList) });
        list = std::move (undoStack.back().notes);
        curveList = std::move (undoStack.back().curves);
        undoStack.pop_back();
        return true;
    }
    bool redo()
    {
        if (redoStack.empty()) return false;
        undoStack.push_back ({ std::move (list), std::move (curveList) });
        list = std::move (redoStack.back().notes);
        curveList = std::move (redoStack.back().curves);
        redoStack.pop_back();
        return true;
    }
    bool canUndo() const { return ! undoStack.empty(); }
    bool canRedo() const { return ! redoStack.empty(); }

private:
    bool valid (int i) const { return i >= 0 && i < (int) list.size(); }
    struct State { std::vector<GraphNote> notes; std::vector<DrawnCurve> curves; };
    std::vector<GraphNote> list;
    std::vector<DrawnCurve> curveList;
    std::vector<State> undoStack, redoStack;
    int refused = 0;
};

/** Hand-over of the note list to the audio thread. The message thread builds a GraphSnapshot and `publish`es it (atomic pointer swap);
    the audio thread brackets each block with `begin()` (gets the current pointer and records the generation it has seen) and `end()`.
    A replaced snapshot is kept in a retire list and deleted on the message thread (next `publish`) once the audio thread has either
    begun a block after the swap or is between blocks. The audio thread never allocates, frees, locks or waits. */
class SnapshotHandover
{
public:
    ~SnapshotHandover()
    {
        delete current.load();
        for (auto& r : retired) delete r.first;
    }
    /** Message thread. Sorts, caps at kMaxNotes, swaps, then frees whatever the audio thread can no longer be holding. */
    void publish (std::vector<GraphNote> notes, std::vector<DrawnCurve> curves = {})
    {
        auto* fresh = new GraphSnapshot;
        fresh->set (std::move (notes), std::move (curves));
        std::lock_guard<std::mutex> lock (retireLock);
        const GraphSnapshot* old = current.exchange (fresh);
        const std::uint64_t gen = published.fetch_add (1) + 1;
        if (old != nullptr) retired.push_back ({ old, gen });
        for (size_t i = 0; i < retired.size();)
        {
            if (! inBlock.load() || seen.load() >= retired[i].second)
            {
                delete retired[i].first;
                retired.erase (retired.begin() + (std::ptrdiff_t) i);
            }
            else ++i;
        }
    }
    /** Audio thread, start of a block. */
    const GraphSnapshot* begin()
    {
        inBlock.store (true);
        seen.store (published.load());
        return current.load();
    }
    /** Audio thread, end of a block. */
    void end() { inBlock.store (false); }
    /** Snapshots replaced but not yet freed (message thread; for tests). */
    int retiredCount()
    {
        std::lock_guard<std::mutex> lock (retireLock);
        return (int) retired.size();
    }

private:
    std::atomic<const GraphSnapshot*> current { nullptr };
    std::atomic<std::uint64_t> published { 0 }, seen { 0 };
    std::atomic<bool> inBlock { false };
    std::mutex retireLock; // message-thread publishers only; the audio thread never touches it
    std::vector<std::pair<const GraphSnapshot*, std::uint64_t>> retired;
};
} // namespace ptfx

