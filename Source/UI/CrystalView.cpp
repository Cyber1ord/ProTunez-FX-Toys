// Crystal Echo screen (granular echo, like Crystallizer): five big knobs, a strip that shows the live grains, the gate / direction / sync row and a Tweak panel.
#include "../Params/CrystalParams.h"
#include "EffectView.h"
#include <algorithm>

namespace ptfx::ui
{
namespace
{
/** The grains that are sounding right now as dots: x = how far through the grain, y = its pitch in cents (centre = unchanged). Refreshed 30 times a second. */
class GrainStrip : public juce::Component, private juce::Timer
{
public:
    GrainStrip (ProTunezFXToysProcessor& p, juce::Colour c) : proc (p), colour (c) { timerCallback(); startTimerHz (30); }
    void paint (juce::Graphics& g) override
    {
        const auto b = getLocalBounds().toFloat();
        g.setColour (col::led);
        g.fillRoundedRectangle (b, 6.0f);
        g.setColour (col::edge.withAlpha (0.6f));
        g.drawHorizontalLine ((int) (b.getCentreY()), 8.0f, b.getWidth() - 8.0f);
        g.setColour (col::dim);
        g.setFont (font (9.0f));
        g.drawText ("+2400 c", 8, 3, 60, 10, juce::Justification::left);
        g.drawText ("-2400 c", 8, getHeight() - 13, 60, 10, juce::Justification::left);
        g.drawText ("grain start", getWidth() - 140, getHeight() - 13, 60, 10, juce::Justification::right);
        g.drawText ("end", getWidth() - 36, getHeight() - 13, 28, 10, juce::Justification::right);
        if (count == 0)
        {
            g.drawText ("the grains show here while sound plays", getLocalBounds(), juce::Justification::centred);
            return;
        }
        const float x0 = 70.0f, x1 = b.getWidth() - 40.0f;
        for (int i = 0; i < count; ++i)
        {
            const float x = x0 + dots[(size_t) i].pos * (x1 - x0);
            const float y = b.getCentreY() - juce::jlimit (-1.0f, 1.0f, dots[(size_t) i].cents / 2400.0f) * (b.getHeight() * 0.5f - 7.0f);
            g.setColour (colour.withAlpha (0.35f + 0.55f * (1.0f - dots[(size_t) i].pos)));
            g.fillEllipse (x - 3.5f, y - 3.5f, 7.0f, 7.0f);
        }
    }

private:
    void timerCallback() override
    {
        CrystalEcho::GrainInfo now[ProTunezFXToysProcessor::kCrystalDots];
        const int k = proc.getCrystalDots (now, ProTunezFXToysProcessor::kCrystalDots);
        bool changed = k != count;
        for (int i = 0; i < k && ! changed; ++i) changed = std::fabs (now[i].pos - dots[(size_t) i].pos) > 0.004f || std::fabs (now[i].cents - dots[(size_t) i].cents) > 1.0f;
        if (! changed) return;
        count = k;
        for (int i = 0; i < k; ++i) dots[(size_t) i] = now[i];
        repaint();
    }
    ProTunezFXToysProcessor& proc;
    juce::Colour colour;
    std::array<CrystalEcho::GrainInfo, ProTunezFXToysProcessor::kCrystalDots> dots {};
    int count = 0;
};

juce::String signedCents (float v) { const int r = (int) std::lround (v); return (r < 0 ? "-" : "+") + juce::String (std::abs (r)) + " c"; }
} // namespace

class CrystalView : public EffectView, private juce::Timer
{
public:
    explicit CrystalView (ProTunezFXToysProcessor& p) : EffectView (p, EffectId::crystal),
        strip (p, accent (EffectId::crystal)),
        meters ([&p] { return p.inPeak.load(); }, [&p] { return p.outPeak.load(); })
    {
        knob ("crystal_mix", "Mix", 100, 190, 110);
        knob ("crystal_pitch", "Pitch", 250, 190, 110).setValueFormatter ([] (float v) { return signedCents (v); });
        spliceKnob = &knob ("crystal_splice", "Splice", 400, 190, 110);
        spliceKnob->setValueFormatter ([this] (float v) { return syncText (v, 10.0f, 1000.0f, false); });
        delayKnob = &knob ("crystal_delay", "Delay", 550, 190, 110);
        delayKnob->setValueFormatter ([this] (float v) { return syncText (v, 0.0f, 2000.0f, true); });
        knob ("crystal_recycle", "Recycle", 700, 190, 110);

        addAndMakeVisible (meters);
        meters.setBounds (790, 108, 60, 96);
        knob ("crystal_in", "Input", 902, 134, 46);
        knob ("crystal_out", "Output", 902, 224, 46);

        addAndMakeVisible (strip);
        strip.setBounds (40, 300, 920, 60);

        knob ("crystal_thresh", "Threshold", 100, 428, 56).setValueFormatter ([] (float v) { return v <= -59.9f ? juce::String ("OFF") : formatValue (v, "dB"); });
        segments ("crystal_dir", { "FWD", "REV", "RND" }, 220, 424, 62);
        toggle ("crystal_sync", "SYNC", 470, 424, 80);
        knob ("crystal_gateduck", "Gate <> Duck", 690, 428, 56).setValueFormatter ([] (float v)
        {
            const int r = (int) std::lround (v);
            return r == 0 ? juce::String ("off") : (r < 0 ? "duck " : "gate ") + juce::String (std::abs (r));
        });
        tweakButton (880, 404, 70);

        // Tweak: eleven knobs, then the pitch-quantizer and window switches
        tweakHeight = 160;
        const char* ids[11] = { "crystal_density", "crystal_spray", "crystal_pspray", "crystal_spread", "crystal_pitch_lr", "crystal_splice_lr",
                                "crystal_delay_lr", "crystal_att", "crystal_rel", "crystal_lowcut", "crystal_highcut" };
        const char* names[11] = { "Density", "Spray", "Pitch Spray", "Spread", "Pitch L/R", "Splice L/R", "Delay L/R", "Gate Attack", "Gate Release", "Low Cut", "High Cut" };
        for (int i = 0; i < 11; ++i)
        {
            auto& k = knob (ids[i], names[i], 56 + i * 86, 58, 42, &tweak);
            if (i == 4) k.setValueFormatter ([] (float v) { return signedCents (v); });
        }
        toggle ("crystal_quant", "QUANTIZE", 14, 122, 100, &tweak);
        choice ("crystal_key", 124, 122, 64, 26, &tweak);
        choice ("crystal_scale", 196, 122, 150, 26, &tweak);
        segments ("crystal_window", { "SMOOTH", "SQUARE", "PLUCK" }, 370, 122, 74, false, &tweak);
        toggle ("crystal_hold", "HOLD", 620, 122, 70, &tweak);
        segments ("crystal_fbmode", { "STACK", "CLEAN" }, 720, 122, 74, false, &tweak);
        startTimerHz (4); // Sync changes what the Splice and Delay readouts mean
    }

