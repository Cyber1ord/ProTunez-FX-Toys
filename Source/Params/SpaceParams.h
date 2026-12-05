// Space parameters (ids prefixed space_). Appended after the Crystal Echo parameters in the layout, so no host index moves.
// The IR itself is not a parameter: a user file's path lives in the session property "spaceIrPath" (and in user presets as their extra text).
#pragma once
#include "../DSP/BundledIrs.h"
#include "../DSP/IrTools.h"
#include "../DSP/Space.h"
#include "ParamHelpers.h"

namespace ptfx::params
{
/** The bundled IR names, in `space_ir` order (the same table as the renderer's). */
inline juce::StringArray spaceIrNames()
{
    juce::StringArray n;
    for (int i = 0; i < kBundledIrCount; ++i) n.add (bundledIrDef (i).name);
    return n;
}

inline void addSpaceParams (Layout& L)
{
    addChoice (L, "space_source", "Space Source", { "Bundled", "User file" }, 0);
    addChoice (L, "space_ir", "Space Bundled IR", spaceIrNames(), 0);
    addFloat (L, "space_pre", "Space Pre-Delay", range (0.0f, 250.0f, 40.0f, 0.1f), 0.0f, "ms");
    addFloat (L, "space_size", "Space Size", range (50.0f, 150.0f, 0.0f, 1.0f), 100.0f, "%");
    addFloat (L, "space_decay", "Space Decay", range (25.0f, 200.0f, 80.0f, 1.0f), 100.0f, "%");
    addFloat (L, "space_start", "Space Start", range (0.0f, 500.0f, 100.0f, 1.0f), 0.0f, "ms");
    addBool (L, "space_reverse", "Space Reverse", false);
    addFloat (L, "space_damp_lo", "Space Low Damp", range (50.0f, 200.0f, 0.0f, 1.0f), 100.0f, "%");
    addFloat (L, "space_damp_hi", "Space High Damp", range (25.0f, 200.0f, 80.0f, 1.0f), 100.0f, "%");
    addFloat (L, "space_low", "Space Low Cut", range (20.0f, 1000.0f, 150.0f, 1.0f), 20.0f, "Hz");
    addFloat (L, "space_high", "Space High Cut", range (1000.0f, 20000.0f, 6000.0f, 1.0f), 20000.0f, "Hz");
    addFloat (L, "space_width", "Space Width", range (0.0f, 200.0f, 0.0f, 0.1f), 100.0f, "%");
    addBool (L, "space_freeze", "Space Freeze", false);
    addPercent (L, "space_duck", "Space Duck", 0.0f);
    addFloat (L, "space_in", "Space Input", range (-24.0f, 24.0f, 0.0f, 0.1f), 0.0f, "dB");
    addFloat (L, "space_out", "Space Output", range (-24.0f, 24.0f, 0.0f, 0.1f), 0.0f, "dB");
    addPercent (L, "space_mix", "Space Mix", 35.0f);
}

/** The engine's own controls (the ones that need no new kernel). */
inline Space::Params readSpace (const APVTS& s)
{
    Space::Params p;
    p.preDelayMs = get (s, "space_pre");
    p.width = get (s, "space_width") * 0.01f;
    p.lowCutHz = get (s, "space_low");
    p.highCutHz = get (s, "space_high");
    p.duck = get (s, "space_duck") * 0.01f;
    p.inDb = get (s, "space_in");
    p.outDb = get (s, "space_out");
    p.mix = get (s, "space_mix") * 0.01f;
    p.freeze = getb (s, "space_freeze");
    return p;
}

/** The knobs that reshape the IR (they need a new kernel): Start, Reverse, Size, Decay and the two Damp ratios. */
inline irtools::Shape readSpaceShape (const APVTS& s)
{
    irtools::Shape sh;
    sh.startMs = get (s, "space_start");
    sh.reverse = getb (s, "space_reverse");
    sh.size = (double) get (s, "space_size") * 0.01;
    sh.decay = (double) get (s, "space_decay") * 0.01;
    sh.dampLo = (double) get (s, "space_damp_lo") * 0.01;
    sh.dampHi = (double) get (s, "space_damp_hi") * 0.01;
    return sh;
}

inline bool readSpaceUser (const APVTS& s) { return geti (s, "space_source") == 1; }
inline int readSpaceBundledIndex (const APVTS& s) { return std::clamp (geti (s, "space_ir"), 0, kBundledIrCount - 1); }
} // namespace ptfx::params
