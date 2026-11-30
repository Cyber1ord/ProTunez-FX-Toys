// Tune screen (pitch correction and harmony): cents meter, correction knobs, four harmony voice strips, Tweak panel.
// AUTO / GRAPH switch: Graph shows the note-block editor (TuneGraphView) in place of the meter and the correction knobs.
#include "../Params/TuneParams.h"
#include "EffectView.h"
#include "TuneGraphView.h"
#include <algorithm>
#include <array>
#include <tuple>

namespace ptfx::ui
{
namespace
{
juce::String noteName (int midi)
{
    static const char* n[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return juce::String (n[((midi % 12) + 12) % 12]) + juce::String (midi / 12 - 1); // C4 = 60
}

juce::String ordinal (int n)
{
    if (n % 100 >= 11 && n % 100 <= 13) return juce::String (n) + "th";
    switch (n % 10) { case 1: return juce::String (n) + "st"; case 2: return juce::String (n) + "nd"; case 3: return juce::String (n) + "rd"; default: return juce::String (n) + "th"; }
}

/** Needle meter, -50..+50 cents: the needle is the sung pitch's deviation from the target, the bar is the correction being applied. */
class CentsMeter : public juce::Component, private juce::Timer
{
public:
    CentsMeter (ProTunezFXToysProcessor& p, juce::Colour c) : proc (p), colour (c) { startTimerHz (30); }

    void paint (juce::Graphics& g) override
    {
        const auto b = getLocalBounds().toFloat();
        const float cx = b.getCentreX(), cy = b.getBottom() - 8.0f, r = std::min (b.getWidth() * 0.5f - 10.0f, b.getHeight() - 22.0f);
        const float a0 = -juce::MathConstants<float>::pi * 0.38f, a1 = juce::MathConstants<float>::pi * 0.38f;
        auto angleOf = [&] (float cents) { return a0 + (a1 - a0) * (juce::jlimit (-50.0f, 50.0f, cents) + 50.0f) / 100.0f; };
        juce::Path arc;
        arc.addCentredArc (cx, cy, r, r, 0.0f, a0, a1, true);
        g.setColour (col::edge);
        g.strokePath (arc, juce::PathStrokeType (3.0f));
        g.setFont (font (10.0f));
        for (int c = -50; c <= 50; c += 25)
        {
            const float a = angleOf ((float) c);
            const float s = std::sin (a), co = -std::cos (a);
            g.setColour (c == 0 ? colour : col::dim);
            g.drawLine (cx + s * (r - 6.0f), cy + co * (r - 6.0f), cx + s * (r + 6.0f), cy + co * (r + 6.0f), c == 0 ? 2.0f : 1.0f);
        }
        if (target >= 0)
        {
            juce::Path bar;
            bar.addCentredArc (cx, cy, r - 12.0f, r - 12.0f, 0.0f, angleOf (0.0f), angleOf (-cents), true);
            g.setColour (colour.withAlpha (0.55f));
            g.strokePath (bar, juce::PathStrokeType (6.0f));
            const float a = angleOf (cents);
            g.setColour (col::text);
            g.drawLine (cx, cy, cx + std::sin (a) * (r - 2.0f), cy - std::cos (a) * (r - 2.0f), 2.5f);
        }
        g.setColour (col::dim);
        g.drawText ("-50", (int) (cx - r) - 8, (int) cy - 4, 36, 14, juce::Justification::centred);
        g.drawText ("+50", (int) (cx + r) - 28, (int) cy - 4, 36, 14, juce::Justification::centred);
        g.fillEllipse (cx - 4.0f, cy - 4.0f, 8.0f, 8.0f);
    }

private:
    void timerCallback() override
    {
        const auto m = proc.getTuneMeter();
        if (m.target != target || std::abs (m.cents - cents) > 0.3f) { target = m.target; cents = m.cents; repaint(); }
    }
    ProTunezFXToysProcessor& proc;
    juce::Colour colour;
    int target = -1;
    float cents = 0.0f;
};
} // namespace

class TuneView : public EffectView, private juce::Timer
{
public:
    explicit TuneView (ProTunezFXToysProcessor& p) : EffectView (p, EffectId::tune),
        pitchLed ([&p] { return pitchText (p); }, accent (EffectId::tune), 20.0f),
        heldLed ([&p] { return heldText (p); }, accent (EffectId::tune), 12.0f),
        meter (p, accent (EffectId::tune))
    {
        modeSeg = &segments ("tune_mode", { "AUTO", "GRAPH" }, 40, 68, 80);
        modeSeg->onChange = [this] (int) { updateMode(); };
        toggle ("tune_correct", "CORRECT", 210, 68, 90);
        tweakButton (880, 68, 70);

        addAndMakeVisible (meter);
        meter.setBounds (56, 122, 268, 120);
        addAndMakeVisible (pitchLed);
        pitchLed.setBounds (60, 250, 260, 34);
        keyBox = &choice ("tune_key", 60, 300, 110);
        scaleBox = &choice ("tune_scale", 180, 300, 140);

        knobs[0] = &knob ("tune_speed", "Speed", 420, 170, 96);
        knobs[0]->setValueFormatter ([] (float v) { return juce::String ((int) std::lround (v)) + " ms"; });
        knobs[1] = &knob ("tune_natural", "Natural", 550, 170, 96);
        knobs[2] = &knob ("tune_tol", "Tolerance", 420, 288, 72);
        knobs[2]->setValueFormatter ([] (float v) { return juce::String ((int) std::lround (v)) + u8 (" \xc2\xa2"); });
        knobs[3] = &knob ("tune_throat", "Throat", 550, 288, 84);
        knobs[3]->setValueFormatter ([] (float v) { return juce::String (v, 1) + " %"; });
        graph = std::make_unique<TuneGraphView> (p);
        addChildComponent (*graph);
        graph->setBounds (46, 112, 568, 198);

        segments ("tune_hsource", { "SCALE", "CHORD", "NOTES", "FIXED" }, 652, 104, 72);
        for (int k = 0; k < 4; ++k)
        {
            const int x = 652 + k * 74;
            const juce::String n = "tune_h" + juce::String (k + 1) + "_";
            toggle (n + "on", "VOICE " + juce::String (k + 1), x, 136, 68).setSize (68, 24);
            auto* led = leds.add (new Led ([this, k] { return intervalText (k); }, accent (EffectId::tune), 14.0f));
            addAndMakeVisible (led);
            led->setBounds (x, 162, 68, 26);
            for (int dir = -1; dir <= 1; dir += 2)
            {
                auto* b = arrows.add (new juce::TextButton (dir > 0 ? u8 ("\xe2\x96\xb2") : u8 ("\xe2\x96\xbc")));
                addAndMakeVisible (b);
                b->setBounds (dir > 0 ? x : x + 36, 190, 32, 20);
                b->onClick = [this, n, dir] { stepInterval (n + "int", dir); };
            }
            knob (n + "level", "", x + 34, 238, 34);
            knob (n + "pan", "", x + 34, 280, 28);
        }
        knob ("tune_hvary", "", 700, 332, 34);
        knob ("tune_lead", "", 790, 332, 34);
        knob ("tune_mix", "", 880, 332, 34);

        updateMode();
        startTimerHz (10);
        tweakHeight = 170;
        for (int i = 0; i < 12; ++i)
            toggle ("tune_n" + juce::String (i), noteName (60 + i).dropLastCharacters (1), 14 + i * 40, 36, 38, &tweak);
        choice ("tune_croot", 14, 92, 70, 26, &tweak);
        choice ("tune_cqual", 92, 92, 100, 26, &tweak);
        toggle ("tune_midi", "MIDI TARGET", 14, 130, 130, &tweak);
        tweak.addAndMakeVisible (heldLed);
        heldLed.setBounds (156, 126, 230, 34);
        for (int k = 0; k < 4; ++k)
            knob ("tune_h" + juce::String (k + 1) + "_throat", "V" + juce::String (k + 1) + " Throat", 560 + k * 100, 60, 40, &tweak)
                .setValueFormatter ([] (float v) { return juce::String (v, 1) + " %"; });
        auto* tips = new juce::Label ({}, u8 ("MIDI TARGET: a held key is the lead's target  \xc2\xb7  Notes and Chord sources take the held keys\n"
                                              "Consonants come from the lead only  \xc2\xb7  Custom scale: the note keys above (key is ignored)\n"
                                              "Logic AU does not send MIDI to audio effects (VST3 and standalone only)"));
        tips->setFont (font (11.0f));
        tips->setColour (juce::Label::textColourId, col::dim);
        tips->setJustificationType (juce::Justification::topLeft);
        tips->setBounds (400, 122, 560, 44);
        tweak.addAndMakeVisible (tips);
        tipsOwner.reset (tips);
        for (auto [text, x, y] : { std::tuple<const char*, int, int> { "CUSTOM SCALE NOTES", 14, 22 }, { "CHORD ROOT / QUALITY (no keys held)", 14, 76 } })
        {
            auto* l = labels.add (new juce::Label ({}, text));
            l->setFont (font (10.0f));
            l->setColour (juce::Label::textColourId, col::dim);
            l->setBounds (x, y, 300, 14);
            tweak.addAndMakeVisible (l);
        }
    }

