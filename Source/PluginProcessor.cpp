#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "Params/Layout.h"

using namespace ptfx;

juce::AudioProcessorValueTreeState::ParameterLayout ProTunezFXToysProcessor::createLayout() { return params::createLayout(); }

ProTunezFXToysProcessor::ProTunezFXToysProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "ProTunezFXToys", createLayout())
{
    running.store ((int) getActiveEffect());
    pending = running.load();
    setLatencySamples (lat);
    spaceTimer.fn = [this] { pumpSpace(); };
    if (juce::MessageManager::getInstanceWithoutCreating() != nullptr) spaceTimer.startTimerHz (20);
}

bool ProTunezFXToysProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto in = layouts.getMainInputChannelSet(), out = layouts.getMainOutputChannelSet();
    if (in != out) return false;
    return out == juce::AudioChannelSet::stereo() || out == juce::AudioChannelSet::mono();
}

EffectId ProTunezFXToysProcessor::getActiveEffect() const
{
    return (EffectId) juce::jlimit (0, kNumEffects - 1, params::geti (apvts, "effect"));
}

Effect* ProTunezFXToysProcessor::engine (EffectId e)
{
    if (probe != nullptr) return probe;
    switch (e)
    {
        case EffectId::heat:  return &heat;
        case EffectId::echo:  return &echo;
        case EffectId::plate: return &plate;
        case EffectId::morph: return &morph;
        case EffectId::tune:  return &tune;
        case EffectId::freeze: return &freeze;
        case EffectId::crystal: return &crystal;
        case EffectId::space: return &space;
        case EffectId::wider: case EffectId::filter:
        default:              return nullptr; // not built yet: passes audio through
    }
}

void ProTunezFXToysProcessor::forEachMidiEngine (const juce::MidiMessage& m)
{
    // Tune holds the keys whichever effect is running, like Voice Morph (keys held across an effect switch stay held).
    if (m.isNoteOn()) tune.noteOn (m.getNoteNumber());
    else if (m.isNoteOff()) tune.noteOff (m.getNoteNumber());
    else if (m.isAllNotesOff() || m.isAllSoundOff()) tune.allNotesOff();

    // Freeze: with the MIDI trigger the first key down starts a stutter and the last key up lets it go (Ruling 14 grid, Ruling 20 free grid).
    // Only while Freeze runs, so a key pressed in another effect cannot start a stutter when the menu comes round to Freeze.
    if (m.isNoteOn())
    {
        if (freezeKeys++ == 0 && getRunningEffect() == EffectId::freeze && params::geti (apvts, "freeze_st_trig") == (int) Stutter::Trigger::midi) freeze.stutterPress();
    }
    else if (m.isNoteOff())
    {
        if (freezeKeys > 0 && --freezeKeys == 0) freeze.stutterRelease();
    }
    else if (m.isAllNotesOff() || m.isAllSoundOff()) { freezeKeys = 0; freeze.stutterRelease(); }
}

float ProTunezFXToysProcessor::getMeter() const
{
    auto* self = const_cast<ProTunezFXToysProcessor*> (this);
    auto* e = self->engine (getRunningEffect());
    return e != nullptr ? e->meter() : 0.0f;
}

void ProTunezFXToysProcessor::pushParams (EffectId e)
{
    switch (e)
    {
        case EffectId::heat:  heat.setParams (params::readHeat (apvts)); break;
        case EffectId::echo:  echo.setParams (params::readEcho (apvts)); break;
        case EffectId::plate: plate.setParams (params::readPlate (apvts)); break;
        case EffectId::morph: morph.setParams (params::readMorph (apvts)); break;
        case EffectId::tune:
        {
            auto tp = params::readTune (apvts);
            if (isStandalone()) tp.mode = 0; // no host timeline: Graph falls back to Auto
            tune.setParams (tp);
            break;
        }
        case EffectId::freeze: freeze.setParams (params::readFreeze (apvts)); break;
        case EffectId::crystal:
        {
            const auto cp = params::readCrystal (apvts, hostBpm); // Sync: Splice and Delay as note values at the host tempo
            crystalSpliceMs.store (cp.spliceMs, std::memory_order_relaxed);
            crystalDelayMs.store (cp.delayMs, std::memory_order_relaxed);
            crystal.setParams (cp);
            break;
        }
        case EffectId::space: space.setParams (params::readSpace (apvts)); break;
        case EffectId::wider: case EffectId::filter:
        default: break;
    }
}

void ProTunezFXToysProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    sr = sampleRate;
    lat = latencyFor (sampleRate); // before anything is allocated
    // Audio is stopped here: every IR kernel built for the old rate goes (Space::prepare clears the convolvers), and a new one is requested at the next pump.
    spaceLoader.releaseAll (space);
    spaceInfo = {};
    spaceHaveSubmitted = false;
    for (int i = 0; i < kNumEffects; ++i)
        if (auto* e = engine ((EffectId) i))
        {
            pushParams ((EffectId) i);
            e->prepare (sampleRate, samplesPerBlock);
        }
    fader.prepare (sampleRate);
    fader.setHold (lat);
    monoScratch.setSize (1, std::max (samplesPerBlock, 8192));
    for (auto* d : { &dryDelay[0], &dryDelay[1], &comp[0], &comp[1] }) d->allocate (lat + 8);
    bypassMix.prepare (sampleRate, 20.0f);
    bypassMix.snap (params::getb (apvts, "bypass") ? 1.0f : 0.0f);
    running.store ((int) getActiveEffect());
    pending = running.load();
    setLatencySamples (lat);
    if (graphSr > 0.0 && graphSr != sampleRate) // a graph kept at another rate follows the session rate
    {
        ptfx::rescale (graphNotes, graphSr, sampleRate);
        ptfx::rescale (graphCurves, graphSr, sampleRate);
        graphSr = sampleRate;
        writeGraphToState();
        publishGraph();
    }
    prepared = true;
}

void ProTunezFXToysProcessor::runEffect (EffectId e, float* l, float* r, int n)
{
    if (n <= 0) return;
    if (auto* fx = engine (e)) fx->process (l, r, n);
}

void ProTunezFXToysProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    const int n = buffer.getNumSamples();
    if (n == 0) return;

    // Tempo and transport for synced effects; 120 BPM, position 0 and "stopped" when the host gives none.
    Transport tr;
    if (auto* ph = getPlayHead())
        if (auto pos = ph->getPosition())
        {
            if (auto b = pos->getBpm()) if (*b > 0.0) tr.bpm = *b;
            if (auto q = pos->getPpqPosition()) tr.ppq = *q;
            if (auto t = pos->getTimeInSamples()) tr.timeInSamples = *t;
            tr.playing = pos->getIsPlaying();
        }
    const double bpm = tr.bpm;
    hostBpm = bpm;
    hostBpmShown.store ((float) bpm, std::memory_order_relaxed);
    for (int i = 0; i < kNumEffects; ++i)
        if (auto* e = engine ((EffectId) i)) { e->setTempo (bpm); e->setTransport (tr); }
    tune.setGraph (graphHandover.begin()); // the note list stays valid until end() at the end of the block
    // Echo can run from its own Tap tempo instead of the host.
    const double eb = params::getb (apvts, "echo_usehost") ? bpm : (double) params::get (apvts, "echo_bpm");
    echo.setTempo (eb);
    echoBpm.store (eb);
    if (patternDirty.load())
    {
        const juce::SpinLock::ScopedTryLockType lock (patternLock);
        if (lock.isLocked()) { echo.setPattern (pendingPattern); patternDirty.store (false); }
    }

    // MIDI notes go to Voice Morph and Tune whichever effect is running, so keys held across an effect switch stay held.
    // Events are applied at the start of the block (Ruling B1); nothing here allocates.
    for (const auto meta : midi)
    {
        const auto m = meta.getMessage();
        if (m.isNoteOn()) morph.noteOn (m.getNoteNumber());
        else if (m.isNoteOff()) morph.noteOff (m.getNoteNumber());
        else if (m.isAllNotesOff() || m.isAllSoundOff()) morph.allNotesOff();
        forEachMidiEngine (m);
    }

    // Menu changed: fade out, swap at silence, fade in.
    const int wanted = (int) getActiveEffect();
    if (wanted != pending && ! fader.active()) { pending = wanted; fader.start(); }
    if (pending != running.load() && ! fader.active()) fader.start();
    bypassMix.setTarget (params::getb (apvts, "bypass") ? 1.0f : 0.0f);

    float* l = buffer.getWritePointer (0);
    float* r;
    if (buffer.getNumChannels() >= 2) r = buffer.getWritePointer (1);
    else
    {
        if (monoScratch.getNumSamples() < n) monoScratch.setSize (1, n, false, false, true);
        r = monoScratch.getWritePointer (0);
        std::copy (l, l + n, r);
    }

    float pin = 0.0f;
    for (int i = 0; i < n; ++i) pin = std::max (pin, std::max (std::fabs (l[i]), std::fabs (r[i])));
    inPeak.store (std::max (pin, inPeak.load() * 0.9f));

    pushParams (getRunningEffect());
    {
        // Trigger Hold: Stutter On going up starts a stutter (it runs its repeats and lets go). Not tracked while another effect runs.
        const bool stOn = getRunningEffect() == EffectId::freeze && params::getb (apvts, "freeze_st_on");
        if (stOn && ! freezeStWas && params::geti (apvts, "freeze_st_trig") == (int) Stutter::Trigger::hold) freeze.stutterPress();
        freezeStWas = stOn;
    }
    for (int done = 0; done < n; done += kChunk) processChunk (l + done, r + done, std::min (kChunk, n - done));

    if (getRunningEffect() == EffectId::crystal)
    {
        // the live grains of the left channel for the screen: position through the grain (16 bit) and cents (+8192, 16 bit)
        CrystalEcho::GrainInfo gi[kCrystalDots];
        const int k = crystal.grainInfo (0, gi, kCrystalDots);
        for (int i = 0; i < k; ++i)
        {
            const auto pos = (std::uint32_t) std::lround (juce::jlimit (0.0f, 1.0f, gi[i].pos) * 65535.0f);
            const auto cts = (std::uint32_t) juce::jlimit (0, 16383, (int) std::lround (gi[i].cents) + 8192);
            crystalDots[(size_t) i].store (pos | (cts << 16), std::memory_order_relaxed);
        }
        crystalDotCount.store (k, std::memory_order_relaxed);
    }
    else crystalDotCount.store (0, std::memory_order_relaxed);

    float pout = 0.0f;
    for (int i = 0; i < n; ++i) pout = std::max (pout, std::max (std::fabs (l[i]), std::fabs (r[i])));
    outPeak.store (std::max (pout, outPeak.load() * 0.9f));
    graphHandover.end();

    if (buffer.getNumChannels() < 2)
        for (int i = 0; i < n; ++i) l[i] = 0.5f * (l[i] + r[i]);
}

void ProTunezFXToysProcessor::processChunk (float* l, float* r, int n)
{
    // The untouched input, delayed by the reported latency, for Bypass.
    for (int i = 0; i < n; ++i)
    {
        dryDelay[0].push (l[i]); dryDelay[1].push (r[i]);
        dryL[i] = dryDelay[0].read (lat + 1);
        dryR[i] = dryDelay[1].read (lat + 1);
    }

    // Run the effect; if the menu changed, swap effects at the silent point of the crossfade.
    int swapAt = -1;
    const bool fading = fader.active();
    if (fading)
        for (int i = 0; i < n; ++i)
        {
            fader.next();
            gains[i] = fader.gain();
            if (fader.swapNow() && swapAt < 0) swapAt = i;
        }
    const int split = swapAt < 0 ? n : swapAt;
    auto runWithComp = [this] (float* cl, float* cr, int m)
    {
        if (m <= 0) return;
        runEffect (getRunningEffect(), cl, cr, m);
        // Effects with less latency than lat are delayed so everything lines up.
        auto* fx = engine (getRunningEffect());
        const int extra = lat - (fx != nullptr ? fx->latency() : 0);
        if (extra > 0)
            for (int i = 0; i < m; ++i)
            {
                comp[0].push (cl[i]); comp[1].push (cr[i]);
                cl[i] = comp[0].read (extra + 1); cr[i] = comp[1].read (extra + 1);
            }
    };
    runWithComp (l, r, split);
    if (swapAt >= 0)
    {
        running.store (pending);
        if (auto* e = engine (getRunningEffect())) e->reset();
        comp[0].reset(); comp[1].reset();
        pushParams (getRunningEffect());
        runWithComp (l + split, r + split, n - split);
    }
    for (int i = 0; i < n; ++i)
    {
        const float g = fading ? gains[i] : 1.0f;
        const float b = bypassMix.next();
        l[i] = l[i] * g * (1.0f - b) + dryL[i] * b;
        r[i] = r[i] * g * (1.0f - b) + dryR[i] * b;
    }
}

