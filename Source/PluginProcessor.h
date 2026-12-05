#pragma once

#include "DSP/Echo.h"
#include "DSP/Freeze.h"
#include "DSP/Grains.h"
#include "DSP/Heat.h"
#include "DSP/Morph.h"
#include <array>
#include "DSP/Plate.h"
#include "DSP/Space.h"
#include "DSP/Tune.h"
#include "EffectIds.h"
#include "IrLoader.h"
#include "PresetManager.h"
#include "UndoHistory.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>

class ProTunezFXToysProcessor : public juce::AudioProcessor, public ptfx::HasUndo
{
public:
    ProTunezFXToysProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "ProTunez FX Toys"; }
    bool acceptsMidi() const override { return true; }   // Voice Morph takes MIDI (VST3 and standalone)
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 60.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    /** The effect the menu has selected. */
    ptfx::EffectId getActiveEffect() const;
    /** The effect currently producing sound (lags the menu by the 20 ms crossfade). */
    ptfx::EffectId getRunningEffect() const { return (ptfx::EffectId) running.load(); }
    /** The running effect's meter value (0..1). */
    float getMeter() const;
    /** Peak levels for the IN/OUT meters. */
    std::atomic<float> inPeak { 0.0f }, outPeak { 0.0f };
    juce::AudioProcessorParameter* getBypassParameter() const override { return apvts.getParameter ("bypass"); }

    /** The MIDI note Voice Morph is following right now (0..127), or -1 when no key is held. */
    int getMorphNote() const { return morph.currentNote(); }
    /** The held keys Voice Morph is playing (the last 4 pressed, oldest first); -1 = empty slot. */
    std::array<int, 4> getMorphNotes() const
    {
        std::array<int, 4> n {};
        const auto packed = morph.heldNotesPacked();
        for (int i = 0; i < 4; ++i) { const auto b = (packed >> (8 * i)) & 0xFFu; n[(size_t) i] = b == 0xFFu ? -1 : (int) b; }
        return n;
    }

    /** Tune's meter (relaxed atomics, any thread): the sung pitch minus the target note in cents, and the target note (-1 = none). */
    struct TuneMeter { float cents; int target; };
    TuneMeter getTuneMeter() const { return { tune.detectedCents(), tune.targetMidi() }; }

    // ---- Tune Graph (Task 8). All of these are message-thread functions; the audio thread only writes the capture ring.
    /** Starts logging the sung pitch against host time (the running effect must be Tune and the host playing). */
    void startGraphTracking();
    /** Stops logging, drains the ring, splits the take into notes and replaces the notes of the tracked host range (others keep their edits). */
    void stopGraphTracking();
    /** Moves what the audio thread logged into the capture list (call from a timer while tracking; stopGraphTracking does it too). */
    void drainGraphCapture();
    bool isGraphTracking() const { return graphTracking; }
    /** The graph's notes (host samples at the session rate once prepareToPlay has run). */
    std::vector<ptfx::GraphNote> getGraphNotes() const { return graphNotes; }
    /** Replaces the notes and keeps the drawn curves: at most 4096 notes are kept (the rest are counted and a message is set), and the text goes into the session state. */
    void setGraphNotes (std::vector<ptfx::GraphNote> notes);
    int graphNotesDropped() const { return graphDropped; }
    /** The freehand pitch curves (Task 10), host samples at the session rate. */
    std::vector<ptfx::DrawnCurve> getGraphCurves() const { return graphCurves; }
    /** Replaces notes and curves together (what the Graph screen commits). Curves are kept whole, in order, while they fit in 2^18 points; the
        points of the rest are counted and a message is set. */
    void setGraph (std::vector<ptfx::GraphNote> notes, std::vector<ptfx::DrawnCurve> curves);
    int graphCurvePointsDropped() const { return graphCurveDropped; }
    /** Sets the Graph screen's warning line (the screen reports a refused stroke here). */
    void setGraphMessage (const juce::String& m) { graphMessage = m; }
    /** Capture hops lost because the 2^18-hop ring or the capture list overflowed. */
    int graphCaptureDropped() const { return (int) (tune.pitchLog().dropped() + captureLost); }
    /** True in the standalone app, which has no host timeline: Graph is off and Auto processing is used. */
    bool isStandalone() const { return wrapperType == wrapperType_Standalone; }
    /** The session rate set by prepareToPlay (the Graph screen's time axis). */
    double getSessionRate() const { return sr; }
    /** Counts changes of the graph (the screen reloads when it moves). */
    std::uint64_t graphVersion() const { return graphVer.load(); }
    /** What the Graph screen shows as a warning ("" = nothing to say). */
    juce::String getGraphMessage() const { return graphMessage; }

    /** Freeze's screen readouts (any thread): the 48 band levels of the frozen spectrum in dB re full scale (-120 = nothing frozen), the repeat the
        stutter is playing (-1 = idle) and the envelope of the hold (0..1). */
    static constexpr int kFreezeBands = ptfx::SpectralFreeze::kDisplayBands;
    float getFreezeBand (int i) const { return freeze.spectral().displayDb (i); }
    int getFreezeRepeat() const { return freeze.stutter().repeatIndex(); }
    float getFreezeEnvelope() const { return freeze.spectral().envelope(); }

    /** Crystal Echo's Splice and Delay as last pushed to the engine (after Sync). */
    float getCrystalSpliceMs() const { return crystalSpliceMs.load (std::memory_order_relaxed); }
    float getCrystalDelayMs() const { return crystalDelayMs.load (std::memory_order_relaxed); }
    /** The host tempo of the last block (120 until a host gives one), for the Sync readouts. */
    float getHostBpm() const { return hostBpmShown.load (std::memory_order_relaxed); }
    /** Crystal Echo's live grains for the screen (any thread): up to kCrystalDots of channel 0 as { position through the grain 0..1, cents }. */
    static constexpr int kCrystalDots = 64;
    int getCrystalDots (ptfx::CrystalEcho::GrainInfo* out, int maxN) const
    {
        const int n = std::min ({ maxN, kCrystalDots, crystalDotCount.load (std::memory_order_relaxed) });
        for (int i = 0; i < n; ++i)
        {
            const auto v = crystalDots[(size_t) i].load (std::memory_order_relaxed);
            out[i] = { (float) (v & 0xFFFFu) / 65535.0f, (float) (int) (v >> 16) - 8192.0f };
        }
        return n;
    }


    /** What the Space screen shows about the IR that is playing (message thread only). */
    struct SpaceInfo
    {
        std::vector<float> envDb;     // log-energy envelope of the shaped IR, kEnvPoints values in dB re its loudest point (floor -90)
        double rt60 = 0.0;            // seconds, 0 = not measurable
        int channels = 0, length = 0; // of the shaped IR at the session rate
        double lengthSec = 0.0;
        juce::String message;         // "" = nothing to say
        juce::String fileName;        // a user file's name ("" for a bundled IR)
        bool user = false, missing = false, fallback = false, cut = false;
        int bundledIndex = 0;
        ptfx::IrLibrary::Source source = ptfx::IrLibrary::Source::none;
        ptfx::irtools::Shape shape;   // the Size / Decay / Damp / Start / Reverse this IR was built with
        std::uint64_t serial = 0;     // the request this came from (0 = nothing loaded yet)
    };
    static constexpr int kEnvPoints = 330;
    /** Message thread, about 20 times a second (a timer does it; tests call it by hand): turns the Space knobs into a rebuild request and hands finished
        kernels to the engine. Rebuilds are throttled (Ruling, Task 21): the latest knob values win, and no two requests start less than kMinRebuildMs apart. */
    void pumpSpace();
    void pumpSpace (double nowMs);
    static constexpr double kMinRebuildMs = 500.0;
    /** Requests sent to the loader so far, and kernels the audio thread has taken over. */
    int getSpaceRebuilds() const { return spaceRebuilds; }
    int getSpaceSwaps() const { return space.swapCount(); }
    /** IR kernels the loader still owns (in use, waiting, or about to be freed). */
    int getSpaceOwnedKernels() const { return (int) spaceLoader.ownedKernels(); }
    const SpaceInfo& getSpaceInfo() const { return spaceInfo; }
    /** True when the knobs match the last request, the loader is idle and the engine has no kernel waiting or fading. */
    bool isSpaceSettled() const;
    /** The latest message about Space's IR for the screen: "" when there is none. */
    juce::String getSpaceMessage() const { return spaceInfo.message; }
    /** Test hook: the Space engine's reported partition. */
    const ptfx::Space& getSpaceEngine() const { return space; }

    /** Echo's custom rhythm pattern (from the Rhythm editor). Message thread only. */
    void setEchoPattern (const ptfx::RhythmPattern& p);
    ptfx::RhythmPattern getEchoPattern() const;
    /** Tempo Echo is using right now (host or its own Tap tempo). */
    double getEchoBpm() const { return echoBpm.load(); }

    /** Echo's pattern as text ("beats:level;..."), used by presets. Message thread only. */
    void setEchoPatternString (const juce::String& s);

    // Undo (HasUndo): the screen calls checkpoint() when a knob turn or click starts.
    void checkpoint() override { history.checkpoint(); }
    bool undoLast() override { return history.undo(); }
    bool canUndo() const override { return history.canUndo(); }

    /** Every effect reports this latency, so switching never shifts the track in time.
        It depends on the sample rate (Voice Morph looks 20 ms ahead) and is set in prepareToPlay. */
    static int latencyFor (double sr) { return std::max (ptfx::Oversampler4x::latency(), ptfx::Morph::latencyFor (sr)); }
    int getReportedLatency() const { return lat; }

    juce::AudioProcessorValueTreeState apvts;
    /** Space's user IR file (full path, "" = none), kept in the session as property "spaceIrPath" and carried by user presets. Message thread. */
    void setSpaceIrPath (const juce::String& path)
    {
        if (path.isEmpty()) apvts.state.removeProperty ("spaceIrPath", nullptr);
        else apvts.state.setProperty ("spaceIrPath", path, nullptr);
    }
    juce::String getSpaceIrPath() const { return apvts.state.getProperty ("spaceIrPath").toString(); }
    /** What a preset stores besides the parameters: Echo's rhythm pattern, Space's IR path. */
    juce::String getPresetExtra (ptfx::EffectId e) const
    {
        if (e == ptfx::EffectId::echo) return apvts.state.getProperty ("echoPattern").toString();
        if (e == ptfx::EffectId::space) return getSpaceIrPath();
        return {};
    }
    void setPresetExtra (ptfx::EffectId e, const juce::String& s)
    {
        if (e == ptfx::EffectId::echo) setEchoPatternString (s);
        else if (e == ptfx::EffectId::space) setSpaceIrPath (s);
    }
    ptfx::PresetManager presets { apvts, [this] { return getActiveEffect(); }, ptfx::PresetManager::defaultUserRoot(),
                                  [this] (ptfx::EffectId e) { return getPresetExtra (e); },
                                  [this] (ptfx::EffectId e, const juce::String& s) { setPresetExtra (e, s); } };

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

    /** Test only: when set, every effect slot is this object (call before prepareToPlay). */
    void setProbe (ptfx::Effect* e) { probe = e; }

