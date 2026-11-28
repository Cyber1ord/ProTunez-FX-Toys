// Voice Morph screen (like Little AlterBoy): Pitch and Formant knobs, Link, Transpose / Quantize / Robot, Drive, Mix, MIDI.
#include "../Params/MorphParams.h"
#include "EffectView.h"
#include <algorithm>

namespace ptfx::ui
{
namespace
{
juce::String noteName (int midi)
{
    static const char* n[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return juce::String (n[((midi % 12) + 12) % 12]) + juce::String (midi / 12 - 1); // C4 = 60
}

juce::String signedSt (float v)
{
    const float r = std::round (v * 10.0f) / 10.0f;
    return juce::String (r < 0.0f ? "-" : "+") + juce::String (std::abs (r), 1);
}
} // namespace

class MorphView : public EffectView
{
public:
    MorphView (ProTunezFXToysProcessor& p) : EffectView (p, EffectId::morph),
        pitchLed ([&p] { return pitchText (p); }, accent (EffectId::morph), 20.0f),
        formantLed ([&p] { return params::getb (p.apvts, "morph_link") ? juce::String ("LINK") : signedSt (params::get (p.apvts, "morph_formant")); }, accent (EffectId::morph), 20.0f),
        midiLed ([&p] { return midiText (p); }, accent (EffectId::morph), 12.0f)
    {
        knob ("morph_pitch", "", 140, 210, 130).setValueFormatter ([] (float v) { return signedSt (v) + " st"; });
        knob ("morph_formant", "", 380, 210, 130).setValueFormatter ([] (float v) { return signedSt (v) + " st"; });
        toggle ("morph_link", "LINK", 236, 196, 48);

        addAndMakeVisible (pitchLed);
        pitchLed.setBounds (90, 300, 100, 34);
        addAndMakeVisible (formantLed);
        formantLed.setBounds (330, 300, 100, 34);

        segments ("morph_mode", { "TRANSPOSE", "QUANTIZE", "ROBOT" }, 526, 124, 118, true);
        choice ("morph_key", 526, 244, 118);
        choice ("morph_scale", 526, 296, 118);

        knob ("morph_drive", "Drive", 760, 200, 96).setValueFormatter ([] (float v) { return "tube " + juce::String ((int) std::lround (v)) + " %"; });
        knob ("morph_mix", "Mix", 880, 200, 96);
        toggle ("morph_midi", "MIDI CONTROL", 740, 300);
        tweakButton (868, 300, 70);

        tweakHeight = 120;
        auto* tips = new juce::Label ({}, u8 ("MIDI CONTROL: Transpose / Quantize = play intervals from middle C (C4 = no shift)  ·  Robot = the key you hold is the note\n"
                                              "Chords: up to 4 held keys = 4 voices  \xc2\xb7  Robot + MIDI = vocoder\n"
                                              "Robot: Pitch 0 = C5, one octave above middle C  ·  Link: Formant follows Pitch like a sample speeding up\n"
                                              "Shift-drag fine  ·  double-click reset  ·  right-click exact value  ·  Logic AU does not send MIDI to audio effects (VST3 and standalone only)"));
        tips->setFont (font (12.0f));
        tips->setColour (juce::Label::textColourId, col::dim);
        tips->setJustificationType (juce::Justification::topLeft);
        tips->setBounds (14, 28, 730, 80);
        tweak.addAndMakeVisible (tips);
        tipsOwner.reset (tips);
        tweak.addAndMakeVisible (midiLed);
        midiLed.setBounds (748, 44, 208, 34);
    }

    juce::String subtitle() const override { return "Monophonic voice manipulation"; }

    void paintFace (juce::Graphics& g) override
    {
        juce::ColourGradient grad (juce::Colour (0xff2c0f22), 0.0f, 0.0f, juce::Colour (0xff110810), (float) getWidth(), (float) getHeight(), false);
        grad.addColour (0.5, juce::Colour (0xff1a0b16));
        g.setGradientFill (grad);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 14.0f);
        juce::ColourGradient pink (juce::Colour (0xffff5aa8), 40.0f, 96.0f, juce::Colour (0xffc23b7e), 40.0f, 366.0f, false);
        g.setGradientFill (pink);
        g.fillRoundedRectangle (40.0f, 96.0f, 440.0f, 270.0f, 14.0f);
    }

    void paintOverlay (juce::Graphics& g) override
    {
        const auto dark = juce::Colour (0xff3a0020);
        caption (g, u8 ("PITCH \xc2\xb1" "12"), 100, 110, dark);
        caption (g, "FORMANT", 330, 110, dark);
        groupBox (g, { 510, 96, 150, 270 }, "MODE");
        caption (g, "KEY", 526, 228);
        caption (g, "SCALE", 526, 280);
        g.setColour (col::dim);
        g.setFont (font (10.0f));
        g.drawFittedText ("Key and Scale: Quantize mode", 526, 330, 118, 28, juce::Justification::topLeft, 2);
        groupBox (g, { 690, 96, 255, 270 });
    }

private:
    /** "MIDI notes: C4 E4 G4" (low to high) or a dash when no key is held. */
    static juce::String midiText (ProTunezFXToysProcessor& p)
    {
        auto notes = p.getMorphNotes();
        std::sort (notes.begin(), notes.end());
        juce::String list;
        for (int n : notes)
            if (n >= 0) list += (list.isEmpty() ? "" : " ") + noteName (n);
        return u8 ("MIDI notes: ") + (list.isEmpty() ? u8 ("\xe2\x80\x94") : list);
    }

    static juce::String pitchText (ProTunezFXToysProcessor& p)
    {
        const float pitch = params::get (p.apvts, "morph_pitch");
        if (params::geti (p.apvts, "morph_mode") == 2)
        {
            const int held = p.getMorphNote();
            if (params::getb (p.apvts, "morph_midi") && held >= 0) return noteName (held);
            return noteName (Morph::kRobotRootNote + (int) std::lround (pitch));
        }
        return signedSt (pitch);
    }

    Led pitchLed, formantLed, midiLed;
    std::unique_ptr<juce::Label> tipsOwner;
};

std::unique_ptr<EffectView> makeMorphView (ProTunezFXToysProcessor& p) { return std::make_unique<MorphView> (p); }
} // namespace ptfx::ui
