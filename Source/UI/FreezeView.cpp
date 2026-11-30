// Freeze screen (spectral hold and beat-synced stutter): the big FREEZE button, the frozen spectrum, the hold knobs,
// the stutter panel with its 16-step repeat row, Live and Mix, and a Tweak panel with tips.
#include "../Params/FreezeParams.h"
#include "EffectView.h"
#include <algorithm>

namespace ptfx::ui
{
namespace
{
/** Round hold button tied to the freeze_on parameter; lit while the hold is on. */
class FreezeButton : public juce::Button
{
public:
    FreezeButton (APVTS& s, juce::Colour c) : juce::Button ("FREEZE"), state (s), colour (c)
    {
        setClickingTogglesState (true);
        attachment = std::make_unique<APVTS::ButtonAttachment> (s, "freeze_on", *this);
    }
    void mouseDown (const juce::MouseEvent& e) override { gestureStart (state); juce::Button::mouseDown (e); }
    void paintButton (juce::Graphics& g, bool over, bool /*down*/) override
    {
        const auto b = getLocalBounds().toFloat().reduced (4.0f);
        const bool on = getToggleState();
        if (on) { g.setColour (colour.withAlpha (0.25f)); g.fillEllipse (b.expanded (4.0f)); }
        juce::ColourGradient grad (on ? colour.brighter (0.3f) : juce::Colour (0xff3a4250), b.getCentreX(), b.getY(), on ? colour.darker (0.4f) : juce::Colour (0xff1c2028), b.getCentreX(), b.getBottom(), false);
        g.setGradientFill (grad);
        g.fillEllipse (b);
        g.setColour (on ? colour.brighter (0.6f) : (over ? colour : col::edge));
        g.drawEllipse (b, 2.0f);
        g.setColour (on ? juce::Colour (0xff0b1018) : col::text);
        g.setFont (font (22.0f, true).withExtraKerningFactor (0.08f));
        g.drawText ("FREEZE", b.toNearestInt(), juce::Justification::centred);
    }

private:
    APVTS& state;
    juce::Colour colour;
    std::unique_ptr<APVTS::ButtonAttachment> attachment;
};

/** The frozen spectrum (48 log-spaced bands, 50 Hz to 0.45 sr), refreshed 15 times a second. */
class SpectrumDisplay : public juce::Component, private juce::Timer
{
public:
    SpectrumDisplay (ProTunezFXToysProcessor& p, juce::Colour c) : proc (p), colour (c) { timerCallback(); startTimerHz (15); }
    void paint (juce::Graphics& g) override
    {
        const auto b = getLocalBounds().toFloat();
        g.setColour (col::led);
        g.fillRoundedRectangle (b, 6.0f);
        const int n = ProTunezFXToysProcessor::kFreezeBands;
        const float w = (b.getWidth() - 12.0f) / (float) n;
        bool any = false;
        for (int i = 0; i < n; ++i)
        {
            const float db = db_[(size_t) i];
            if (db <= -119.0f) continue;
            any = true;
            const float h = juce::jlimit (0.0f, 1.0f, (db + 70.0f) / 70.0f) * (b.getHeight() - 14.0f);
            g.setColour (colour.withAlpha (0.35f + 0.6f * h / (b.getHeight() - 14.0f)));
            g.fillRect (6.0f + (float) i * w + 0.5f, b.getBottom() - 6.0f - h, w - 1.0f, h);
        }
        if (! any)
        {
            g.setColour (col::dim);
            g.setFont (font (11.0f));
            g.drawText ("press FREEZE to hold the sound", getLocalBounds(), juce::Justification::centred);
        }
        g.setColour (col::dim);
        g.setFont (font (9.0f));
        g.drawText ("50 Hz", 4, getHeight() - 13, 40, 11, juce::Justification::left);
        g.drawText ("16 kHz", getWidth() - 44, getHeight() - 13, 40, 11, juce::Justification::right);
    }

private:
    void timerCallback() override
    {
        bool changed = false;
        for (int i = 0; i < ProTunezFXToysProcessor::kFreezeBands; ++i)
        {
            const float v = proc.getFreezeBand (i);
            if (std::fabs (v - db_[(size_t) i]) > 0.1f) { db_[(size_t) i] = v; changed = true; }
        }
        if (changed) repaint();
    }
    ProTunezFXToysProcessor& proc;
    juce::Colour colour;
    std::array<float, 48> db_ { };
};

/** 16 LEDs that show which repeat the stutter is playing (with more than 16 repeats each LED stands for several). */
class RepeatRow : public juce::Component, private juce::Timer
{
public:
    RepeatRow (ProTunezFXToysProcessor& p, juce::Colour c) : proc (p), colour (c) { startTimerHz (30); }
    void paint (juce::Graphics& g) override
    {
        const float w = (float) getWidth() / 16.0f;
        for (int i = 0; i < 16; ++i)
        {
            const bool used = i < std::min (16, repeats), lit = shown >= 0 && step == i;
            const auto r = juce::Rectangle<float> ((float) i * w + 2.0f, 2.0f, w - 4.0f, (float) getHeight() - 4.0f);
            g.setColour (lit ? colour : (used ? colour.withAlpha (0.28f) : col::edge.withAlpha (0.5f)));
            g.fillRoundedRectangle (r, 3.0f);
        }
    }

private:
    void timerCallback() override
    {
        const int idx = proc.getFreezeRepeat();
        const int n = std::max (1, params::geti (proc.apvts, "freeze_st_repeats"));
        const int s = idx < 0 ? -1 : (n <= 16 ? idx : idx * 16 / n);
        if (s != step || idx != shown || n != repeats) { step = s; shown = idx; repeats = n; repaint(); }
    }
    ProTunezFXToysProcessor& proc;
    juce::Colour colour;
    int step = -1, shown = -1, repeats = 8;
};
} // namespace

class FreezeView : public EffectView
{
public:
    explicit FreezeView (ProTunezFXToysProcessor& p) : EffectView (p, EffectId::freeze),
        spectrum (p, accent (EffectId::freeze)), steps (p, accent (EffectId::freeze)),
        stateLed ([&p] { return stateText (p); }, accent (EffectId::freeze), 14.0f)
    {
        button = std::make_unique<FreezeButton> (state, accent (EffectId::freeze));
        addAndMakeVisible (*button);
        button->setBounds (76, 118, 130, 130);
        addAndMakeVisible (stateLed);
        stateLed.setBounds (86, 252, 110, 24);
        addAndMakeVisible (spectrum);
        spectrum.setBounds (240, 118, 224, 150);

        const char* ids[6] = { "freeze_capture", "freeze_drift", "freeze_tone", "freeze_attack", "freeze_release", "freeze_level" };
        const char* names[6] = { "Capture", "Drift", "Tone", "Attack", "Release", "Level" };
        for (int i = 0; i < 6; ++i)
            knob (ids[i], names[i], 77 + i * 73, 304, 44);

        toggle ("freeze_st_on", "STUTTER", 520, 128, 100);
        segments ("freeze_st_note", { "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/64" }, 520, 170, 58);
        choice ("freeze_st_trig", 520, 206, 150);
        toggle ("freeze_st_reverse", "REVERSE", 840, 206, 100);
        knob ("freeze_st_repeats", "Repeats", 560, 296, 46);
        knob ("freeze_st_gate", "Gate", 660, 296, 46);
        knob ("freeze_st_pitch", "Pitch Glide", 760, 296, 46);
        knob ("freeze_st_decay", "Decay", 860, 296, 46);
        addAndMakeVisible (steps);
        steps.setBounds (520, 246, 420, 16);

        knob ("freeze_live", "Live", 800, 380, 36);
        knob ("freeze_mix", "Mix", 900, 380, 36);
        tweakButton (880, 68, 70);

        tweakHeight = 84;
        auto* tips = new juce::Label ({}, u8 ("FREEZE holds the last Capture time of the sound as a steady, breathing tone (Drift = how much it moves)  \xc2\xb7  Live 100 % layers the live sound over the hold, 0 % replaces it\n"
                                             "Stutter trigger: Hold = switching STUTTER on starts it  \xc2\xb7  Every bar / 2 / 4 bars = on the host bar line (needs the host playing)  \xc2\xb7  MIDI = any key starts it, releasing the last key stops it\n"
                                             "The stutter follows the host tempo; without a host timeline it runs on a free grid at 120 BPM  \xc2\xb7  Pitch Glide moves the repeats up or down over all repeats\n"
                                             "Logic AU does not send MIDI to audio effects (VST3 and standalone only)"));
        tips->setFont (font (11.0f));
        tips->setColour (juce::Label::textColourId, col::dim);
        tips->setJustificationType (juce::Justification::topLeft);
        tips->setBounds (14, 24, 944, 58);
        tweak.addAndMakeVisible (tips);
        tipsOwner.reset (tips);
    }

