#include "TuneGraphView.h"
#include <algorithm>
#include <cmath>

namespace ptfx::ui
{
namespace
{
constexpr int kStrip = 56, kLeft = 36, kBottom = 16;

juce::String noteLabel (float midi)
{
    static const char* n[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    const int m = (int) std::lround (midi);
    const int cents = (int) std::lround ((midi - (float) m) * 100.0f);
    auto s = juce::String (n[((m % 12) + 12) % 12]) + juce::String (m / 12 - 1);
    if (cents != 0) s += (cents > 0 ? " +" : " ") + juce::String (cents) + "c";
    return s;
}
} // namespace

TuneGraphView::TuneGraphView (ProTunezFXToysProcessor& p) : proc (p)
{
    const auto accentCol = accent (EffectId::tune);
    for (auto* b : { &trackBtn, &splitBtn, &drawBtn, &eraseBtn, &snapDrawBtn, &joinBtn, &snapBtn, &undoBtn, &redoBtn, &fitBtn })
    {
        addAndMakeVisible (*b);
        b->setColour (juce::TextButton::buttonOnColourId, accentCol);
    }
    splitBtn.setClickingTogglesState (true);
    for (auto* b : { &drawBtn, &eraseBtn, &snapDrawBtn }) b->setClickingTogglesState (true);
    drawBtn.setTooltip ("Draw the pitch curve freehand");
    eraseBtn.setTooltip ("Erase drawn curve");
    snapDrawBtn.setTooltip ("Round drawn pitch to whole semitones (Shift while drawing inverts)");
    drawBtn.onClick = [this] { setTool (drawBtn.getToggleState() ? Tool::draw : Tool::select); };
    eraseBtn.onClick = [this] { setTool (eraseBtn.getToggleState() ? Tool::erase : Tool::select); };
    snapDrawBtn.onClick = [this] { snapOn = snapDrawBtn.getToggleState(); };
    trackBtn.onClick = [this] { toggleTracking(); };
    splitBtn.onClick = [this] { splitMode = splitBtn.getToggleState(); if (splitMode) setTool (Tool::select); };
    joinBtn.onClick = [this] { joinSelected(); };
    snapBtn.onClick = [this] { snapAll(); };
    undoBtn.onClick = [this] { undo(); };
    redoBtn.onClick = [this] { redo(); };
    fitBtn.onClick = [this] { fitToNotes(); repaint(); };

    for (auto* s : { &speedSlider, &keepSlider })
    {
        addAndMakeVisible (*s);
        s->setSliderStyle (juce::Slider::LinearHorizontal);
        s->setTextBoxStyle (juce::Slider::TextBoxRight, false, 52, 18);
        s->setColour (juce::Slider::thumbColourId, accentCol);
        s->setColour (juce::Slider::trackColourId, accentCol.withAlpha (0.5f));
    }
    speedSlider.setRange (0.0, 500.0, 1.0);
    speedSlider.setSkewFactorFromMidPoint (60.0);
    speedSlider.setTextValueSuffix (" ms");
    keepSlider.setRange (0.0, 100.0, 1.0);
    keepSlider.setTextValueSuffix (" %");
    for (auto* l : { &speedLabel, &keepLabel })
    {
        addAndMakeVisible (*l);
        l->setFont (font (9.0f, true));
        l->setColour (juce::Label::textColourId, col::dim);
    }
    speedLabel.setText ("SPEED", juce::dontSendNotification);
    keepLabel.setText ("KEEP VIB.", juce::dontSendNotification);
    speedSlider.onDragStart = [this] { editor.beginEdit(); };
    keepSlider.onDragStart = [this] { editor.beginEdit(); };
    speedSlider.onValueChange = [this] { if (! updatingSliders && sel >= 0) { editor.setSpeed (sel, (float) speedSlider.getValue()); commit(); } };
    keepSlider.onValueChange = [this] { if (! updatingSliders && sel >= 0) { editor.setKeep (sel, (float) keepSlider.getValue() * 0.01f); commit(); } };

    reloadFromPlugin();
    startTimerHz (15);
}

TuneGraphView::~TuneGraphView() { stopTimer(); }

juce::String TuneGraphView::message() const
{
    if (proc.isStandalone())
        return "Graph mode needs the host timeline, which the standalone app does not have. Load the plug-in in a host (VST3 or AU) to use it; Auto is used here.";
    return proc.getGraphMessage();
}

void TuneGraphView::reloadFromPlugin()
{
    editor.load (proc.getGraphNotes(), proc.getGraphCurves());
    seenVersion = proc.graphVersion();
    sel = -1;
    fitToNotes();
    updateSliders();
}

void TuneGraphView::commit()
{
    proc.setGraph (editor.notes(), editor.curves());
    seenVersion = proc.graphVersion();
}

void TuneGraphView::select (int i)
{
    sel = (i >= 0 && i < (int) editor.notes().size()) ? i : -1;
    updateSliders();
    repaint();
}

void TuneGraphView::setTool (Tool t)
{
    currentTool = t;
    if (t != Tool::select) { splitMode = false; splitBtn.setToggleState (false, juce::dontSendNotification); }
    drawBtn.setToggleState (t == Tool::draw, juce::dontSendNotification);
    eraseBtn.setToggleState (t == Tool::erase, juce::dontSendNotification);
    stroke.clear();
    repaint();
}

void TuneGraphView::setSplitMode (bool on)
{
    if (on) setTool (Tool::select);
    splitMode = on;
    splitBtn.setToggleState (on, juce::dontSendNotification);
}

void TuneGraphView::setSnap (bool b)
{
    snapOn = b;
    snapDrawBtn.setToggleState (b, juce::dontSendNotification);
}

float TuneGraphView::midiAtY (float y) const { return lowMidi + (plot().getBottom() - y) / pixelsPerSemitone(); }

void TuneGraphView::updateSliders()
{
    updatingSliders = true;
    const bool on = sel >= 0 && sel < (int) editor.notes().size();
    speedSlider.setEnabled (on);
    keepSlider.setEnabled (on);
    if (on)
    {
        speedSlider.setValue (editor.notes()[(size_t) sel].speedMs, juce::dontSendNotification);
        keepSlider.setValue (editor.notes()[(size_t) sel].keepVibrato * 100.0f, juce::dontSendNotification);
    }
    updatingSliders = false;
}

juce::Rectangle<float> TuneGraphView::plot() const
{
    return juce::Rectangle<float> ((float) kLeft, (float) kStrip + 4.0f, (float) getWidth() - (float) kLeft - 6.0f, (float) getHeight() - (float) kStrip - 4.0f - (float) kBottom);
}

float TuneGraphView::pixelsPerSemitone() const { return plot().getHeight() / std::max (1.0f, highMidi - lowMidi); }
float TuneGraphView::yOfMidi (float midi) const { return plot().getBottom() - (midi - lowMidi) * pixelsPerSemitone(); }
float TuneGraphView::xOfHost (std::int64_t host) const { return plot().getX() + (float) ((double) (host - viewStart) / viewSamples * (double) plot().getWidth()); }
std::int64_t TuneGraphView::hostAtX (float x) const { return viewStart + (std::int64_t) std::llround ((double) (x - plot().getX()) / (double) plot().getWidth() * viewSamples); }

juce::Rectangle<float> TuneGraphView::blockBounds (int i) const
{
    if (i < 0 || i >= (int) editor.notes().size()) return {};
    const auto& n = editor.notes()[(size_t) i];
    const float h = std::max (8.0f, pixelsPerSemitone() * 0.9f), x0 = xOfHost (n.start), x1 = xOfHost (n.end);
    return { x0, yOfMidi (n.targetMidi) - 0.5f * h, std::max (2.0f, x1 - x0), h };
}

int TuneGraphView::hit (juce::Point<float> pt) const
{
    for (int i = (int) editor.notes().size() - 1; i >= 0; --i)
        if (blockBounds (i).contains (pt)) return i;
    return -1;
}

void TuneGraphView::fitToNotes()
{
    const auto& v = editor.notes();
    if (v.empty() && ! editor.curves().empty())
    {
        std::int64_t a = editor.curves().front().start, b = editor.curves().back().end();
        float lo = 127.0f, hi = 0.0f;
        for (const auto& c : editor.curves())
            for (float m : c.midi) { lo = std::min (lo, m); hi = std::max (hi, m); }
        const double pad = std::max (2000.0, 0.03 * (double) (b - a));
        viewStart = a - (std::int64_t) pad;
        viewSamples = (double) (b - a) + 2.0 * pad;
        const float span = std::max (14.0f, hi - lo + 6.0f), mid = 0.5f * (hi + lo);
        lowMidi = mid - 0.5f * span;
        highMidi = mid + 0.5f * span;
        return;
    }
    if (v.empty())
    {
        viewStart = 0;
        viewSamples = 48000.0 * 10.0;
        lowMidi = 48.0f;
        highMidi = 72.0f;
        return;
    }
    std::int64_t a = v.front().start, b = v.front().end;
    float lo = 127.0f, hi = 0.0f;
    for (const auto& n : v)
    {
        a = std::min (a, n.start);
        b = std::max (b, n.end);
        lo = std::min ({ lo, n.targetMidi, n.detectedMidi });
        hi = std::max ({ hi, n.targetMidi, n.detectedMidi });
    }
    const double pad = std::max (2000.0, 0.03 * (double) (b - a));
    viewStart = a - (std::int64_t) pad;
    viewSamples = (double) (b - a) + 2.0 * pad;
    const float span = std::max (14.0f, hi - lo + 6.0f), mid = 0.5f * (hi + lo);
    lowMidi = mid - 0.5f * span;
    highMidi = mid + 0.5f * span;
}

bool TuneGraphView::splitAt (std::int64_t host)
{
    if (! editor.split (host)) return false;
    commit();
    updateSliders();
    repaint();
    return true;
}

bool TuneGraphView::joinSelected()
{
    if (! editor.join (sel)) return false;
    commit();
    updateSliders();
    repaint();
    return true;
}

void TuneGraphView::snapAll()
{
    const auto key = params::geti (proc.apvts, "tune_key");
    const auto scale = (ptfx::Tune::Scale) std::clamp (params::geti (proc.apvts, "tune_scale"), 0, ptfx::Tune::kNumScales - 1);
    unsigned mask = 0;
    for (int i = 0; i < 12; ++i)
        if (params::getb (proc.apvts, ("tune_n" + std::to_string (i)).c_str())) mask |= 1u << i;
    editor.snapAll (ptfx::Tune::scaleMask (key, scale, (std::uint16_t) mask));
    commit();
    repaint();
}

bool TuneGraphView::undo()
{
    if (! editor.undo()) return false;
    sel = std::min (sel, (int) editor.notes().size() - 1);
    commit();
    updateSliders();
    repaint();
    return true;
}

bool TuneGraphView::redo()
{
    if (! editor.redo()) return false;
    sel = std::min (sel, (int) editor.notes().size() - 1);
    commit();
    updateSliders();
    repaint();
    return true;
}

void TuneGraphView::toggleTracking()
{
    if (! graphEnabled()) return;
    if (proc.isGraphTracking()) proc.stopGraphTracking();
    else proc.startGraphTracking();
    reloadIfChanged();
    repaint();
}

void TuneGraphView::reloadIfChanged()
{
    if (proc.graphVersion() != seenVersion) reloadFromPlugin();
}

void TuneGraphView::timerCallback()
{
    if (proc.isGraphTracking()) proc.drainGraphCapture();
    reloadIfChanged();
    const bool t = proc.isGraphTracking();
    trackBtn.setButtonText (t ? "STOP" : "TRACK");
    trackBtn.setToggleState (t, juce::dontSendNotification);
    trackBtn.setEnabled (graphEnabled());
    undoBtn.setEnabled (editor.canUndo());
    redoBtn.setEnabled (editor.canRedo());
    repaint();
}

void TuneGraphView::resized()
{
    int x = 4;
    for (auto* b : { &trackBtn, &splitBtn, &drawBtn, &eraseBtn, &snapDrawBtn, &joinBtn, &snapBtn, &undoBtn, &redoBtn, &fitBtn })
    {
        const int w = b == &snapBtn ? 64 : (b == &trackBtn || b == &eraseBtn ? 56 : 46);
        b->setBounds (x, 3, w, 24);
        x += w + 4;
    }
    const int half = (getWidth() - 8) / 2;
    speedLabel.setBounds (4, 29, 44, 22);
    speedSlider.setBounds (48, 30, half - 56, 20);
    keepLabel.setBounds (half + 8, 29, 84, 22);
    keepSlider.setBounds (half + 94, 30, half - 98, 20);
}

void TuneGraphView::paint (juce::Graphics& g)
{
    const auto c = accent (EffectId::tune);
    const auto pl = plot();
    g.setColour (juce::Colour (0xff0b0a07));
    g.fillRoundedRectangle (pl.expanded (0.0f, 2.0f), 6.0f);
    g.saveState();
    g.reduceClipRegion (pl.toNearestInt());
    // piano-roll rows
    g.setFont (font (9.0f));
    const float pps = pixelsPerSemitone();
    for (int m = (int) std::floor (lowMidi) - 1; m <= (int) std::ceil (highMidi) + 1; ++m)
    {
        const int pc = ((m % 12) + 12) % 12;
        const bool black = pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
        const float y = yOfMidi ((float) m);
        if (black) { g.setColour (juce::Colour (0x12ffffff)); g.fillRect (pl.getX(), y - 0.5f * pps, pl.getWidth(), pps); }
        g.setColour (pc == 0 ? juce::Colour (0x40ffffff) : juce::Colour (0x14ffffff));
        g.drawHorizontalLine ((int) y, pl.getX(), pl.getRight());
    }
    // time grid: whole seconds of host time
    const double sr = std::max (1.0, proc.getSessionRate());
    const double secPerPx = viewSamples / sr / (double) pl.getWidth();
    const double step = secPerPx * 70.0 > 5.0 ? 10.0 : secPerPx * 70.0 > 1.0 ? 5.0 : secPerPx * 70.0 > 0.4 ? 1.0 : 0.25;
    g.setFont (font (9.0f));
    for (double t = std::ceil ((double) viewStart / sr / step) * step; t * sr < (double) viewStart + viewSamples; t += step)
    {
        const float x = xOfHost ((std::int64_t) std::llround (t * sr));
        g.setColour (juce::Colour (0x14ffffff));
        g.drawVerticalLine ((int) x, pl.getY(), pl.getBottom());
    }
    // blocks
    for (int i = 0; i < (int) editor.notes().size(); ++i)
    {
        const auto& n = editor.notes()[(size_t) i];
        const auto r = blockBounds (i);
        if (r.getRight() < pl.getX() || r.getX() > pl.getRight()) continue;
        if (std::fabs (n.targetMidi - n.detectedMidi) > 0.005f)
        {
            const float y = yOfMidi (n.detectedMidi);
            g.setColour (col::dim.withAlpha (0.8f));
            g.fillRect (r.getX(), y - 1.0f, r.getWidth(), 2.0f);
            g.setColour (c.withAlpha (0.35f));
            g.drawLine (r.getCentreX(), y, r.getCentreX(), r.getCentreY(), 1.0f);
        }
        g.setColour (c.withAlpha (i == sel ? 0.95f : 0.7f));
        g.fillRoundedRectangle (r, 3.0f);
        g.setColour (i == sel ? juce::Colours::white : c.brighter (0.3f));
        g.drawRoundedRectangle (r, 3.0f, i == sel ? 2.0f : 1.0f);
        if (r.getWidth() > 34.0f)
        {
            g.setColour (juce::Colour (0xff1a1405));
            g.setFont (font (10.0f, true));
            g.drawText (noteLabel (n.targetMidi), r.toNearestInt(), juce::Justification::centred);
        }
    }
    // drawn curves (they override the blocks inside their span), the stroke being drawn and the range being erased
    {
        const double hostL = (double) viewStart, hostR = (double) viewStart + viewSamples;
        for (const auto& cv : editor.curves())
        {
            if ((double) cv.end() < hostL || (double) cv.start > hostR) continue;
            const std::int64_t n = (std::int64_t) cv.midi.size();
            std::int64_t i0 = std::max<std::int64_t> (0, (std::int64_t) ((hostL - (double) cv.start) / cv.stepSamples) - 1);
            std::int64_t i1 = std::min<std::int64_t> (n - 1, (std::int64_t) ((hostR - (double) cv.start) / cv.stepSamples) + 1);
            const double perPx = viewSamples / (double) std::max (1.0f, pl.getWidth());
            const std::int64_t stride = std::max<std::int64_t> (1, (std::int64_t) (perPx / cv.stepSamples));
            juce::Path path;
            bool started = false;
            for (std::int64_t i = i0; i <= i1; i += stride)
            {
                const float x = xOfHost (cv.start + i * cv.stepSamples), y = yOfMidi (cv.midi[(size_t) i]);
                if (! started) { path.startNewSubPath (x, y); started = true; }
                else path.lineTo (x, y);
            }
            g.setColour (juce::Colours::white.withAlpha (0.9f));
            g.strokePath (path, juce::PathStrokeType (3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            g.setColour (c.brighter (0.2f));
            g.strokePath (path, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
        if (stroke.size() > 1)
        {
            juce::Path path;
            for (size_t i = 0; i < stroke.size(); ++i)
            {
                const float x = xOfHost (stroke[i].host), y = yOfMidi (stroke[i].midi);
                if (i == 0) path.startNewSubPath (x, y); else path.lineTo (x, y);
            }
            g.setColour (juce::Colours::white.withAlpha (0.8f));
            g.strokePath (path, juce::PathStrokeType (2.0f));
        }
        if (currentTool == Tool::erase && eraseA != eraseB)
        {
            const float xa = xOfHost (std::min (eraseA, eraseB)), xb = xOfHost (std::max (eraseA, eraseB));
            g.setColour (col::brand.withAlpha (0.25f));
            g.fillRect (xa, pl.getY(), xb - xa, pl.getHeight());
        }
    }
    g.restoreState();
    // pitch labels
    g.setColour (col::dim);
    g.setFont (font (9.0f));
    for (int m = (int) std::ceil (lowMidi); m <= (int) std::floor (highMidi); ++m)
        if (m % 12 == 0 || pps > 12.0f) g.drawText (noteLabel ((float) m), 0, (int) yOfMidi ((float) m) - 6, kLeft - 3, 12, juce::Justification::centredRight);
    // time labels
    for (double t = std::ceil ((double) viewStart / sr / step) * step; t * sr < (double) viewStart + viewSamples; t += step)
        g.drawText (juce::String (t, step < 1.0 ? 2 : 0) + " s", (int) xOfHost ((std::int64_t) std::llround (t * sr)) + 2, (int) pl.getBottom() + 3, 60, 11, juce::Justification::centredLeft);

    if (editor.notes().empty() && editor.curves().empty() && graphEnabled())
    {
        g.setColour (col::text.withAlpha (0.8f));
        g.setFont (font (13.0f));
        g.drawFittedText (u8 ("No notes yet. Press TRACK, play the host over the vocal, then STOP.\nDrag a block to retune it  \xc2\xb7  double-click to split  \xc2\xb7  JOIN, SNAP ALL, UNDO  \xc2\xb7  or DRAW the pitch curve by hand."),
                          pl.toNearestInt().reduced (20), juce::Justification::centred, 3);
    }
    const auto msg = message();
    if (msg.isNotEmpty())
    {
        auto band = pl.toNearestInt().removeFromBottom (30).reduced (4, 2);
        g.setColour (juce::Colour (0xe0000000));
        g.fillRoundedRectangle (band.toFloat(), 4.0f);
        g.setColour (graphEnabled() ? c : col::brand);
        g.setFont (font (11.0f));
        g.drawFittedText (msg, band.reduced (6, 0), juce::Justification::centredLeft, 2);
    }
}

void TuneGraphView::mouseDown (const juce::MouseEvent& e)
{
    dragIndex = -1;
    dragged = false;
    if (! graphEnabled()) return;
    if (currentTool == Tool::draw)
    {
        stroke.clear();
        stroke.push_back ({ std::max<std::int64_t> (0, hostAtX (e.position.x)), midiAtY (e.position.y) });
        return;
    }
    if (currentTool == Tool::erase)
    {
        eraseA = eraseB = hostAtX (e.position.x);
        return;
    }
    const int i = hit (e.position);
    select (i);
    if (i < 0) return;
    if (splitMode) { splitAt (hostAtX (e.position.x)); return; }
    dragIndex = i;
    dragStartTarget = editor.notes()[(size_t) i].targetMidi;
}

void TuneGraphView::mouseDrag (const juce::MouseEvent& e)
{
    if (currentTool == Tool::draw)
    {
        if (! stroke.empty())
        {
            stroke.push_back ({ std::max<std::int64_t> (0, hostAtX (e.position.x)), midiAtY (e.position.y) });
            repaint();
        }
        return;
    }
    if (currentTool == Tool::erase)
    {
        eraseB = hostAtX (e.position.x);
        repaint();
        return;
    }
    if (dragIndex < 0 || dragIndex >= (int) editor.notes().size()) return;
    const float semis = -(e.position.y - e.mouseDownPosition.y) / std::max (1.0f, pixelsPerSemitone());
    const float wanted = e.mods.isShiftDown() ? dragStartTarget + semis : dragStartTarget + std::round (semis); // Shift: cents; else whole semitones
    const float current = editor.notes()[(size_t) dragIndex].targetMidi;
    if (! dragged && std::fabs (wanted - current) < 0.004f) return;
    if (! dragged) { editor.beginEdit(); dragged = true; }
    editor.setTarget (dragIndex, wanted);
    const auto now = juce::Time::getMillisecondCounter();
    if (now - lastCommitMs > 33) { commit(); lastCommitMs = now; }
    repaint();
}

void TuneGraphView::mouseUp (const juce::MouseEvent& e)
{
    if (currentTool == Tool::draw)
    {
        if (stroke.size() > 1 && graphEnabled())
        {
            const bool snapNow = snapOn != e.mods.isShiftDown(); // Shift inverts SNAP
            const auto c = resampleStroke (stroke.data(), (int) stroke.size(), std::max (1.0, proc.getSessionRate()), snapNow);
            const int before = editor.refusedStrokes();
            if (editor.addStroke (c)) commit();
            else if (editor.refusedStrokes() > before)
                proc.setGraphMessage ("The drawn curve is full (" + juce::String (GraphSnapshot::kMaxCurvePoints) + " points, about 22 minutes). The stroke was not added; erase some curve first.");
        }
        stroke.clear();
        repaint();
        return;
    }
    if (currentTool == Tool::erase)
    {
        if (graphEnabled())
        {
            std::int64_t a = std::min (eraseA, eraseB), b = std::max (eraseA, eraseB);
            if (a == b) { const auto pad = hostAtX (e.position.x + 3.0f) - hostAtX (e.position.x); a -= pad; b += pad; } // a click erases a few pixels
            if (editor.eraseCurves (a, b)) commit();
        }
        eraseA = eraseB = 0;
        repaint();
        return;
    }
    if (dragged) commit();
    dragged = false;
    dragIndex = -1;
    repaint();
}

void TuneGraphView::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (graphEnabled() && currentTool == Tool::select && hit (e.position) >= 0) splitAt (hostAtX (e.position.x));
}

void TuneGraphView::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    const float d = w.deltaY != 0.0f ? w.deltaY : w.deltaX;
    if (e.mods.isCtrlDown() || e.mods.isCommandDown()) // pan pitch
    {
        const float st = d * 6.0f;
        lowMidi += st;
        highMidi += st;
    }
    else if (e.mods.isShiftDown()) viewStart -= (std::int64_t) (d * 0.2 * viewSamples); // pan time
    else
    {
        const auto anchor = hostAtX (e.position.x);
        const double k = std::pow (0.8, (double) d * 4.0); // wheel up zooms in
        const double fx = (double) (e.position.x - plot().getX()) / (double) plot().getWidth();
        viewSamples = std::clamp (viewSamples * k, 4800.0, 48000.0 * 3600.0);
        viewStart = anchor - (std::int64_t) (fx * viewSamples);
    }
    repaint();
}
} // namespace ptfx::ui
