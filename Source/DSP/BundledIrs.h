// ProTunez FX Toys — the 8 bundled Space IRs (v0.6 Task 20, Ruling 16): a table of how each is made, and the renderer.
// Five come from our own Plate engine (mod 0, Mix 100, Preamp Clean, Duck 0, one unit impulse in), three from our own FdnRoom.
// No recorded or third-party impulse response is used anywhere. Pure C++ (no JUCE); tools/RenderIRs writes the results as FLAC.
#pragma once
#include "FdnRoom.h"
#include "Plate.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace ptfx
{
constexpr int kBundledIrCount = 8;
constexpr double kBundledIrRate = 48000.0;
/** Peak of every bundled file. The loudness is matched again at load time (IrTools::normaliseEnergy). */
constexpr double kBundledIrPeakDb = -1.0;

struct BundledIrDef
{
    const char* file;        // file name in Contents/Resources/IRs (numbered in `space_ir` order)
    const char* name;        // the `space_ir` choice name
    bool plate;              // true: our Plate engine, false: our FdnRoom
    int plateModel;          // Plate::model index
    float plateDecaySec;     // Plate Decay setting
    FdnRoom::Settings fdn;
    double rt60;             // the decay time the IR is named for (RT60 by Schroeder -5..-35 dB, tests check 15 %)
};

inline const BundledIrDef& bundledIrDef (int index)
{
    static const BundledIrDef t[kBundledIrCount] = {
        { "01-steel-plate.flac",      "Steel Plate",      true,  0, 2.0f, {}, 2.0 },
        { "02-gold-foil-plate.flac",  "Gold Foil Plate",  true,  1, 1.2f, {}, 1.2 },
        { "03-studio-plate-a.flac",   "Studio Plate A",   true,  2, 2.5f, {}, 2.5 },
        { "04-studio-plate-b.flac",   "Studio Plate B",   true,  3, 3.5f, {}, 3.5 },
        { "05-studio-plate-c.flac",   "Studio Plate C",   true,  4, 4.5f, {}, 4.5 },
        { "06-room.flac",             "Room",             false, 0, 0.0f, { 0.92, 0.5, 6.0, 22.0, 6.2, 4.6, 3.1, 0.30, 0.40, 0.40, 0.65, 0.60, 0.35, 0.18, 0.80, 60.0, 1.0, 1.0, 101 }, 0.8 },
        { "07-hall.flac",             "Hall",             false, 0, 0.0f, { 3.98, 0.40, 25.0, 75.0, 38.0, 24.0, 14.0, 0.30, 0.40, 0.30, 0.60, 0.65, 0.30, 0.18, 0.85, 100.0, 1.0, 1.0, 202 }, 3.5 },
        { "08-cathedral.flac",        "Cathedral",        false, 0, 0.0f, { 7.98, 0.35, 35.0, 110.0, 62.0, 28.0, 30.0, 0.25, 0.50, 0.20, 0.55, 0.60, 0.25, 0.18, 0.90, 140.0, 1.0, 1.0, 303 }, 7.0 },
    };
    return t[std::max (0, std::min (kBundledIrCount - 1, index))];
}

/** Length of a bundled IR in seconds: min (1.25 RT60 + 0.2 s, 8 s). */
inline double bundledIrSeconds (int index) { return std::min (1.25 * bundledIrDef (index).rt60 + 0.2, 8.0); }

/** Renders bundled IR `index` at `sr` (48 kHz for the files): both channels, peak-normalised to -1 dBFS, the last 10 % faded to exactly 0. */
inline void renderBundledIr (int index, double sr, std::vector<float>& l, std::vector<float>& r)
{
    const auto& d = bundledIrDef (index);
    const size_t n = (size_t) std::llround (bundledIrSeconds (index) * sr);
    if (d.plate)
    {
        Plate::Params p;
        p.model = d.plateModel; p.preamp = Plate::clean; p.decaySec = d.plateDecaySec; p.preDelayMs = 0.0f; p.modDepth = 0.0f;
        p.lowHz = 20.0f; p.highHz = 20000.0f; p.width = 1.0f; p.balance = 0.0f; p.mix = 1.0f; p.inDb = 0.0f; p.outDb = 0.0f;
        p.duck = 0.0f; p.freeze = false; p.eq1G = 0.0f; p.eq2G = 0.0f;
        Plate pl;
        pl.setParams (p);
        pl.prepare (sr, 512);
        l.assign (n, 0.0f);
        r.assign (n, 0.0f);
        l[0] = r[0] = 1.0f;                      // one unit impulse in
        for (size_t i = 0; i < n; i += 512) pl.process (l.data() + i, r.data() + i, (int) std::min<size_t> (512, n - i));
        const size_t fade = std::max<size_t> (1, n / 10);
        for (size_t i = n - fade; i < n; ++i)
        {
            const double w = 0.5 * (1.0 + std::cos (3.14159265358979323846 * (double) (i + fade - n + 1) / (double) fade));
            l[i] = (float) (l[i] * w);
            r[i] = (float) (r[i] * w);
        }
    }
    else FdnRoom::render (d.fdn, sr, n, l, r);
    float pk = 0.0f;
    for (size_t i = 0; i < n; ++i) pk = std::max ({ pk, std::fabs (l[i]), std::fabs (r[i]) });
    if (pk > 0.0f)
    {
        const float g = (float) (std::pow (10.0, kBundledIrPeakDb / 20.0) / (double) pk);
        for (size_t i = 0; i < n; ++i) { l[i] *= g; r[i] *= g; }
    }
}

/** The text of PROVENANCE.txt. */
inline std::string bundledIrProvenance (const std::string& version)
{
    char b[1024];
    std::string t;
    t += "ProTunez FX Toys: bundled Space impulse responses\n";
    t += "Version: " + version + "\n";
    t += "These 8 files were rendered by ProTunez FX Toys' own Plate and FdnRoom engines (tools/RenderIRs), under the same licence as the plug-in.\n";
    t += "There are no third-party recordings: no recorded, downloaded or third-party impulse response is used or included.\n";
    t += "Format: 48 kHz, stereo, 24-bit FLAC, peak " + std::string (kBundledIrPeakDb < 0 ? "-1" : "0") + " dBFS (loudness is matched again when an IR is loaded).\n\n";
    for (int i = 0; i < kBundledIrCount; ++i)
    {
        const auto& d = bundledIrDef (i);
        t += std::string (d.file) + "\n";
        t += std::string ("  Name: ") + d.name + "\n";
        t += "  Version: " + version + "\n";
        if (d.plate)
        {
            std::snprintf (b, sizeof b, "  Engine: Plate (model %d, %s)\n  Settings: Decay %.2f s, Mod 0, Mix 100, Preamp Clean, Pre-delay 0, Low 20 Hz, High 20 kHz, Width 1, Duck 0, EQ flat; one unit impulse in on both inputs\n  Seed: none (no random source; modulation is off)\n",
                           d.plateModel, Plate::model (d.plateModel).name, (double) d.plateDecaySec);
        }
        else
        {
            const auto& f = d.fdn;
            std::snprintf (b, sizeof b, "  Engine: FdnRoom (16-line Jot FDN, Householder matrix, image-source early reflections)\n  Settings: RT60 at DC %.2f s, RT60 at Nyquist x%.2f, delays %.0f-%.0f ms, room %.1f x %.1f x %.1f m, wall reflection %.2f, early reflections to %.0f ms\n  Seed: %u\n",
                           f.rtLow, f.hfRatio, f.delayLoMs, f.delayHiMs, f.roomX, f.roomY, f.roomZ, f.wallBeta, f.erMs, (unsigned) f.seed);
        }
        t += b;
        std::snprintf (b, sizeof b, "  Named RT60: %.2f s, length %.3f s\n\n", d.rt60, bundledIrSeconds (i));
        t += b;
    }
    return t;
}
}