static juce::String patternToString (const RhythmPattern& p)
{
    juce::StringArray parts;
    for (int i = 0; i < p.count; ++i) parts.add (juce::String (p.taps[(size_t) i].pos, 4) + ":" + juce::String (p.taps[(size_t) i].level, 3));
    return parts.joinIntoString (";");
}

static RhythmPattern patternFromString (const juce::String& s)
{
    RhythmPattern p;
    for (auto& t : juce::StringArray::fromTokens (s, ";", ""))
    {
        if (p.count >= 16) break;
        const auto bits = juce::StringArray::fromTokens (t, ":", "");
        if (bits.size() == 2) p.taps[(size_t) p.count++] = { bits[0].getFloatValue(), juce::jlimit (0.0f, 1.0f, bits[1].getFloatValue()) };
    }
    return p;
}

void ProTunezFXToysProcessor::setEchoPatternString (const juce::String& s) { setEchoPattern (patternFromString (s)); }

void ProTunezFXToysProcessor::setEchoPattern (const RhythmPattern& p)
{
    {
        const juce::SpinLock::ScopedLockType lock (patternLock);
        pendingPattern = p;
    }
    patternDirty.store (true);
    apvts.state.setProperty ("echoPattern", patternToString (p), nullptr);
}

RhythmPattern ProTunezFXToysProcessor::getEchoPattern() const
{
    return patternFromString (apvts.state.getProperty ("echoPattern").toString());
}

// ---- Tune Graph (Task 8)
void ProTunezFXToysProcessor::writeGraphToState()
{
    apvts.state.setProperty ("tuneGraph", graphNotes.empty() && graphCurves.empty() ? juce::String() : juce::String (serialise (graphNotes, graphCurves, graphSr)), nullptr);
}

void ProTunezFXToysProcessor::publishGraph()
{
    graphHandover.publish (graphNotes, graphCurves);
    ++graphVer;
}

void ProTunezFXToysProcessor::loadGraphFromState()
{
    graphNotes.clear();
    graphCurves.clear();
    graphSr = 0.0;
    graphDropped = 0;
    graphCurveDropped = 0;
    graphMessage = {};
    const auto text = apvts.state.getProperty ("tuneGraph").toString().toStdString();
    std::vector<GraphNote> v;
    std::vector<DrawnCurve> cv;
    double fileSr = 0.0;
    if (! text.empty() && parse (text, v, cv, fileSr))
    {
        graphNotes = std::move (v);
        graphCurves = std::move (cv);
        graphSr = fileSr;
        if (prepared && graphSr != sr)
        {
            rescale (graphNotes, graphSr, sr);
            rescale (graphCurves, graphSr, sr);
            graphSr = sr;
            writeGraphToState();
        }
    }
    publishGraph();
}

void ProTunezFXToysProcessor::setGraphNotes (std::vector<GraphNote> notes) { setGraph (std::move (notes), graphCurves); }