    juce::String subtitle() const override { return "Pitch correction and harmony"; }

    void paintFace (juce::Graphics& g) override
    {
        juce::ColourGradient grad (juce::Colour (0xff2a2208), 0.0f, 0.0f, juce::Colour (0xff100e08), (float) getWidth(), (float) getHeight(), false);
        g.setGradientFill (grad);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 14.0f);
    }

    void paintOverlay (juce::Graphics& g) override
    {
        if (graphMode) groupBox (g, { 40, 96, 580, 270 });
        else
        {
            groupBox (g, { 40, 96, 300, 270 }, "PITCH");
            groupBox (g, { 360, 96, 260, 270 }, "CORRECTION");
        }
        groupBox (g, { 640, 96, 320, 270 }, "HARMONY");
        g.setFont (font (9.0f, true));
        g.setColour (col::dim);
        for (int k = 0; k < 4; ++k)
        {
            const int x = 652 + k * 74;
            g.drawText ("LEVEL", x, 256, 68, 11, juce::Justification::centred);
            g.drawText ("PAN", x, 295, 68, 11, juce::Justification::centred);
        }
        g.drawText ("VARIATION", 665, 352, 70, 11, juce::Justification::centred);
        g.drawText ("LEAD", 755, 352, 70, 11, juce::Justification::centred);
        g.drawText ("MIX", 845, 352, 70, 11, juce::Justification::centred);
    }

private:
    /** AUTO shows the meter and the correction knobs; GRAPH shows the note-block editor, with Key / Scale (for SNAP ALL) and Throat kept. */
    void updateMode()
    {
        const bool g = params::geti (state, "tune_mode") == 1;
        if (g == graphMode && applied) return;
        graphMode = g;
        applied = true;
        graph->setVisible (g);
        meter.setVisible (! g);
        pitchLed.setVisible (! g);
        knobs[0]->setVisible (! g);
        knobs[1]->setVisible (! g);
        knobs[2]->setVisible (! g);
        keyBox->setBounds (60, g ? 322 : 300, 110, 26);
        scaleBox->setBounds (180, g ? 322 : 300, 140, 26);
        if (g) knobs[3]->place (570, 320, 28);
        else knobs[3]->place (550, 288, 84);
        modeSeg->setEnabled (! proc.isStandalone());
        repaint();
    }
    void timerCallback() override { updateMode(); }

