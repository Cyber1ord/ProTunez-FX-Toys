// Space screen (convolution reverb): the IR picture with its Start marker, bundled / file source, seven knobs and a Tweak panel.
#include "SpaceView.h"
#include "../Params/SpaceParams.h"
#include <algorithm>

namespace ptfx::ui
{
namespace
{
constexpr double kMaxStartMs = 500.0;
}

/** The shaped IR as dB against time. The axis is the length of the untrimmed IR (shaped length + the Start it was built with), so dragging Start
    does not rescale the picture. The wet signal starts after the pre-delay (a bracket at the top); the Start marker is the trim point. */
class IrDisplay : public juce::Component, private juce::Timer
{
public:
    IrDisplay (ProTunezFXToysProcessor& p, juce::Colour c) : proc (p), colour (c) { startTimerHz (15); }

    double axisSeconds() const
    {
        const auto& i = proc.getSpaceInfo();
        return i.serial == 0 ? 1.0 : std::max (0.25, i.lengthSec + i.shape.startMs * 0.001);
    }
    float xForMs (double ms) const { return 8.0f + (float) ((getWidth() - 16) * (ms * 0.001 / axisSeconds())); }
    double msForX (float x) const { return (double) (x - 8.0f) / std::max (1, getWidth() - 16) * axisSeconds() * 1000.0; }
    float startX() const { return xForMs ((double) params::get (proc.apvts, "space_start")); }
    void setStart (double ms)
    {
        auto* q = proc.apvts.getParameter ("space_start");
        q->setValueNotifyingHost (q->convertTo0to1 ((float) std::round (std::clamp (ms, 0.0, kMaxStartMs))));
    }

    void paint (juce::Graphics& g) override
    {
        const auto b = getLocalBounds().toFloat();
        g.setColour (col::led);
        g.fillRoundedRectangle (b, 8.0f);
        g.setColour (col::edge);
        g.drawRoundedRectangle (b.reduced (0.5f), 8.0f, 1.0f);
        const float top = 14.0f, bottom = b.getHeight() - 16.0f, h = bottom - top;
        g.setFont (font (9.0f));
        for (int db : { 0, -20, -40, -60 })
        {
            const float y = top + (float) (-db) / 90.0f * h;
            g.setColour (juce::Colours::white.withAlpha (0.06f));
            g.drawHorizontalLine ((int) y, 8.0f, b.getWidth() - 8.0f);
            g.setColour (col::dim);
            g.drawText (juce::String (db) + " dB", 10, (int) y - 11, 44, 10, juce::Justification::left);
        }
        const double T = axisSeconds();
        for (double t = 0.5; t < T; t += (T > 4.0 ? 1.0 : 0.5))
        {
            const float x = xForMs (t * 1000.0);
            g.setColour (juce::Colours::white.withAlpha (0.06f));
            g.drawVerticalLine ((int) x, top, bottom);
            g.setColour (col::dim);
            g.drawText (juce::String (t, 1) + " s", (int) x - 20, (int) b.getHeight() - 14, 40, 12, juce::Justification::centred);
        }
        const auto& info = proc.getSpaceInfo();
        if (info.envDb.empty() || info.serial == 0)
        {
            g.setColour (col::dim);
            g.setFont (font (11.0f));
            g.drawText (proc.getActiveEffect() == EffectId::space ? "loading the impulse response..." : "the impulse response shows here", getLocalBounds(), juce::Justification::centred);
        }
        else
        {
            const float x0 = xForMs (info.shape.startMs), x1 = xForMs (info.shape.startMs + info.lengthSec * 1000.0);
            juce::Path area;
            const int n = (int) info.envDb.size();
            area.startNewSubPath (x0, bottom);
            for (int i = 0; i < n; ++i)
            {
                const float x = x0 + (x1 - x0) * ((float) i + 0.5f) / (float) n;
                const float y = top + juce::jlimit (0.0f, 1.0f, -info.envDb[(size_t) i] / 90.0f) * h;
                area.lineTo (x, y);
            }
            area.lineTo (x1, bottom);
            area.closeSubPath();
            g.setColour (colour.withAlpha (0.28f));
            g.fillPath (area);
            g.setColour (colour);
            g.strokePath (area, juce::PathStrokeType (1.5f));
        }
        // pre-delay: a bracket from the left edge
        const float pre = params::get (proc.apvts, "space_pre");
        if (pre > 0.5f)
        {
            const float px = xForMs ((double) pre);
            g.setColour (juce::Colour (0xffffd23d));
            g.drawHorizontalLine (8, 8.0f, px);
            g.drawVerticalLine ((int) px, 4.0f, 12.0f);
            g.setFont (font (9.0f, true));
            g.drawText ("PRE " + juce::String ((int) std::lround (pre)) + " ms", (int) px + 4, 2, 80, 12, juce::Justification::left);
        }
        // the Start marker
        const float sx = startX();
        g.setColour (juce::Colours::white.withAlpha (dragging ? 1.0f : 0.8f));
        g.drawVerticalLine ((int) sx, top - 4.0f, bottom);
        juce::Path flag;
        flag.addTriangle (sx, bottom, sx + 7.0f, bottom + 6.0f, sx - 7.0f, bottom + 6.0f);
        g.fillPath (flag);
        g.setFont (font (9.0f, true));
        g.drawText ("START " + juce::String ((int) std::lround (params::get (proc.apvts, "space_start"))) + " ms", (int) sx + 6, (int) bottom - 24, 90, 12, juce::Justification::left);
        // the measured decay
        g.setColour (colour);
        g.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::bold)));
        g.drawText (info.rt60 > 0.0 ? "RT " + juce::String (info.rt60, 2) + " s" : juce::String ("RT --"), getWidth() - 120, 4, 112, 16, juce::Justification::right);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (! e.mods.isLeftButtonDown()) return;
        if (e.getNumberOfClicks() > 1) { gestureStart (proc.apvts); setStart (0.0); return; }
        dragging = true;
        gestureStart (proc.apvts);
        proc.apvts.getParameter ("space_start")->beginChangeGesture();
        setStart (msForX (e.position.x));
    }
    void mouseDrag (const juce::MouseEvent& e) override { if (dragging) setStart (msForX (e.position.x)); }
    void mouseUp (const juce::MouseEvent&) override
    {
        if (dragging) proc.apvts.getParameter ("space_start")->endChangeGesture();
        dragging = false;
        repaint();
    }

