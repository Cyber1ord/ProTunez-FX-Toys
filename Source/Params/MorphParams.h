// Voice Morph parameters (ids prefixed morph_).
#pragma once
#include "../DSP/Morph.h"
#include "ParamHelpers.h"

namespace ptfx::params
{
inline void addMorphParams (Layout& L)
{
    addFloat (L, "morph_pitch", "Morph Pitch", range (-12.0f, 12.0f, 0.0f, 0.1f), 0.0f, "st");
    addFloat (L, "morph_formant", "Morph Formant", range (-12.0f, 12.0f, 0.0f, 0.1f), 0.0f, "st");
    addBool (L, "morph_link", "Morph Link", false);
    addChoice (L, "morph_mode", "Morph Mode", { "Transpose", "Quantize", "Robot" }, 0);
    addChoice (L, "morph_key", "Morph Key", { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }, 0);
    juce::StringArray scales;
    for (int i = 0; i < Morph::kNumScales; ++i) scales.add (Morph::scaleName (i));
    addChoice (L, "morph_scale", "Morph Scale", scales, 0);
    addPercent (L, "morph_drive", "Morph Drive", 0.0f);
    addPercent (L, "morph_mix", "Morph Mix", 100.0f);
    addBool (L, "morph_midi", "Morph MIDI Control", false);
}

inline Morph::Params readMorph (const APVTS& s)
{
    Morph::Params m;
    m.pitch = get (s, "morph_pitch");
    m.formant = get (s, "morph_formant");
    m.link = getb (s, "morph_link");
    m.mode = (Morph::Mode) std::clamp (geti (s, "morph_mode"), 0, 2);
    m.key = std::clamp (geti (s, "morph_key"), 0, 11);
    m.scale = (Morph::Scale) std::clamp (geti (s, "morph_scale"), 0, Morph::kNumScales - 1);
    m.drive = get (s, "morph_drive") * 0.01f;
    m.mix = get (s, "morph_mix") * 0.01f;
    m.midi = getb (s, "morph_midi");
    return m;
}
} // namespace ptfx::params
