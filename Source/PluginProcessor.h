#pragma once

#include "DSP/Echo.h"
#include "DSP/Heat.h"
#include "DSP/Morph.h"
#include <array>
#include "DSP/Plate.h"
#include "DSP/Tune.h"
#include "EffectIds.h"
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
    ptfx::PresetManager presets { apvts, [this] { return getActiveEffect(); }, ptfx::PresetManager::defaultUserRoot(),
                                  [this] (ptfx::EffectId e) { return e == ptfx::EffectId::echo ? apvts.state.getProperty ("echoPattern").toString() : juce::String(); },
                                  [this] (ptfx::EffectId e, const juce::String& s) { if (e == ptfx::EffectId::echo) setEchoPatternString (s); } };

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

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ProTunezFXToysProcessor)
};