    juce::String subtitle() const override { return "Spectral hold and beat-synced stutter"; }

    void paintFace (juce::Graphics& g) override
    {
        juce::ColourGradient grad (juce::Colour (0xff1c2430), 0.0f, 0.0f, juce::Colour (0xff0b0e13), (float) getWidth(), (float) getHeight(), false);
        g.setGradientFill (grad);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 14.0f);
    }

    void paintOverlay (juce::Graphics& g) override
    {
        groupBox (g, { 40, 96, 440, 270 }, "FREEZE");
        groupBox (g, { 500, 96, 460, 270 }, "STUTTER");
        g.setColour (col::dim);
        g.setFont (font (9.0f, true));
        g.drawText ("NOTE", 520, 156, 60, 12, juce::Justification::left);
    }

private:
    static juce::String stateText (ProTunezFXToysProcessor& p)
    {
        const float e = p.getFreezeEnvelope();
        if (params::getb (p.apvts, "freeze_on")) return e < 0.999f ? "FADING IN" : "FROZEN";
        return e > 0.001f ? "RELEASING" : "LIVE";
    }

    SpectrumDisplay spectrum;
    RepeatRow steps;
    Led stateLed;
    std::unique_ptr<FreezeButton> button;
    std::unique_ptr<juce::Label> tipsOwner;
};

std::unique_ptr<EffectView> makeFreezeView (ProTunezFXToysProcessor& p) { return std::make_unique<FreezeView> (p); }
} // namespace ptfx::ui
