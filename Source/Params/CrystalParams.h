// Crystal Echo parameters (ids prefixed crystal_). Appended after the Freeze parameters in the layout, so no host index moves.
#pragma once
#include "../DSP/Grains.h"
#include "ParamHelpers.h"
#include <cmath>

namespace ptfx::params
{
/** Note values Sync can pick, in beats (1 beat = a quarter note): 1/32, 1/16T, 1/16, 1/8T, 1/16., 1/8, 1/4T, 1/8., 1/4, 1/2T, 1/4., 1/2, 1/2., 1 bar. */
inline constexpr int kCrystalNotes = 14;
inline double crystalNoteBeats (int i)
{
    static const double b[kCrystalNotes] = { 0.125, 1.0 / 6.0, 0.25, 1.0 / 3.0, 0.375, 0.5, 2.0 / 3.0, 0.75, 1.0, 4.0 / 3.0, 1.5, 2.0, 3.0, 4.0 };
    return b[std::clamp (i, 0, kCrystalNotes - 1)];
}
inline const char* crystalNoteName (int i)
{
    static const char* n[kCrystalNotes] = { "1/32", "1/16T", "1/16", "1/8T", "1/16.", "1/8", "1/4T", "1/8.", "1/4", "1/2T", "1/4.", "1/2", "1/2.", "1 bar" };
    return n[std::clamp (i, 0, kCrystalNotes - 1)];
}

/** Sync: the note value nearest to the knob's time (distance measured on a log scale) whose length at `bpm` lies inside [lo, hi] ms.
    With allowZero a time below half the shortest note is 0 (no delay). Returns the index in *noteOut (-1 = zero or nothing fits). */
inline float crystalSyncMs (float knobMs, double bpm, float lo, float hi, bool allowZero, int* noteOut = nullptr)
{
    if (noteOut != nullptr) *noteOut = -1;
    const double beatMs = 60000.0 / std::max (20.0, bpm);
    if (allowZero && (double) knobMs < 0.5 * crystalNoteBeats (0) * beatMs) return 0.0f;
    int best = -1;
    double bd = 1.0e30;
    const double k = std::max (1.0e-3, (double) knobMs);
    for (int i = 0; i < kCrystalNotes; ++i)
    {
        const double ms = crystalNoteBeats (i) * beatMs;
        if (ms < (double) lo - 1.0e-6 || ms > (double) hi + 1.0e-6) continue;
        const double d = std::fabs (std::log (ms / k));
        if (d < bd) { bd = d; best = i; }
    }
    if (best < 0) return std::clamp (knobMs, lo, hi);
    if (noteOut != nullptr) *noteOut = best;
    return (float) (crystalNoteBeats (best) * beatMs);
}

inline void addCrystalParams (Layout& L)
{
    addFloat (L, "crystal_pitch", "Crystal Pitch", range (-2400.0f, 2400.0f, 0.0f, 1.0f), 1200.0f, "c");
    addFloat (L, "crystal_splice", "Crystal Splice", range (10.0f, 1000.0f, 180.0f, 1.0f), 180.0f, "ms");
    addFloat (L, "crystal_delay", "Crystal Delay", range (0.0f, 2000.0f, 300.0f, 1.0f), 0.0f, "ms");
    addPercent (L, "crystal_recycle", "Crystal Recycle", 30.0f);
    addPercent (L, "crystal_mix", "Crystal Mix", 40.0f);
    addFloat (L, "crystal_thresh", "Crystal Threshold", range (-60.0f, 0.0f, 0.0f, 0.1f), -60.0f, "dB");
    addFloat (L, "crystal_gateduck", "Crystal Gate/Duck", range (-100.0f, 100.0f, 0.0f, 1.0f), 0.0f);
    addChoice (L, "crystal_dir", "Crystal Direction", { "Forward", "Reverse", "Random" }, 1);
    addBool (L, "crystal_sync", "Crystal Sync", false);
    addFloat (L, "crystal_density", "Crystal Density", range (1.0f, 8.0f, 0.0f, 0.1f), 2.0f);
    addFloat (L, "crystal_spray", "Crystal Spray", range (0.0f, 500.0f, 100.0f, 1.0f), 0.0f, "ms");
    addFloat (L, "crystal_pspray", "Crystal Pitch Spray", range (0.0f, 1200.0f, 300.0f, 1.0f), 0.0f, "c");
    addBool (L, "crystal_quant", "Crystal Quantize", false);
    addChoice (L, "crystal_key", "Crystal Key", { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }, 0);
    addChoice (L, "crystal_scale", "Crystal Scale", { "Major", "Minor", "Pentatonic", "Minor Pentatonic", "Whole tone", "Octaves & 5ths" }, 0);
    addChoice (L, "crystal_window", "Crystal Window", { "Smooth", "Square", "Pluck" }, 0);
    addPercent (L, "crystal_spread", "Crystal Spread", 50.0f);
    addBool (L, "crystal_hold", "Crystal Hold", false);
    addChoice (L, "crystal_fbmode", "Crystal Recycle Mode", { "Stack", "Clean" }, 0);
    addFloat (L, "crystal_pitch_lr", "Crystal Pitch L/R Offset", range (-100.0f, 100.0f, 0.0f, 1.0f), 0.0f, "c");
    addFloat (L, "crystal_splice_lr", "Crystal Splice L/R Offset", range (-50.0f, 50.0f, 0.0f, 0.1f), 0.0f, "%");
    addFloat (L, "crystal_delay_lr", "Crystal Delay L/R Offset", range (-50.0f, 50.0f, 0.0f, 0.1f), 0.0f, "ms");
    addFloat (L, "crystal_att", "Crystal Gate Attack", range (0.5f, 200.0f, 5.0f, 0.1f), 5.0f, "ms");
    addFloat (L, "crystal_rel", "Crystal Gate Release", range (5.0f, 2000.0f, 150.0f, 1.0f), 150.0f, "ms");
    addFloat (L, "crystal_lowcut", "Crystal Low Cut", range (20.0f, 2000.0f, 100.0f, 1.0f), 20.0f, "Hz");
    addFloat (L, "crystal_highcut", "Crystal High Cut", range (1000.0f, 20000.0f, 6000.0f, 1.0f), 20000.0f, "Hz");
    addFloat (L, "crystal_in", "Crystal Input", range (-24.0f, 24.0f, 0.0f, 0.1f), 0.0f, "dB");
    addFloat (L, "crystal_out", "Crystal Output", range (-24.0f, 24.0f, 0.0f, 0.1f), 0.0f, "dB");
}

/** The engine's parameters from the knobs; with Sync on, Splice and Delay become note values at `bpm`. */
inline CrystalEcho::Params readCrystal (const APVTS& s, double bpm)
{
    CrystalEcho::Params p;
    p.pitchCents = get (s, "crystal_pitch");
    p.spliceMs = get (s, "crystal_splice");
    p.delayMs = get (s, "crystal_delay");
    if (getb (s, "crystal_sync"))
    {
        p.spliceMs = crystalSyncMs (p.spliceMs, bpm, 10.0f, 1000.0f, false);
        p.delayMs = crystalSyncMs (p.delayMs, bpm, 0.0f, 2000.0f, true);
    }
    p.recycle = get (s, "crystal_recycle") * 0.01f;
    p.mix = get (s, "crystal_mix") * 0.01f;
    p.thresholdDb = get (s, "crystal_thresh");
    p.gateDuck = get (s, "crystal_gateduck") * 0.01f;
    p.direction = std::clamp (geti (s, "crystal_dir"), 0, 2);
    p.density = get (s, "crystal_density");
    p.sprayMs = get (s, "crystal_spray");
    p.pitchSprayCents = get (s, "crystal_pspray");
    p.quantize = getb (s, "crystal_quant");
    p.key = std::clamp (geti (s, "crystal_key"), 0, 11);
    p.scale = std::clamp (geti (s, "crystal_scale"), 0, (int) CrystalEcho::numScales - 1);
    p.window = std::clamp (geti (s, "crystal_window"), 0, 2);
    p.spread = get (s, "crystal_spread") * 0.01f;
    p.hold = getb (s, "crystal_hold");
    p.recycleMode = std::clamp (geti (s, "crystal_fbmode"), 0, 1);
    p.pitchLRCents = get (s, "crystal_pitch_lr");
    p.spliceLR = get (s, "crystal_splice_lr") * 0.01f;
    p.delayLRMs = get (s, "crystal_delay_lr");
    p.attackMs = get (s, "crystal_att");
    p.releaseMs = get (s, "crystal_rel");
    p.lowCutHz = get (s, "crystal_lowcut");
    p.highCutHz = get (s, "crystal_highcut");
    p.inDb = get (s, "crystal_in");
    p.outDb = get (s, "crystal_out");
    return p;
}
} // namespace ptfx::params