private:
    void timerCallback() override { repaint(); }
    ProTunezFXToysProcessor& proc;
    juce::Colour colour;
    bool dragging = false;
};

namespace
{
/** The file readout: the user file, a bundled IR's name, or a warning in red. */
class FileLed : public juce::Component, private juce::Timer
{
public:
    FileLed (std::function<juce::String()> t, std::function<bool()> err, juce::Colour c) : text (std::move (t)), isError (std::move (err)), colour (c) { startTimerHz (10); timerCallback(); }
    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (col::led);
        g.fillRoundedRectangle (r, 6.0f);
        g.setColour (shownError ? juce::Colour (0xffff4d4d).withAlpha (0.7f) : col::edge);
        g.drawRoundedRectangle (r, 6.0f, 1.0f);
        g.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 11.0f, juce::Font::plain)));
        g.setColour (shownError ? juce::Colour (0xffff4d4d) : colour);
        g.drawFittedText (shown, getLocalBounds().reduced (8, 2), juce::Justification::centredLeft, 2);
    }

private:
    void timerCallback() override
    {
        const auto t = text();
        const bool e = isError();
        if (t != shown || e != shownError) { shown = t; shownError = e; repaint(); }
    }
    std::function<juce::String()> text;
    std::function<bool()> isError;
    juce::Colour colour;
    juce::String shown;
    bool shownError = false;
};

class TipsBox : public juce::Component
{
public:
    explicit TipsBox (juce::String t) : text (std::move (t)) {}
    void paint (juce::Graphics& g) override
    {
        g.setColour (col::dim);
        g.setFont (font (10.0f));
        g.drawFittedText (text, getLocalBounds(), juce::Justification::topLeft, 9, 1.0f);
    }

private:
    juce::String text;
};
} // namespace

SpaceView::SpaceView (ProTunezFXToysProcessor& p) : EffectView (p, EffectId::space),
    meters ([&p] { return p.inPeak.load(); }, [&p] { return p.outPeak.load(); })
{
    display = std::make_unique<IrDisplay> (p, accentColour());
    addAndMakeVisible (*display);
    display->setBounds (40, 96, 660, 154);

    segments ("space_source", { "BUNDLED", "FILE" }, 720, 100, 116);
    irChoice = &choice ("space_ir", 720, 144, 240, 28);
    addChildComponent (loadButton);
    loadButton.setBounds (720, 144, 240, 28);
    loadButton.onClick = [this] { chooseFile(); };
    fileLed = std::make_unique<FileLed> ([this] { return fileText(); }, [this] { return fileTextIsError(); }, accentColour());
    addAndMakeVisible (*fileLed);
    fileLed->setBounds (720, 184, 240, 34);
    toggle ("space_freeze", "FREEZE", 720, 226, 100);

    const int xs[7] = { 90, 190, 290, 390, 490, 590, 690 };
    const char* ids[7] = { "space_pre", "space_size", "space_decay", "space_damp_lo", "space_damp_hi", "space_width", "space_mix" };
    const char* names[7] = { "Pre-Delay", "Size", "Decay", "Low Damp", "High Damp", "Width", "Mix" };
    for (int i = 0; i < 7; ++i) knob (ids[i], names[i], xs[i], 300, 70);

    addAndMakeVisible (meters);
    meters.setBounds (790, 270, 60, 96);
    tweakButton (880, 334, 70); // above the Tweak panel, so it stays visible when the panel is open

    // Tweak: the controls that are not needed all the time, and the notes about IRs
    tweakHeight = 140;
    knob ("space_start", "Start", 56, 50, 42, &tweak);
    knob ("space_low", "Low Cut", 142, 50, 42, &tweak).setValueFormatter ([] (float v) { return v <= 20.5f ? juce::String ("OFF") : formatValue (v, "Hz"); });
    knob ("space_high", "High Cut", 228, 50, 42, &tweak).setValueFormatter ([] (float v) { return v >= 19900.0f ? juce::String ("OFF") : formatValue (v, "Hz"); });
    knob ("space_duck", "Duck", 314, 50, 42, &tweak);
    knob ("space_in", "Input", 400, 50, 42, &tweak);
    knob ("space_out", "Output", 486, 50, 42, &tweak);
    toggle ("space_reverse", "REVERSE", 14, 106, 100, &tweak);
    tips = std::make_unique<TipsBox> ("Size, Decay, the two Damps, Start and Reverse rebuild the impulse response in the background (at most twice a second) and cross-fade to it over 50 ms, "
                                      "so automating them is not perfectly smooth; Pre-Delay, Width, the cuts and Mix stay smooth. Your own IRs: WAV, AIFF or FLAC, mono, stereo or 4 channels, "
                                      "up to 20 s (4 channels: 10 s); only load IRs you have the right to use. The bundled IRs were rendered by ProTunez's own Plate and room engines; no third-party recordings.");
    tweak.addAndMakeVisible (*tips);
    tips->setBounds (560, 28, 390, 106);
    startTimerHz (10);
    timerCallback();
}