void ProTunezFXToysProcessor::setGraph (std::vector<GraphNote> notes, std::vector<DrawnCurve> curves)
{
    graphDropped = 0;
    graphCurveDropped = 0;
    graphMessage = {};
    if ((int) notes.size() > GraphSnapshot::kMaxNotes)
    {
        graphDropped = (int) notes.size() - GraphSnapshot::kMaxNotes;
        notes.resize ((size_t) GraphSnapshot::kMaxNotes);
        graphMessage = "The graph holds at most " + juce::String (GraphSnapshot::kMaxNotes) + " notes; " + juce::String (graphDropped) + " were not kept.";
    }
    {
        // curves are kept whole, in time order, while they fit in the cap; the rest is counted
        std::stable_sort (curves.begin(), curves.end(), [] (const DrawnCurve& a, const DrawnCurve& b) { return a.start < b.start; });
        std::vector<DrawnCurve> keep;
        long long used = 0;
        for (auto& c : curves)
        {
            if (c.midi.empty()) continue;
            if (used + (long long) c.midi.size() > kMaxCurvePoints) { graphCurveDropped += (int) c.midi.size(); continue; }
            used += (long long) c.midi.size();
            keep.push_back (std::move (c));
        }
        curves = std::move (keep);
        if (graphCurveDropped > 0)
            graphMessage += juce::String (graphMessage.isEmpty() ? "" : " ") + "The drawn curve holds at most " + juce::String (kMaxCurvePoints) + " points; "
                            + juce::String (graphCurveDropped) + " were not kept.";
    }
    graphNotes = std::move (notes);
    graphCurves = std::move (curves);
    graphSr = sr;
    writeGraphToState();
    publishGraph();
}

void ProTunezFXToysProcessor::startGraphTracking()
{
    captured.clear();
    captureLost = 0;
    graphMessage = {};
    tune.pitchLog().clear();
    graphTracking = true;
    tune.setCapture (true);
}

void ProTunezFXToysProcessor::drainGraphCapture()
{
    PitchPoint buf[1024];
    for (;;)
    {
        const int n = tune.pitchLog().drain (buf, 1024);
        if (n <= 0) break;
        for (int i = 0; i < n; ++i)
        {
            if (captured.size() < kMaxCaptured) captured.push_back (buf[i]);
            else ++captureLost;
        }
    }
    if (graphCaptureDropped() > 0)
        graphMessage = "Capture is full: " + juce::String (graphCaptureDropped()) + " pitch readings were lost. Track shorter takes.";
}

void ProTunezFXToysProcessor::stopGraphTracking()
{
    tune.setCapture (false);
    drainGraphCapture();
    graphTracking = false;
    if (captured.empty()) return;
    const auto fresh = segmentNotes (captured.data(), (int) captured.size(), sr);
    const std::int64_t pad = (std::int64_t) std::llround (256.0 * sr / 48000.0);
    replaceNotesInRange (graphNotes, fresh, captured.front().host - pad, captured.back().host + pad);
    const auto keepMessage = graphMessage;
    setGraphNotes (graphNotes);
    if (graphMessage.isEmpty()) graphMessage = keepMessage;
    captured.clear();
}

void ProTunezFXToysProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    if (auto xml = apvts.copyState().createXml()) copyXmlToBinary (*xml, destData);
}

void ProTunezFXToysProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
    {
        auto state = juce::ValueTree::fromXml (*xml);
        if (state.hasType (apvts.state.getType()))
        {
            apvts.replaceState (state);
            setEchoPattern (getEchoPattern());
            loadGraphFromState();
        }
    }
}

// ---- Space (Task 21)
namespace
{
bool sameRequest (const IrLoader::Request& a, const IrLoader::Request& b)
{
    return a.user == b.user && a.bundledIndex == b.bundledIndex && a.path == b.path && a.sr == b.sr && a.B == b.B
        && a.shape.startMs == b.shape.startMs && a.shape.reverse == b.shape.reverse && a.shape.size == b.shape.size && a.shape.decay == b.shape.decay
        && a.shape.dampLo == b.shape.dampLo && a.shape.dampHi == b.shape.dampHi;
}
}

bool ProTunezFXToysProcessor::wantSpaceRequest (IrLoader::Request& rq, bool& noFile) const
{
    // Kernels are only built while Space is the effect on the menu or the one still sounding: a plug-in that never uses Space never loads an IR.
    if (getActiveEffect() != EffectId::space && getRunningEffect() != EffectId::space) return false;
    rq.sr = sr;
    rq.B = Space::partitionFor (sr);
    rq.shape = params::readSpaceShape (apvts);
    rq.bundledIndex = params::readSpaceBundledIndex (apvts);
    rq.path = getSpaceIrPath();
    noFile = params::readSpaceUser (apvts) && rq.path.isEmpty(); // "User file" with no file chosen yet plays the chosen bundled IR and says so
    rq.user = params::readSpaceUser (apvts) && rq.path.isNotEmpty();
    return true;
}

