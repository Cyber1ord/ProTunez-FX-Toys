// Factory presets: five folders per effect. Values are in each control's real units.
#include "PresetManager.h"
#include "DSP/Echo.h"

namespace ptfx
{
namespace
{
const std::vector<FactoryPreset> heat = {
    { "Church Vocal", "Warm Lead Vocal", { { "heat_style", 2 }, { "heat_drive", 3.0f }, { "heat_tone", 10 }, { "heat_mix", 60 }, { "heat_lowcut", 80 } } },
    { "Church Vocal", "Choir Leader Edge", { { "heat_style", 1 }, { "heat_drive", 4.0f }, { "heat_tone", 20 }, { "heat_mix", 45 } } },
    { "Podcast Voice", "Radio Warmth", { { "heat_style", 0 }, { "heat_drive", 3.5f }, { "heat_lowcut", 90 }, { "heat_mix", 50 } } },
    { "Podcast Voice", "Broadcast Presence", { { "heat_style", 2 }, { "heat_drive", 4.0f }, { "heat_tone", 25 }, { "heat_mix", 40 }, { "heat_highcut", 15000 } } },
    { "Choir", "Choir Glue", { { "heat_style", 0 }, { "heat_drive", 2.5f }, { "heat_mix", 35 } } },
    { "Choir", "Choir Air", { { "heat_style", 1 }, { "heat_drive", 2.0f }, { "heat_tone", 30 }, { "heat_mix", 30 } } },
    { "Music", "Drum Bus Crunch", { { "heat_style", 3 }, { "heat_drive", 6.0f }, { "heat_thump", 1 }, { "heat_lowcut", 60 }, { "heat_mix", 50 } } },
    { "Music", "Massive Bass", { { "heat_style", 3 }, { "heat_drive", 5.0f }, { "heat_thump", 1 }, { "heat_lowcut", 45 }, { "heat_highcut", 6000 }, { "heat_steep", 1 } } },
    { "Creative", "Telephone Fuzz", { { "heat_style", 4 }, { "heat_drive", 8.0f }, { "heat_lowcut", 500 }, { "heat_highcut", 3500 }, { "heat_steep", 1 } } },
    { "Creative", "Punished", { { "heat_style", 4 }, { "heat_drive", 7.0f }, { "heat_punish", 1 }, { "heat_tone", -20 } } },
};

/** An Echo preset that also carries the chosen style's Style Edit settings. */
FactoryPreset echoPreset (const char* cat, const char* name, const char* style, std::vector<std::pair<const char*, float>> v)
{
    const int idx = Echo::styleIndex (style);
    jassert (idx >= 0);
    const auto& st = Echo::styles()[(size_t) idx].edit;
    v.insert (v.begin(), {
        { "echo_style", (float) idx }, { "echo_s_bandlo", st.bandLowHz }, { "echo_s_bandhi", st.bandHighHz },
        { "echo_s_lowf", st.lowF }, { "echo_s_lowg", st.lowG }, { "echo_s_lowdec", st.lowDecay },
        { "echo_s_midf", st.midF }, { "echo_s_midg", st.midG }, { "echo_s_middec", st.midDecay }, { "echo_s_midres", st.midRes * 100.0f },
        { "echo_s_highf", st.highF }, { "echo_s_highg", st.highG }, { "echo_s_highdec", st.highDecay },
        { "echo_s_sat", (float) st.satType }, { "echo_s_diff", st.diffAmount * 100.0f }, { "echo_s_diffsize", st.diffSize * 100.0f },
        { "echo_s_diffloop", st.diffLoop ? 1.0f : 0.0f }, { "echo_s_wobdepth", st.wobDepth * 100.0f }, { "echo_s_wobrate", st.wobRate },
        { "echo_s_wobshape", (float) st.wobShape }, { "echo_s_wobsync", st.wobSync ? 1.0f : 0.0f } });
    return { cat, name, std::move (v) };
}

// echo_mode: 0 Single, 1 Dual, 2 Ping-Pong, 3 Rhythm · echo_timemode: 0 Time, 1 Note, 2 Dot, 3 Trip
// echo_note: 0 1/64 .. 3 1/8, 4 1/4, 5 1/2, 6 bar, 7 2 bars
const std::vector<FactoryPreset> echo = {
    echoPreset ("Church Vocal", "Eighth Note Vocal", "Studio Tape", { { "echo_timemode", 1 }, { "echo_note", 3 }, { "echo_fb", 25 }, { "echo_mix", 15 }, { "echo_highcut", 6000 }, { "echo_duck", 40 } }),
    echoPreset ("Church Vocal", "Worship Throw", "Master Tape", { { "echo_mode", 2 }, { "echo_timemode", 2 }, { "echo_note", 3 }, { "echo_fb", 45 }, { "echo_mix", 22 }, { "echo_duck", 60 } }),
    echoPreset ("Podcast Voice", "Subtle Room Slap", "Clean Digital", { { "echo_timemode", 0 }, { "echo_time", 90 }, { "echo_fb", 5 }, { "echo_mix", 8 }, { "echo_lowcut", 200 } }),
    echoPreset ("Podcast Voice", "Intro Stinger", "Tape Loop", { { "echo_timemode", 1 }, { "echo_note", 4 }, { "echo_fb", 40 }, { "echo_mix", 30 }, { "echo_duck", 50 } }),
    echoPreset ("Choir", "Choir Halo", "Ambient", { { "echo_mode", 1 }, { "echo_timemode", 1 }, { "echo_note", 4 }, { "echo_note2", 5 }, { "echo_fb", 35 }, { "echo_mix", 18 } }),
    echoPreset ("Choir", "Wide Choir Double", "Analog Chorus", { { "echo_timemode", 0 }, { "echo_time", 28 }, { "echo_fb", 0 }, { "echo_mix", 30 }, { "echo_lroffset", 14 } }),
    echoPreset ("Music", "Rock Slapback", "Studio Tape", { { "echo_timemode", 0 }, { "echo_time", 110 }, { "echo_fb", 10 }, { "echo_mix", 30 } }),
    echoPreset ("Music", "Swing Guitar", "Bucket Analog", { { "echo_mode", 2 }, { "echo_timemode", 1 }, { "echo_note", 3 }, { "echo_fb", 40 }, { "echo_groove", 60 }, { "echo_mix", 30 } }),
    echoPreset ("Creative", "Rhythm Cascade", "Digital Chorus", { { "echo_mode", 3 }, { "echo_rbeats", 2 }, { "echo_grid", 3 }, { "echo_repeats", 7 }, { "echo_shape", 2 }, { "echo_pan", 2 }, { "echo_fb", 30 }, { "echo_mix", 35 } }),
    echoPreset ("Creative", "Runaway Dub", "Space Tape", { { "echo_timemode", 2 }, { "echo_note", 3 }, { "echo_fb", 105 }, { "echo_sat", 60 }, { "echo_mix", 40 } }),
    // v0.6 echo engines (echo_x_engine: 1 Clear Tape, 2 Clear Analog, 3 Pitch, 4 Voice Pitch, 5 Reverse, 6 Ghost, 7 Ratio). Appended: the ten above stay first.
    echoPreset ("Music", "Clear Tape Slap", "Clean Digital", { { "echo_x_engine", 1 }, { "echo_timemode", 0 }, { "echo_time", 95 }, { "echo_fb", 15 }, { "echo_sat", 15 }, { "echo_mix", 28 }, { "echo_lowcut", 150 } }),
    echoPreset ("Creative", "Shimmer Octave", "Clean Digital", { { "echo_x_engine", 3 }, { "echo_x_pitch", 12 }, { "echo_x_window", 100 }, { "echo_timemode", 1 }, { "echo_note", 4 }, { "echo_fb", 55 }, { "echo_sat", 0 }, { "echo_mix", 30 } }),
    echoPreset ("Church Vocal", "Vocal Fifth Echo", "Clean Digital", { { "echo_x_engine", 4 }, { "echo_x_pitch", 7 }, { "echo_timemode", 1 }, { "echo_note", 4 }, { "echo_fb", 30 }, { "echo_sat", 0 }, { "echo_mix", 22 }, { "echo_duck", 40 } }),
    echoPreset ("Creative", "Reverse Swell", "Clean Digital", { { "echo_x_engine", 5 }, { "echo_x_window", 120 }, { "echo_timemode", 0 }, { "echo_time", 600 }, { "echo_fb", 40 }, { "echo_sat", 0 }, { "echo_mix", 35 } }),
    echoPreset ("Choir", "Ghost Trail", "Clean Digital", { { "echo_x_engine", 6 }, { "echo_x_shift", 40 }, { "echo_timemode", 1 }, { "echo_note", 4 }, { "echo_fb", 60 }, { "echo_sat", 0 }, { "echo_mix", 25 } }),
    echoPreset ("Music", "Golden Taps", "Clean Digital", { { "echo_x_engine", 7 }, { "echo_x_ratio", 4 }, { "echo_timemode", 0 }, { "echo_time", 300 }, { "echo_fb", 40 }, { "echo_sat", 0 }, { "echo_mix", 30 } }),
};

// plate_model: 0 Large Steel, 1 Compact Gold Foil, 2 Studio A, 3 Studio B, 4 Studio C · plate_preamp: 0 Tube, 1 Solid, 2 Clean
const std::vector<FactoryPreset> plate = {
    { "Church Vocal", "Bright Vocal Plate", { { "plate_model", 1 }, { "plate_decay", 2.2f }, { "plate_pre", 35 }, { "plate_mix", 22 }, { "plate_low", 250 }, { "plate_duck", 30 } } },
    { "Church Vocal", "Sunday Hall Plate", { { "plate_model", 3 }, { "plate_decay", 3.8f }, { "plate_pre", 45 }, { "plate_mix", 26 }, { "plate_low", 180 } } },
    { "Podcast Voice", "Tiny Room Plate", { { "plate_model", 1 }, { "plate_decay", 0.6f }, { "plate_mix", 8 }, { "plate_low", 300 }, { "plate_preamp", 2 } } },
    { "Podcast Voice", "Intro Sparkle", { { "plate_model", 1 }, { "plate_decay", 1.8f }, { "plate_mix", 20 }, { "plate_eq2f", 6000 }, { "plate_eq2g", 3 } } },
    { "Choir", "Choir Cathedral", { { "plate_model", 3 }, { "plate_decay", 6.0f }, { "plate_pre", 60 }, { "plate_mix", 30 }, { "plate_width", 140 } } },
    { "Choir", "Choir Blend", { { "plate_model", 0 }, { "plate_decay", 2.8f }, { "plate_mix", 20 }, { "plate_low", 200 } } },
    { "Music", "Classic Snare Plate", { { "plate_model", 0 }, { "plate_decay", 1.6f }, { "plate_pre", 10 }, { "plate_low", 150 } } },
    { "Music", "Dark Keys Plate", { { "plate_model", 4 }, { "plate_decay", 3.0f }, { "plate_mod", 50 } } },
    { "Creative", "Endless Plate", { { "plate_model", 3 }, { "plate_decay", 60.0f }, { "plate_mod", 70 }, { "plate_modrate", 0.4f } } },
    { "Creative", "Ducked Shimmer", { { "plate_model", 1 }, { "plate_decay", 8.0f }, { "plate_duck", 80 }, { "plate_eq2f", 8000 }, { "plate_eq2g", 6 } } },
};

// morph_mode: 0 Transpose, 1 Quantize, 2 Robot · morph_scale: 0 Chromatic, 1 Major, 2 Minor, 3 Pentatonic, 4 Blues, 5 Whole tone
const std::vector<FactoryPreset> morph = {
    { "Church Vocal", "Octave Down Double", { { "morph_pitch", -12 }, { "morph_mix", 30 } } },
    { "Church Vocal", "Harmony Third Up", { { "morph_pitch", 4 }, { "morph_mode", 1 }, { "morph_scale", 1 }, { "morph_mix", 40 } } },
    { "Podcast Voice", "Deep Voice -5", { { "morph_pitch", -5 }, { "morph_formant", -2 } } },
    { "Podcast Voice", "Anonymous Voice", { { "morph_pitch", -3 }, { "morph_formant", -4 }, { "morph_drive", 10 } } },
    { "Choir", "Choir Fifth Below", { { "morph_pitch", -7 }, { "morph_mix", 30 } } },
    { "Choir", "Choir Octave Above", { { "morph_pitch", 12 }, { "morph_mix", 20 } } },
    { "Music", "Hard Tune Chromatic", { { "morph_mode", 1 } } },
    { "Music", "Hard Tune C Major", { { "morph_mode", 1 }, { "morph_key", 0 }, { "morph_scale", 1 } } },
    { "Creative", "Robot Voice", { { "morph_mode", 2 }, { "morph_drive", 30 } } },
    { "Creative", "Chipmunk", { { "morph_pitch", 12 }, { "morph_link", 1 } } },
};

// tune_scale: 0 Chromatic, 1 Major, 2 Minor, ... · tune_hsource: 0 Scale, 1 Chord, 2 Notes, 3 Fixed · tune_key: 0 C .. 11 B
const std::vector<FactoryPreset> tune = {
    { "Church Vocal", "Natural Lead (C Major)", { { "tune_key", 0 }, { "tune_scale", 1 }, { "tune_speed", 40 }, { "tune_natural", 70 } } },
    { "Church Vocal", "Choir Thirds and Fifths", { { "tune_key", 0 }, { "tune_scale", 1 }, { "tune_speed", 40 }, { "tune_natural", 70 }, { "tune_hsource", 0 },
                                                   { "tune_h1_on", 1 }, { "tune_h1_int", 2 }, { "tune_h1_level", -7 }, { "tune_h2_on", 1 }, { "tune_h2_int", 4 }, { "tune_h2_level", -8 },
                                                   { "tune_hvary", 50 } } },
    { "Podcast Voice", "Gentle Pitch Fix", { { "tune_scale", 0 }, { "tune_speed", 120 }, { "tune_natural", 80 }, { "tune_tol", 15 } } },
    { "Podcast Voice", "Deeper Throat 115 %", { { "tune_correct", 0 }, { "tune_throat", 115 } } },
    { "Choir", "Four-Part Chord (MIDI)", { { "tune_hsource", 1 }, { "tune_scale", 0 }, { "tune_speed", 60 }, { "tune_natural", 60 },
                                           { "tune_h1_on", 1 }, { "tune_h1_int", 1 }, { "tune_h1_level", -8 }, { "tune_h2_on", 1 }, { "tune_h2_int", 2 }, { "tune_h2_level", -8 },
                                           { "tune_h3_on", 1 }, { "tune_h3_int", -1 }, { "tune_h3_level", -8 }, { "tune_h4_on", 1 }, { "tune_h4_int", -2 }, { "tune_h4_level", -8 },
                                           { "tune_hvary", 50 } } },
    { "Choir", "Unison Doubles", { { "tune_hsource", 3 }, { "tune_scale", 0 }, { "tune_speed", 80 }, { "tune_natural", 70 },
                                   { "tune_h1_on", 1 }, { "tune_h1_int", 0 }, { "tune_h1_level", -9 }, { "tune_h2_on", 1 }, { "tune_h2_int", 0 }, { "tune_h2_level", -9 },
                                   { "tune_hvary", 70 } } },
    { "Music", "Hard Tune Chromatic", { { "tune_scale", 0 }, { "tune_speed", 0 }, { "tune_natural", 0 } } },
    { "Music", "Pop Fix Minor", { { "tune_key", 9 }, { "tune_scale", 2 }, { "tune_speed", 15 }, { "tune_natural", 30 } } },
    { "Creative", "Small Throat 80 %", { { "tune_correct", 0 }, { "tune_throat", 80 } } },
    { "Creative", "Octave Stack", { { "tune_hsource", 3 }, { "tune_scale", 0 }, { "tune_speed", 40 }, { "tune_natural", 60 },
                                    { "tune_h1_on", 1 }, { "tune_h1_int", 12 }, { "tune_h1_level", -8 }, { "tune_h2_on", 1 }, { "tune_h2_int", -12 }, { "tune_h2_level", -8 } } },
};

// freeze_st_note: 0 1/4 .. 3 1/16 (default) .. 6 1/64 · freeze_st_trig: 0 Hold (Stutter On starts it), 1 Every bar, 2 Every 2 bars, 3 Every 4 bars, 4 MIDI.
// None of these switches the hold on (freeze_on): the FREEZE button is played live.
const std::vector<FactoryPreset> freeze = {
    { "Church Vocal", "Pad From Last Word", { { "freeze_capture", 500 }, { "freeze_drift", 35 }, { "freeze_tone", -1.5f }, { "freeze_attack", 400 }, { "freeze_release", 2000 }, { "freeze_live", 20 }, { "freeze_mix", 80 } } },
    { "Church Vocal", "Gentle Hold", { { "freeze_capture", 300 }, { "freeze_drift", 25 }, { "freeze_attack", 250 }, { "freeze_release", 1000 }, { "freeze_level", -6 }, { "freeze_mix", 50 } } },
    { "Podcast Voice", "Stinger Stutter", { { "freeze_st_on", 1 }, { "freeze_st_note", 5 }, { "freeze_st_trig", 1 }, { "freeze_st_repeats", 4 }, { "freeze_st_gate", 70 }, { "freeze_st_decay", 3 } } },
    { "Podcast Voice", "Freeze Bed", { { "freeze_capture", 800 }, { "freeze_drift", 20 }, { "freeze_tone", -3 }, { "freeze_attack", 600 }, { "freeze_release", 1500 }, { "freeze_level", -12 }, { "freeze_mix", 40 } } },
    { "Choir", "Choir Pad Hold", { { "freeze_capture", 1000 }, { "freeze_drift", 40 }, { "freeze_attack", 500 }, { "freeze_release", 3000 }, { "freeze_level", -3 }, { "freeze_live", 60 }, { "freeze_mix", 70 } } },
    { "Choir", "Swell Hold", { { "freeze_capture", 600 }, { "freeze_drift", 25 }, { "freeze_tone", 1 }, { "freeze_attack", 1500 }, { "freeze_release", 2500 }, { "freeze_mix", 60 } } },
    { "Music", "1/16 Build", { { "freeze_st_on", 1 }, { "freeze_st_note", 3 }, { "freeze_st_trig", 0 }, { "freeze_st_repeats", 16 }, { "freeze_st_gate", 85 }, { "freeze_st_pitch", 12 } } },
    { "Music", "Tape-Stop Stutter", { { "freeze_st_on", 1 }, { "freeze_st_note", 1 }, { "freeze_st_trig", 2 }, { "freeze_st_repeats", 6 }, { "freeze_st_gate", 95 }, { "freeze_st_pitch", -24 }, { "freeze_st_decay", 1.5f } } },
    { "Creative", "Glitch Reverse", { { "freeze_st_on", 1 }, { "freeze_st_note", 5 }, { "freeze_st_trig", 1 }, { "freeze_st_repeats", 8 }, { "freeze_st_gate", 60 }, { "freeze_st_decay", 2 }, { "freeze_st_reverse", 1 } } },
    { "Creative", "Endless Shimmer", { { "freeze_capture", 1500 }, { "freeze_drift", 80 }, { "freeze_tone", 2 }, { "freeze_attack", 1200 }, { "freeze_release", 4000 }, { "freeze_live", 30 }, { "freeze_mix", 80 } } },
};

// crystal_dir: 0 Forward, 1 Reverse, 2 Random · crystal_scale: 0 Major .. 5 Octaves & 5ths · crystal_key 0 = C · crystal_fbmode 0 Stack, 1 Clean · crystal_window 0 Smooth, 1 Square, 2 Pluck.
// None of these switches Hold on (crystal_hold): with an empty buffer it would be silent; "Frozen Grains" is a long Recycle wash instead.
const std::vector<FactoryPreset> crystal = {
    { "Church Vocal", "Octave Sparkle", { { "crystal_pitch", 1200 }, { "crystal_splice", 120 }, { "crystal_dir", 0 }, { "crystal_density", 3 }, { "crystal_recycle", 20 }, { "crystal_mix", 30 }, { "crystal_spread", 70 } } },
    { "Church Vocal", "Reverse Halo", { { "crystal_pitch", 0 }, { "crystal_splice", 420 }, { "crystal_dir", 1 }, { "crystal_density", 2 }, { "crystal_recycle", 45 }, { "crystal_mix", 35 }, { "crystal_lowcut", 150 } } },
    { "Podcast Voice", "Thickener", { { "crystal_pitch", 12 }, { "crystal_splice", 60 }, { "crystal_dir", 0 }, { "crystal_density", 4 }, { "crystal_recycle", 0 }, { "crystal_mix", 15 }, { "crystal_pspray", 15 }, { "crystal_spread", 80 } } },
    { "Podcast Voice", "Ducked Shimmer", { { "crystal_pitch", 1200 }, { "crystal_splice", 150 }, { "crystal_dir", 0 }, { "crystal_recycle", 30 }, { "crystal_mix", 30 }, { "crystal_thresh", -35 }, { "crystal_gateduck", -60 }, { "crystal_rel", 300 } } },
    { "Choir", "In-Key Cloud", { { "crystal_pitch", 0 }, { "crystal_splice", 300 }, { "crystal_dir", 0 }, { "crystal_density", 6 }, { "crystal_pspray", 1200 }, { "crystal_quant", 1 }, { "crystal_key", 0 }, { "crystal_scale", 0 }, { "crystal_recycle", 35 }, { "crystal_mix", 45 }, { "crystal_spread", 90 } } },
    { "Choir", "Fifths Bloom", { { "crystal_pitch", 700 }, { "crystal_splice", 350 }, { "crystal_dir", 0 }, { "crystal_density", 5 }, { "crystal_pspray", 500 }, { "crystal_quant", 1 }, { "crystal_scale", 5 }, { "crystal_recycle", 40 }, { "crystal_mix", 40 }, { "crystal_spread", 85 } } },
    { "Music", "Shimmer Reverse", { { "crystal_pitch", 1200 }, { "crystal_splice", 170 }, { "crystal_delay", 300 }, { "crystal_dir", 1 }, { "crystal_sync", 1 }, { "crystal_recycle", 45 }, { "crystal_mix", 40 } } },
    { "Music", "Tempo Grains", { { "crystal_pitch", -1200 }, { "crystal_splice", 200 }, { "crystal_delay", 300 }, { "crystal_dir", 0 }, { "crystal_sync", 1 }, { "crystal_density", 4 }, { "crystal_recycle", 25 }, { "crystal_mix", 35 } } },
    { "Creative", "Frozen Grains", { { "crystal_pitch", 0 }, { "crystal_splice", 600 }, { "crystal_dir", 2 }, { "crystal_density", 8 }, { "crystal_spray", 300 }, { "crystal_pspray", 300 }, { "crystal_quant", 1 }, { "crystal_scale", 2 }, { "crystal_fbmode", 0 }, { "crystal_recycle", 88 }, { "crystal_mix", 60 }, { "crystal_spread", 100 } } },
    { "Creative", "Pluck Rain", { { "crystal_pitch", 2400 }, { "crystal_splice", 40 }, { "crystal_dir", 2 }, { "crystal_density", 8 }, { "crystal_spray", 400 }, { "crystal_window", 2 }, { "crystal_recycle", 20 }, { "crystal_mix", 50 }, { "crystal_spread", 100 } } },
};

// space_ir: 0 Steel Plate, 1 Gold Foil Plate, 2 Studio Plate A, 3 Studio Plate B, 4 Studio Plate C, 5 Room, 6 Hall, 7 Cathedral. All bundled IRs (space_source 0, the default):
// the factory presets never need a file on the user's disk. Loading one clears a user IR path.
const std::vector<FactoryPreset> space = {
    { "Church Vocal", "Steel Plate Vocal", { { "space_ir", 0 }, { "space_pre", 30 }, { "space_decay", 90 }, { "space_low", 150 }, { "space_mix", 22 } } },
    { "Church Vocal", "Sunday Hall", { { "space_ir", 6 }, { "space_pre", 40 }, { "space_decay", 80 }, { "space_low", 180 }, { "space_mix", 24 }, { "space_duck", 25 } } },
    { "Podcast Voice", "Small Room Voice", { { "space_ir", 5 }, { "space_size", 80 }, { "space_decay", 70 }, { "space_low", 200 }, { "space_mix", 12 } } },
    { "Podcast Voice", "Booth Air", { { "space_ir", 1 }, { "space_decay", 50 }, { "space_damp_hi", 70 }, { "space_low", 250 }, { "space_mix", 8 } } },
    { "Choir", "Hall Choir", { { "space_ir", 6 }, { "space_pre", 50 }, { "space_width", 130 }, { "space_low", 150 }, { "space_mix", 30 } } },
    { "Choir", "Cathedral Pad", { { "space_ir", 7 }, { "space_pre", 60 }, { "space_damp_hi", 70 }, { "space_low", 120 }, { "space_width", 140 }, { "space_mix", 35 } } },
    { "Music", "Gold Foil Snare", { { "space_ir", 1 }, { "space_pre", 8 }, { "space_decay", 70 }, { "space_low", 200 }, { "space_mix", 25 } } },
    { "Music", "Studio Plate Keys", { { "space_ir", 3 }, { "space_pre", 15 }, { "space_damp_hi", 80 }, { "space_low", 180 }, { "space_mix", 20 } } },
    { "Creative", "Reverse Plate Swell", { { "space_ir", 0 }, { "space_reverse", 1 }, { "space_decay", 80 }, { "space_start", 0 }, { "space_mix", 45 } } },
    { "Creative", "Endless Cathedral", { { "space_ir", 7 }, { "space_size", 150 }, { "space_decay", 200 }, { "space_damp_hi", 50 }, { "space_duck", 60 }, { "space_mix", 50 } } },
};

const std::vector<FactoryPreset> none;
} // namespace

const std::vector<FactoryPreset>& factoryPresets (EffectId e)
{
    switch (e)
    {
        case EffectId::heat:  return heat;
        case EffectId::echo:  return echo;
        case EffectId::plate: return plate;
        case EffectId::morph: return morph;
        case EffectId::tune:  return tune;
        case EffectId::freeze: return freeze;
        case EffectId::crystal: return crystal;
        case EffectId::space: return space;
        case EffectId::wider: case EffectId::filter:
        default:              return none;
    }
}
} // namespace ptfx
