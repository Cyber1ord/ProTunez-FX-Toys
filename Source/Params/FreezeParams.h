// Freeze parameters (ids prefixed freeze_). Appended after the Echo engine parameters in the layout.
#pragma once
#include "../DSP/Freeze.h"
#include "ParamHelpers.h"

namespace ptfx::params
{
inline void addFreezeParams (Layout& L)
{
    addBool (L, "freeze_on", "Freeze Hold", false);
    addFloat (L, "freeze_capture", "Freeze Capture", range (50.0f, 2000.0f, 400.0f, 1.0f), 250.0f, "ms");
    addPercent (L, "freeze_drift", "Freeze Drift", 20.0f);
    addFloat (L, "freeze_tone", "Freeze Tone", range (-6.0f, 6.0f, 0.0f, 0.1f), 0.0f, "dB/oct");
    addFloat (L, "freeze_attack", "Freeze Attack", range (5.0f, 2000.0f, 150.0f, 1.0f), 80.0f, "ms");
    addFloat (L, "freeze_release", "Freeze Release", range (5.0f, 5000.0f, 500.0f, 1.0f), 400.0f, "ms");
    addFloat (L, "freeze_level", "Freeze Level", range (-24.0f, 12.0f, 0.0f, 0.1f), 0.0f, "dB");
    addPercent (L, "freeze_live", "Freeze Live", 100.0f);
    addBool (L, "freeze_st_on", "Stutter On", false);
    addChoice (L, "freeze_st_note", "Stutter Note", { "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/64" }, 3);
    addChoice (L, "freeze_st_trig", "Stutter Trigger", { "Hold", "Every bar", "Every 2 bars", "Every 4 bars", "MIDI" }, 0);
    L.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { "freeze_st_repeats", 1 }, "Stutter Repeats", 1, 32, 8));
    addFloat (L, "freeze_st_gate", "Stutter Gate", range (10.0f, 100.0f, 0.0f, 1.0f), 90.0f, "%");
    addFloat (L, "freeze_st_pitch", "Stutter Pitch Glide", range (-24.0f, 24.0f, 0.0f, 0.1f), 0.0f, "st");
    addFloat (L, "freeze_st_decay", "Stutter Decay", range (0.0f, 12.0f, 0.0f, 0.1f), 0.0f, "dB");
    addBool (L, "freeze_st_reverse", "Stutter Reverse", false);
    addPercent (L, "freeze_mix", "Freeze Mix", 100.0f);
}

inline Freeze::Params readFreeze (const APVTS& s)
{
    Freeze::Params f;
    f.hold = getb (s, "freeze_on");
    f.captureMs = get (s, "freeze_capture");
    f.drift = get (s, "freeze_drift") * 0.01f;
    f.toneDbPerOct = get (s, "freeze_tone");
    f.attackMs = get (s, "freeze_attack");
    f.releaseMs = get (s, "freeze_release");
    f.levelDb = get (s, "freeze_level");
    f.live = get (s, "freeze_live") * 0.01f;
    f.mix = get (s, "freeze_mix") * 0.01f;
    auto& t = f.stutter;
    t.on = getb (s, "freeze_st_on");
    t.note = std::clamp (geti (s, "freeze_st_note"), 0, Stutter::kNumNotes - 1);
    t.trig = (Stutter::Trigger) std::clamp (geti (s, "freeze_st_trig"), 0, 4);
    t.repeats = std::clamp (geti (s, "freeze_st_repeats"), 1, 32);
    t.gate = get (s, "freeze_st_gate") * 0.01f;
    t.glideSt = get (s, "freeze_st_pitch");
    t.decayDb = get (s, "freeze_st_decay");
    t.reverse = getb (s, "freeze_st_reverse");
    return f;
}
} // namespace ptfx::params