    juce::String subtitle() const override { return "Granular echo synthesizer"; }

    void paintFace (juce::Graphics& g) override
    {
        juce::ColourGradient grad (juce::Colour (0xff102a36), 0.0f, 0.0f, juce::Colour (0xff0a1118), (float) getWidth(), (float) getHeight(), false);
        g.setGradientFill (grad);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 14.0f);
    }

    void paintOverlay (juce::Graphics& g) override
    {
        groupBox (g, { 40, 384, 790, 112 });
        caption (g, "DIRECTION", 220, 394);
        caption (g, "SYNC", 470, 394);
        g.setColour (col::dim);
        g.setFont (font (10.0f));
        g.drawText ("notes at the host tempo", 470, 460, 190, 14, juce::Justification::left);
    }

private:
    void timerCallback() override { if (spliceKnob != nullptr) spliceKnob->repaint(); if (delayKnob != nullptr) delayKnob->repaint(); }

    /** "170 ms", or with Sync on the note the time snaps to ("1/8T"). */
    juce::String syncText (float v, float lo, float hi, bool allowZero) const
    {
        if (! params::getb (proc.apvts, "crystal_sync")) return v <= 0.0f && allowZero ? juce::String ("0 ms") : juce::String ((int) std::lround (v)) + " ms";
        int note = -1;
        params::crystalSyncMs (v, proc.getHostBpm(), lo, hi, allowZero, &note);
        return note < 0 ? juce::String (allowZero ? "0 ms" : juce::String ((int) std::lround (v)) + " ms") : juce::String (params::crystalNoteName (note));
    }

    GrainStrip strip;
    LevelMeters meters;
    Knob* spliceKnob = nullptr;
    Knob* delayKnob = nullptr;
};

std::unique_ptr<EffectView> makeCrystalView (ProTunezFXToysProcessor& p) { return std::make_unique<CrystalView> (p); }
} // namespace ptfx::ui
