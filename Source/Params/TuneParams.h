// Tune parameters (ids prefixed tune_). Appended after Voice Morph in the layout.
#pragma once
#include "../DSP/Tune.h"
#include "ParamHelpers.h"
#include <string>

namespace ptfx::params
{
inline void addTuneParams (Layout& L)
{
    const juce::StringArray notes { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    addBool (L, "tune_correct", "Tune Correct", true);
    addChoice (L, "tune_mode", "Tune Mode", { "Auto", "Graph" }, 0);
    addChoice (L, "tune_key", "Tune Key", notes, 0);
    addChoice (L, "tune_scale", "Tune Scale", { "Chromatic", "Major", "Minor", "Harmonic Minor", "Pentatonic", "Minor Pentatonic", "Blues", "Whole tone", "Custom" }, 0);
    for (int i = 0; i < 12; ++i)
        addBool (L, "tune_n" + juce::String (i), "Tune Note " + notes[i], true);
    addFloat (L, "tune_speed", "Tune Speed", range (0.0f, 400.0f, 50.0f, 1.0f), 25.0f, "ms");
    addPercent (L, "tune_natural", "Tune Natural", 50.0f);
    addFloat (L, "tune_tol", "Tune Tolerance", range (0.0f, 50.0f, 0.0f, 1.0f), 0.0f, "cents");
    addFloat (L, "tune_throat", "Tune Throat", range (70.0f, 140.0f, 100.0f, 0.5f), 100.0f, "%");
    addBool (L, "tune_midi", "Tune MIDI Target", false);
    addFloat (L, "tune_lead", "Tune Lead Level", range (-60.0f, 6.0f, -12.0f, 0.1f), 0.0f, "dB");
    addChoice (L, "tune_hsource", "Tune Harmony Source", { "Scale", "Chord", "Notes", "Fixed" }, 0);
    const int defInt[4] = { 2, 4, -3, 0 };
    const float defPan[4] = { -40.0f, 40.0f, -70.0f, 70.0f }, defThroat[4] = { 100.0f, 95.0f, 108.0f, 103.0f };
    for (int k = 0; k < 4; ++k)
        addBool (L, "tune_h" + juce::String (k + 1) + "_on", "Tune Voice " + juce::String (k + 1) + " On", false);
    for (int k = 0; k < 4; ++k)
        L.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { "tune_h" + juce::String (k + 1) + "_int", 1 },
                                                          "Tune Voice " + juce::String (k + 1) + " Interval", -24, 24, defInt[k]));
    for (int k = 0; k < 4; ++k)
        addFloat (L, "tune_h" + juce::String (k + 1) + "_level", "Tune Voice " + juce::String (k + 1) + " Level", range (-60.0f, 6.0f, -12.0f, 0.1f), -6.0f, "dB");
    for (int k = 0; k < 4; ++k)
        addFloat (L, "tune_h" + juce::String (k + 1) + "_pan", "Tune Voice " + juce::String (k + 1) + " Pan", range (-100.0f, 100.0f, 0.0f, 1.0f), defPan[k]);
    for (int k = 0; k < 4; ++k)
        addFloat (L, "tune_h" + juce::String (k + 1) + "_throat", "Tune Voice " + juce::String (k + 1) + " Throat", range (80.0f, 125.0f, 100.0f, 0.5f), defThroat[k], "%");
    addPercent (L, "tune_hvary", "Tune Variation", 40.0f);
    addChoice (L, "tune_croot", "Tune Chord Root", notes, 0);
    addChoice (L, "tune_cqual", "Tune Chord Quality", { "Major", "Minor", "7", "Maj7", "m7", "sus2", "sus4", "dim", "aug" }, 0);
    addPercent (L, "tune_mix", "Tune Mix", 100.0f);
}

inline Tune::Params readTune (const APVTS& s)
{
    Tune::Params t;
    t.correct = getb (s, "tune_correct");
    t.mode = std::clamp (geti (s, "tune_mode"), 0, 1);
    t.key = std::clamp (geti (s, "tune_key"), 0, 11);
    t.scale = (Tune::Scale) std::clamp (geti (s, "tune_scale"), 0, Tune::kNumScales - 1);
    unsigned mask = 0;
    for (int i = 0; i < 12; ++i)
        if (getb (s, ("tune_n" + std::to_string (i)).c_str())) mask |= 1u << i;
    t.customMask = (std::uint16_t) mask;
    t.speedMs = get (s, "tune_speed");
    t.natural = get (s, "tune_natural") * 0.01f;
    t.tolCents = get (s, "tune_tol");
    t.throat = get (s, "tune_throat") * 0.01f;
    t.midiTarget = getb (s, "tune_midi");
    auto db = [] (float v) { return v <= -59.9f ? -120.0f : v; }; // -60 = off
    t.leadDb = db (get (s, "tune_lead"));
    t.hSource = std::clamp (geti (s, "tune_hsource"), 0, 3);
    for (int k = 0; k < 4; ++k)
    {
        const std::string n = "tune_h" + std::to_string (k + 1) + "_";
        t.h[k].on = getb (s, (n + "on").c_str());
        t.h[k].interval = std::clamp (geti (s, (n + "int").c_str()), -24, 24);
        t.h[k].levelDb = db (get (s, (n + "level").c_str()));
        t.h[k].pan = get (s, (n + "pan").c_str()) * 0.01f;
        t.h[k].throat = get (s, (n + "throat").c_str()) * 0.01f;
    }
    t.vary = get (s, "tune_hvary") * 0.01f;
    t.chordRoot = std::clamp (geti (s, "tune_croot"), 0, 11);
    t.chordQuality = std::clamp (geti (s, "tune_cqual"), 0, 8);
    t.mix = get (s, "tune_mix") * 0.01f;
    return t;
}
} // namespace ptfx::params
