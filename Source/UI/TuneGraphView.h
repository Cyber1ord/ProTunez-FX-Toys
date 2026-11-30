// Tune Graph editor (v0.6 Task 9): the note blocks of a tracked take on the host timeline, drawn over a piano-roll pitch axis.
// Drag a block up or down to retarget it (whole semitones; Shift = cents), double-click to split, JOIN, SNAP ALL, UNDO / REDO (32 steps),
// per-note Speed and Keep vibrato. TRACK starts and stops capturing the sung pitch while the host plays.
#pragma once

#include "../DSP/TuneGraph.h"
#include "../PluginProcessor.h"
#include "../Params/TuneParams.h"
#include "Theme.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace ptfx::ui
{
class TuneGraphView : public juce::Component, private juce::Timer
{
public:
    explicit TuneGraphView (ProTunezFXToysProcessor&);
    ~TuneGraphView() override;

    /** The edited note list (what the audio thread plays). */
    const GraphEditor& model() const { return editor; }
    int selected() const { return sel; }
    void select (int i);
    /** Where block i is drawn (component coordinates), for hit tests. */
    juce::Rectangle<float> blockBounds (int i) const;
    float pixelsPerSemitone() const;
    std::int64_t hostAtX (float x) const;

    bool splitAt (std::int64_t host);
    bool joinSelected();
    void snapAll();
    bool undo();
    bool redo();
    void toggleTracking();
    /** False in the standalone app (there is no host timeline). */
    bool graphEnabled() const { return ! proc.isStandalone(); }
    /** The line shown instead of the graph when it cannot work ("" = none). */
    juce::String message() const;
    /** Fits the time axis to the notes. */
    void fitToNotes();

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

private:
    void timerCallback() override;
    void commit(); // hands the edited list to the plug-in
    void reloadFromPlugin();
    juce::Rectangle<float> plot() const;
    float yOfMidi (float midi) const;
    int hit (juce::Point<float>) const;
    void updateSliders();
    void reloadIfChanged();
    float xOfHost (std::int64_t host) const;

    ProTunezFXToysProcessor& proc;
    GraphEditor editor;
    int sel = -1, dragIndex = -1;
    float dragStartTarget = 0.0f, dragStartY = 0.0f;
    bool dragged = false;
    std::uint64_t seenVersion = 0;
    std::int64_t viewStart = 0;
    double viewSamples = 48000.0 * 10.0;
    float lowMidi = 36.0f, highMidi = 84.0f;
    juce::TextButton trackBtn { "TRACK" }, splitBtn { "SPLIT" }, joinBtn { "JOIN" }, snapBtn { "SNAP ALL" }, undoBtn { "UNDO" }, redoBtn { "REDO" }, fitBtn { "FIT" };
    juce::Slider speedSlider, keepSlider;
    juce::Label speedLabel, keepLabel;
    bool splitMode = false;
    bool updatingSliders = false;
    juce::uint32 lastCommitMs = 0;
};
} // namespace ptfx::ui