SpaceView::~SpaceView() { stopTimer(); }

void SpaceView::resized() { EffectView::resized(); }

void SpaceView::timerCallback()
{
    const bool user = params::readSpaceUser (state);
    if (loadButton.isVisible() != user)
    {
        loadButton.setVisible (user);
        if (irChoice != nullptr) irChoice->setVisible (! user);
    }
}

void SpaceView::paintFace (juce::Graphics& g)
{
    juce::ColourGradient grad (juce::Colour (0xff0f1d3a), 0.0f, 0.0f, juce::Colour (0xff090c15), (float) getWidth(), (float) getHeight(), false);
    g.setGradientFill (grad);
    g.fillRoundedRectangle (getLocalBounds().toFloat(), 14.0f);
}

void SpaceView::paintOverlay (juce::Graphics& g)
{
    caption (g, "IMPULSE RESPONSE", 40, 78);
    caption (g, "SOURCE", 720, 82);
    g.setColour (col::dim);
    g.setFont (font (10.0f));
    g.drawText ("drag the START flag to trim the IR", 40, 252, 300, 12, juce::Justification::left);
}

juce::String SpaceView::fileText() const
{
    const auto& info = proc.getSpaceInfo();
    if (params::readSpaceUser (state))
    {
        const auto path = proc.getSpaceIrPath();
        if (path.isEmpty()) return "No file chosen";
        const juce::File f (path);
        if (info.missing || ! f.existsAsFile()) return "IR missing: " + f.getFileName();
        return f.getFileName();
    }
    if (info.serial != 0 && ! info.message.isEmpty() && info.fileName.isEmpty()) return info.message;
    return IrLoader::bundledName (params::readSpaceBundledIndex (state));
}

bool SpaceView::fileTextIsError() const
{
    if (! params::readSpaceUser (state)) return false;
    const auto path = proc.getSpaceIrPath();
    return path.isEmpty() || proc.getSpaceInfo().missing || ! juce::File (path).existsAsFile();
}

juce::Rectangle<int> SpaceView::irArea() const { return display != nullptr ? display->getBounds() : juce::Rectangle<int>(); }

float SpaceView::startMarkerX() const { return display != nullptr ? (float) display->getX() + display->startX() : 0.0f; }

void SpaceView::setStartFromX (float x)
{
    if (display == nullptr) return;
    display->setStart (display->msForX (x - (float) display->getX()));
}

void SpaceView::chooseFile()
{
    const auto path = proc.getSpaceIrPath();
    const juce::File start = path.isNotEmpty() ? juce::File (path).getParentDirectory() : juce::File::getSpecialLocation (juce::File::userMusicDirectory);
    chooser = std::make_unique<juce::FileChooser> ("Choose an impulse response (WAV, AIFF or FLAC)", start, "*.wav;*.aif;*.aiff;*.flac");
    juce::Component::SafePointer<SpaceView> safe (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [safe] (const juce::FileChooser& fc)
    {
        const auto f = fc.getResult();
        if (safe == nullptr || ! f.existsAsFile()) return;
        gestureStart (safe->state);
        safe->proc.setSpaceIrPath (f.getFullPathName());
    });
}

std::unique_ptr<EffectView> makeSpaceView (ProTunezFXToysProcessor& p) { return std::make_unique<SpaceView> (p); }
} // namespace ptfx::ui