private:
    ptfx::Effect* engine (ptfx::EffectId e);
    void pushParams (ptfx::EffectId e);
    void forEachMidiEngine (const juce::MidiMessage&); // engines other than Voice Morph that take MIDI (Tune)
    void runEffect (ptfx::EffectId e, float* l, float* r, int n);
    void processChunk (float* l, float* r, int n);

    ptfx::Effect* probe = nullptr;
    ptfx::Heat heat;
    ptfx::Echo echo;
    ptfx::Plate plate;
    ptfx::Morph morph;
    ptfx::Tune tune;
    ptfx::Freeze freeze;
    ptfx::CrystalEcho crystal;
    ptfx::Space space;
    ptfx::IrLoader spaceLoader;   // owns Space's kernels; destroyed after the audio has stopped (the host stops it before deleting the processor)
    SpaceInfo spaceInfo;
    ptfx::IrLoader::Request spaceSubmitted;
    bool spaceHaveSubmitted = false, spaceNoFile = false;
    double spaceLastSubmitMs = -1.0e12;
    int spaceRebuilds = 0;
    std::uint64_t spaceSerial = 0;
    bool wantSpaceRequest (ptfx::IrLoader::Request&, bool& noFile) const;
    void fillSpaceInfo();
    double hostBpm = 120.0;                         // audio thread: the host tempo of this block (Crystal Sync)
    std::atomic<float> hostBpmShown { 120.0f }, crystalSpliceMs { 180.0f }, crystalDelayMs { 0.0f };
    std::array<std::atomic<std::uint32_t>, kCrystalDots> crystalDots {};
    std::atomic<int> crystalDotCount { 0 };
    int freezeKeys = 0;       // keys held (audio thread)
    bool freezeStWas = false; // Stutter On at the last block (audio thread): its rising edge is the Hold trigger
    void loadGraphFromState();
    void writeGraphToState();
    void publishGraph(); // snapshot hand-over to the audio thread (message thread)
    ptfx::SnapshotHandover graphHandover;
    std::atomic<std::uint64_t> graphVer { 0 };
    std::vector<ptfx::GraphNote> graphNotes;
    std::vector<ptfx::DrawnCurve> graphCurves;
    int graphCurveDropped = 0;
    double graphSr = 0.0;
    int graphDropped = 0;
    juce::String graphMessage;
    std::vector<ptfx::PitchPoint> captured;
    std::uint64_t captureLost = 0;
    bool graphTracking = false, prepared = false;
    static constexpr size_t kMaxCaptured = (size_t) 1 << 20;
    ptfx::Crossfader fader;
    std::atomic<int> running { 0 };
    int pending = 0;
    juce::SpinLock patternLock;
    ptfx::RhythmPattern pendingPattern;
    std::atomic<bool> patternDirty { false };
    std::atomic<double> echoBpm { 120.0 };
    double sr = 44100.0;
    int lat = latencyFor (44100.0);
    juce::AudioBuffer<float> monoScratch;
    static constexpr int kChunk = 2048;
    float gains[kChunk] {}, dryL[kChunk] {}, dryR[kChunk] {};
    ptfx::DelayLine dryDelay[2], comp[2];
    ptfx::Smoothed bypassMix;
    ptfx::UndoHistory history { *this };
    struct SpaceTimer : juce::Timer
    {
        std::function<void()> fn;
        void timerCallback() override { if (fn) fn(); }
    } spaceTimer; // last member: stopped first when the processor is deleted

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ProTunezFXToysProcessor)
};