    void stepInterval (const juce::String& id, int dir)
    {
        if (auto* p = state.getParameter (id))
        {
            gestureStart (state);
            const float cur = p->convertFrom0to1 (p->getValue());
            p->setValueNotifyingHost (p->convertTo0to1 (cur + (float) dir));
        }
    }

    juce::String intervalText (int k) const
    {
        const int iv = params::geti (state, ("tune_h" + std::to_string (k + 1) + "_int").c_str());
        switch (params::geti (state, "tune_hsource"))
        {
            case 0: // Scale: scale steps as a degree
                if (iv == 0) return u8 ("unison");
                return ordinal (std::abs (iv) + 1) + (iv > 0 ? u8 (" \xe2\x86\x91") : u8 (" \xe2\x86\x93"));
            case 1: // Chord: chord-tone position, clamped +-4
            {
                const int pos = std::clamp (iv, -4, 4);
                return noteName (60 + params::geti (state, "tune_croot")).dropLastCharacters (1) + (pos >= 0 ? "+" : "") + juce::String (pos);
            }
            case 2: // Notes: the k-th held key, low to high
            {
                auto held = proc.getMorphNotes();
                std::sort (held.begin(), held.end());
                std::array<int, 4> keys {};
                int n = 0;
                for (int h : held) if (h >= 0) keys[(size_t) n++] = h;
                return k < n ? noteName (keys[(size_t) k]) : juce::String (u8 ("\xe2\x80\x94"));
            }
            default: return (iv >= 0 ? "+" : "") + juce::String (iv) + " st";
        }
    }

    static juce::String heldText (ProTunezFXToysProcessor& p)
    {
        auto notes = p.getMorphNotes();
        std::sort (notes.begin(), notes.end());
        juce::String list;
        for (int n : notes)
            if (n >= 0) list += (list.isEmpty() ? "" : " ") + noteName (n);
        return u8 ("held keys: ") + (list.isEmpty() ? u8 ("\xe2\x80\x94") : list);
    }

    static juce::String pitchText (ProTunezFXToysProcessor& p)
    {
        const auto m = p.getTuneMeter();
        if (m.target < 0) return u8 ("\xe2\x80\x94");
        const int c = (int) std::lround (m.cents);
        return noteName (m.target) + (c >= 0 ? " +" : " ") + juce::String (c) + u8 ("\xc2\xa2 \xe2\x86\x92 ") + noteName (m.target);
    }

    Led pitchLed, heldLed;
    CentsMeter meter;
    Segments* modeSeg = nullptr;
    Choice *keyBox = nullptr, *scaleBox = nullptr;
    Knob* knobs[4] {};
    std::unique_ptr<TuneGraphView> graph;
    bool graphMode = false, applied = false;
    juce::OwnedArray<Led> leds;
    juce::OwnedArray<juce::Label> labels;
    juce::OwnedArray<juce::TextButton> arrows;
    std::unique_ptr<juce::Label> tipsOwner;
};

std::unique_ptr<EffectView> makeTuneView (ProTunezFXToysProcessor& p) { return std::make_unique<TuneView> (p); }
} // namespace ptfx::ui
