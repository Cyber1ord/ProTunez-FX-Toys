// Tune Graph mode, part 1 (v0.6 Task 8): pitch capture against host time and splitting of the capture into notes. JUCE-free.
//
// Methods (all published, nothing taken from a product):
//  * PitchLog: a single-producer / single-consumer ring of fixed capacity. The audio thread only writes (wait-free, no allocation); the
//    message thread drains. When the consumer falls behind the oldest entries are overwritten and counted (v0.6 Ruling 10).
//  * Note segmentation: median-of-5 smoothing of the pitch track in MIDI units (a standard glitch filter), onset / offset from the
//    tracker's voicing, and a split when the smoothed pitch leaves the running note median by more than 0.6 semitone for 40 ms
//    (a hysteresis note-change detector, the same idea as the correction's note choice). The split is placed where the track
//    crosses halfway between the old and the new note. Notes shorter than 60 ms are merged into the touching neighbour closest in pitch.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace ptfx
{
/** One pitch-tracker result: the host sample of the analysis window's centre, the pitch (0 = unvoiced) and the confidence. */
struct PitchPoint { std::int64_t host; float hz; float conf; };

/** A note block on the host timeline. start / end are host samples (end exclusive); target starts equal to detected. */
struct GraphNote { std::int64_t start, end; float detectedMidi, targetMidi; float speedMs = 25, keepVibrato = 1.0f; };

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

/** Text form (message thread): "PTG1 <sample rate, double bits> <count>" then one line per note:
    start end detected target speed keep (integers in decimal, floats as the hex of their IEEE bits). Exact round trip. */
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

/** Reads what `serialise` wrote. Returns false (and leaves `out` empty) for anything malformed, truncated or over 4096 notes. */
inline bool parse (const std::string& text, std::vector<GraphNote>& out, double& sr)
{
    out.clear();
    std::istringstream in (text);
    std::string magic, srHex;
    size_t count = 0;
    if (! (in >> magic >> srHex >> count) || magic != "PTG1" || srHex.size() != 16 || count > 4096) return false;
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
    std::string extra;
    if (in >> extra) return false;
    out = std::move (v);
    sr = s;
    return true;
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

    /** Sorts by start and keeps the first kMaxNotes. */
    void set (std::vector<GraphNote> v)
    {
        std::stable_sort (v.begin(), v.end(), [] (const GraphNote& a, const GraphNote& b) { return a.start < b.start; });
        if ((int) v.size() > kMaxNotes) v.resize ((size_t) kMaxNotes);
        notes = std::move (v);
    }
    int size() const { return (int) notes.size(); }
    /** The note that contains `host`, or nullptr. Binary search. */
    const GraphNote* noteAt (std::int64_t host) const
    {
        auto it = std::upper_bound (notes.begin(), notes.end(), host, [] (std::int64_t h, const GraphNote& n) { return h < n.start; });
        if (it == notes.begin()) return nullptr;
        --it;
        return host < it->end ? &*it : nullptr;
    }
    /** The edited target (MIDI) at `host`; outside every note the sung pitch is returned (the voice passes unchanged). */
    float targetMidiAt (std::int64_t host, float sungMidi) const
    {
        const GraphNote* n = noteAt (host);
        return n != nullptr ? n->targetMidi : sungMidi;
    }

private:
    std::vector<GraphNote> notes;
};
} // namespace ptfx
