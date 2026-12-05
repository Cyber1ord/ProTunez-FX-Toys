// ProTunez FX Toys — the 10 effects, in menu order; indices are saved in sessions: never reorder, only append.
#pragma once

namespace ptfx
{
enum class EffectId { heat = 0, echo, plate, morph, wider, filter, crystal, space, tune = 8, freeze = 9 };
constexpr int kNumEffects = 10;

inline bool isBuilt (EffectId e) { return e == EffectId::heat || e == EffectId::echo || e == EffectId::plate || e == EffectId::morph || e == EffectId::tune || e == EffectId::freeze || e == EffectId::crystal || e == EffectId::space; }

inline const char* effectName (EffectId e)
{
    static const char* n[kNumEffects] = { "Heat", "Echo", "Plate", "Voice Morph", "Wider", "Filter", "Crystal Echo", "Space", "Tune", "Freeze" };
    return n[(int) e];
}

inline const char* effectLike (EffectId e)
{
    static const char* n[kNumEffects] = { "Decapitator", "EchoBoy", "SuperPlate", "Little AlterBoy", "MicroShift", "FilterFreak", "Crystallizer", "SpaceBlender", "pitch correction", "spectral hold" };
    return n[(int) e];
}

/** Parameter id prefix for each effect ("heat_", ...). */
inline const char* effectPrefix (EffectId e)
{
    static const char* n[kNumEffects] = { "heat_", "echo_", "plate_", "morph_", "wider_", "filter_", "crystal_", "space_", "tune_", "freeze_" };
    return n[(int) e];
}
} // namespace ptfx
