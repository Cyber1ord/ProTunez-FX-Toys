// Tune Graph editor (v0.6 Tasks 9-10): the note blocks of a tracked take on the host timeline, drawn over a piano-roll pitch axis.
// Drag a block up or down to retarget it (whole semitones; Shift = cents), double-click to split, JOIN, SNAP ALL, UNDO / REDO (32 steps),
// per-note Speed and Keep vibrato. TRACK starts and stops capturing the sung pitch while the host plays.
// DRAW draws the pitch curve freehand with the mouse (5 ms grid, 1 cent; SNAP rounds to semitones, Shift inverts it); a drawn curve
// overrides the blocks inside its span. ERASE removes drawn curve under a drag. Strokes and erases share the 32-step undo with block edits.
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

    enum class Tool { select, draw, erase };
    void setTool (Tool t);
    Tool tool() const { return currentTool; }
    /** SPLIT mode: a click on a block cuts it there. Choosing DRAW or ERASE turns it off. */
    void setSplitMode (bool on);
    bool splitModeOn() const { return splitMode; }
    /** SNAP for DRAW: strokes round to whole semitones (Shift while drawing inverts it). */
    void setSnap (bool b);
    bool snap() const { return snapOn; }
    float midiAtY (float y) const;
    float xOfHost (std::int64_t host) const;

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
    bool splitMode = false, snapOn = false;
    Tool currentTool = Tool::select;
    std::vector<StrokePoint> stroke;       // the stroke being drawn
    std::int64_t eraseA = 0, eraseB = 0;   // the host range being erased
    bool shiftAtEnd = false;
    juce::TextButton drawBtn { "DRAW" }, eraseBtn { "ERASE" }, snapDrawBtn { "SNAP" };
    bool updatingSliders = false;
    juce::uint32 lastCommitMs = 0;
};
} // namespace ptfx::ui