void ProTunezFXToysProcessor::fillSpaceInfo()
{
    const auto& r = spaceLoader.last();
    SpaceInfo in;
    in.rt60 = r.rt60;
    in.channels = r.channels;
    in.length = r.length;
    in.lengthSec = r.length / std::max (1.0, sr);
    in.message = r.message;
    in.fileName = r.fileName;
    in.user = spaceSubmitted.user;
    in.missing = r.missing;
    in.fallback = r.fallback;
    in.cut = r.cut;
    in.bundledIndex = spaceSubmitted.bundledIndex;
    in.source = r.librarySource;
    in.shape = spaceSubmitted.shape;
    in.serial = spaceSerial;
    if (in.message.isEmpty() && ! r.libraryMessage.isEmpty()) in.message = r.libraryMessage;
    if (spaceNoFile) in.message = (in.message.isEmpty() ? juce::String() : in.message + "; ") + "No IR file chosen (using " + IrLoader::bundledName (in.bundledIndex) + ")";
    // the shaped IR as a log-energy envelope for the screen
    in.envDb.assign ((size_t) kEnvPoints, -90.0f);
    if (! r.ir.empty() && r.length > 0)
    {
        std::vector<double> e ((size_t) kEnvPoints, 0.0);
        double top = 0.0;
        for (int b = 0; b < kEnvPoints; ++b)
        {
            const size_t a0 = (size_t) ((std::int64_t) r.length * b / kEnvPoints), a1 = std::max (a0 + 1, (size_t) ((std::int64_t) r.length * (b + 1) / kEnvPoints));
            double sum = 0.0;
            for (const auto& c : r.ir)
                for (size_t i = a0; i < a1 && i < c.size(); ++i) sum += (double) c[i] * c[i];
            e[(size_t) b] = sum / (double) (a1 - a0);
            top = std::max (top, e[(size_t) b]);
        }
        if (top > 0.0)
            for (int b = 0; b < kEnvPoints; ++b) in.envDb[(size_t) b] = (float) std::max (-90.0, 10.0 * std::log10 (std::max (1.0e-12, e[(size_t) b] / top)));
    }
    spaceInfo = std::move (in);
}

void ProTunezFXToysProcessor::pumpSpace() { pumpSpace (juce::Time::getMillisecondCounterHiRes()); }

void ProTunezFXToysProcessor::pumpSpace (double nowMs)
{
    if (spaceLoader.pump (space)) fillSpaceInfo(); // first: a finished kernel goes to the engine and retired ones are freed
    IrLoader::Request rq;
    bool noFile = false;
    if (! wantSpaceRequest (rq, noFile)) return;
    if (spaceHaveSubmitted && sameRequest (rq, spaceSubmitted) && noFile == spaceNoFile) return;
    // Throttle (Ruling): the engine needs 0.4-0.55 s to swap a kernel in, so a new rebuild may start 500 ms after the last one at the earliest, and only
    // when the loader is idle. The request is made from the knobs NOW, so the latest values win and the last turn is always built.
    if (nowMs - spaceLastSubmitMs < kMinRebuildMs || spaceLoader.busy() || spaceLoader.hasResult()) return;
    spaceLoader.request (rq);
    spaceSubmitted = rq;
    spaceNoFile = noFile;
    spaceHaveSubmitted = true;
    spaceLastSubmitMs = nowMs;
    ++spaceRebuilds;
    ++spaceSerial;
}

bool ProTunezFXToysProcessor::isSpaceSettled() const
{
    IrLoader::Request rq;
    bool noFile = false;
    if (! wantSpaceRequest (rq, noFile)) return true; // Space is not in use: nothing to build
    return spaceHaveSubmitted && sameRequest (rq, spaceSubmitted) && noFile == spaceNoFile && ! spaceLoader.busy() && ! spaceLoader.hasResult() && ! space.busy();
}

juce::AudioProcessorEditor* ProTunezFXToysProcessor::createEditor() { return new ProTunezFXToysEditor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ProTunezFXToysProcessor(); }
