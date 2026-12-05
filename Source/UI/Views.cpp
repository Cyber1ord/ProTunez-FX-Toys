// Picks the screen for each effect.
#include "EffectView.h"

namespace ptfx::ui
{
std::unique_ptr<EffectView> makeHeatView (ProTunezFXToysProcessor&);
std::unique_ptr<EffectView> makeEchoView (ProTunezFXToysProcessor&);
std::unique_ptr<EffectView> makePlateView (ProTunezFXToysProcessor&);
std::unique_ptr<EffectView> makeMorphView (ProTunezFXToysProcessor&);
std::unique_ptr<EffectView> makeTuneView (ProTunezFXToysProcessor&);
std::unique_ptr<EffectView> makeFreezeView (ProTunezFXToysProcessor&);
std::unique_ptr<EffectView> makeCrystalView (ProTunezFXToysProcessor&);
std::unique_ptr<EffectView> makeSpaceView (ProTunezFXToysProcessor&);

std::unique_ptr<EffectView> makeView (EffectId e, ProTunezFXToysProcessor& p)
{
    switch (e)
    {
        case EffectId::heat: return makeHeatView (p);
        case EffectId::echo: return makeEchoView (p);
        case EffectId::plate: return makePlateView (p);
        case EffectId::morph: return makeMorphView (p);
        case EffectId::tune: return makeTuneView (p);
        case EffectId::freeze: return makeFreezeView (p);
        case EffectId::crystal: return makeCrystalView (p);
        case EffectId::space: return makeSpaceView (p);
        case EffectId::wider: case EffectId::filter:
        default: return std::make_unique<ComingSoonView> (p, e);
    }
}
} // namespace ptfx::ui
