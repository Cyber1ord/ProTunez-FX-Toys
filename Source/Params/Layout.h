// The full parameter list: the effect menu plus every effect's controls.
#pragma once
#include "../EffectIds.h"
#include "CrystalParams.h"
#include "EchoParams.h"
#include "FreezeParams.h"
#include "HeatParams.h"
#include "MorphParams.h"
#include "PlateParams.h"
#include "SpaceParams.h"
#include "TuneParams.h"

namespace ptfx::params
{
inline Layout createLayout()
{
    Layout L;
    juce::StringArray names;
    for (int i = 0; i < kNumEffects; ++i) names.add (effectName ((EffectId) i));
    addChoice (L, "effect", "Effect", names, 0);
    addBool (L, "bypass", "Bypass", false);
    addHeatParams (L);
    addEchoParams (L);
    addPlateParams (L);
    addMorphParams (L);
    addTuneParams (L); // after Morph: appended, no host index moves
    addEchoEngineParams (L); // the v0.6 echo_x_ IDs: after Tune, so no host index moves
    addFreezeParams (L); // after the echo_x_ IDs: appended, no host index moves
    addCrystalParams (L); // after the freeze_ IDs: appended, no host index moves
    addSpaceParams (L); // after the crystal_ IDs: appended, no host index moves
    return L;
}
} // namespace ptfx::params
