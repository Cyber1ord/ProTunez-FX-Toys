// Space screen (convolution reverb, v0.6 Task 21): the shaped IR as a log-energy picture with a draggable Start marker, the source switch (bundled IR or your own file),
// seven main knobs and a Tweak panel. Declared here so the tests can look at the file text and drive the Start marker.
#pragma once
#include "EffectView.h"

namespace ptfx::ui
{
class IrDisplay;

class SpaceView : public EffectView, private juce::Timer
{
public:
    explicit SpaceView (ProTunezFXToysProcessor&);
    ~SpaceView() override;
    juce::String subtitle() const override { return "Convolution reverb"; }
    void paintFace (juce::Graphics&) override;
    void paintOverlay (juce::Graphics&) override;

    /** What the file readout says: the user file's name, "IR missing: name.wav", "No file chosen", or the bundled IR (with a note if it was rendered in memory). */
    juce::String fileText() const;
    /** True when the readout is a warning (it is drawn red). */
    bool fileTextIsError() const;
    /** The IR display's bounds in this view's coordinates. */
    juce::Rectangle<int> irArea() const;
    /** X of the Start marker in this view's coordinates, and the drag that sets `space_start` (0..500 ms) from an X in the same coordinates. */
    float startMarkerX() const;
    void setStartFromX (float x);
    /** Opens the file chooser for the user's IR (WAV, AIFF, FLAC). */
    void chooseFile();

private:
    void timerCallback() override;
    void resized() override;

    std::unique_ptr<IrDisplay> display;
    std::unique_ptr<juce::Component> fileLed, tips;
    LevelMeters meters;
    Choice* irChoice = nullptr;
    juce::TextButton loadButton { "LOAD..." };
    std::unique_ptr<juce::FileChooser> chooser;
};
} // namespace ptfx::ui
