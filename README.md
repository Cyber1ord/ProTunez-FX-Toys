# ProTunez FX Toys

One effects plug-in for Apple Silicon Macs (AU + VST3 + standalone app), by The Revivalists Media.
Pick an effect from the **Effect** menu at the top and the whole window becomes that effect.
Made for church service vocals, podcast voices and music production. For personal use.

## Effects

| Effect | Like | Status |
|---|---|---|
| **Heat** | Decapitator | ✅ 0.3.0: new analog engine. Each style (A tape, E console, N preamp, T triode, P pentode) has its own circuit model (tape hysteresis, transformers, tube stages), run at 4x oversampling. Drive 0–10, Punish, Attitude meter, Low Cut + Thump, Tone, High Cut + Steep, Auto, Mix |
| **Echo** | EchoBoy | ✅ 0.3.0: 30 styles, each with its own machine engine (tape with wow and flutter, BBD, lo-fi digital, radio, spring), Single/Dual/Ping-Pong/Rhythm, Tap tempo, Groove, Feel, Prime Numbers, Style Edit, Rhythm Editor, Duck, Freeze. **New: seven more engines** (Clear Tape, Clear Analog, Pitch, Voice Pitch, Reverse, Ghost, Ratio) that keep the top end in the repeats; "Style" is the engine of all the older presets. Mode, Groove, Feel and Prime Numbers apply to Style only |
| **Plate** | SuperPlate | ✅ 0.3.0: new reverb tank (16-line feedback delay network with per-band decay) and plate dispersion; 5 plates, Tube/Solid/Clean preamps, decay to ∞, Pre-Delay, Modulation, filters, 2-band EQ, Width, Duck, Freeze |
| **Voice Morph** | Little AlterBoy | ✅ 0.5.0: deeper engine. Pitch ±12 st (PSOLA with WSOLA-style alignment), Formant from a cepstral spectral envelope, transient and unvoiced bypass, Link, Transpose / Quantize (Key + Scale) / Robot (0 = C5), MIDI chords up to 4 notes, vocoder-style Robot, tube Drive, Mix. MIDI control is VST3 and standalone only (not in the Logic AU). Reports about 22.7 ms latency at 48 kHz, shared by all effects. Not yet listened to on real voices; AU/auval not verified on macOS |
| Wider | MicroShift | coming soon |
| Filter | FilterFreak | coming soon |
| **Crystal Echo** | Crystallizer | ✅ new: granular echo with Pitch, Splice, Delay (or note values with Sync), Recycle, Density, Spray, Pitch Spray, Direction, Quantize to a key and scale, Hold, Gate/Duck, Stack feedback |
| **Space** | SpaceBlender | ✅ new: convolution reverb with 8 bundled impulse responses, Size, Decay, Damping, Start, Reverse, Pre-Delay, Width, cuts, Duck, Freeze; loads your own WAV, AIFF or FLAC impulse responses (up to 20 s, mono, stereo or 4-channel) |
| **Tune** | Auto-Tune (pitch correction and harmony) | ✅ new: Auto mode (key and scale, Speed, Natural vibrato, Tolerance) and Graph mode (record a pass, then drag note blocks or draw the pitch curve by hand), Throat (vocal-tract length), up to four harmony voices that keep formants, with Scale, Chord, Notes or Fixed sources. Graph mode needs the host timeline (not in the standalone app); MIDI target and chord keys are VST3 and standalone only |
| **Freeze** | Spectral freeze and stutter | ✅ new: hold the sound as a steady spectrum (Capture, Drift, Tone, Attack, Release, Live) and a beat-synced stutter (note value, bar or MIDI trigger, repeats, Gate, Pitch glide, Decay, Reverse). Bar triggers work in Logic; the MIDI trigger is VST3 and standalone only |

Wider and Filter are still coming soon. The Effect menu now has ten entries; Tune and Freeze were added at the end, so existing sessions and presets keep their effect.

## What's new since 0.5.0

The version number of this release is not decided yet (it is set in `CMakeLists.txt`).

- New effects **Tune** and **Freeze**; **Crystal Echo** and **Space** are built; **Echo** has seven new engines.
- Voice Morph's analysis and synthesis are now a shared engine that Tune and Echo's Voice Pitch also use. Voice Morph sounds as before.
- **If you automated the Effect menu in your host, redraw that lane.** The menu grew from 8 to 10 entries, so a stored automation value of a VST3 host may now point to a different entry. Saved sessions and presets are not affected. In Logic (AU) the lane very likely survives; this has not been checked yet.
- **Space and impulse responses:** the 8 bundled impulse responses are rendered by ProTunez's own engines (Plate and a feedback delay network room synthesis); only load impulse responses you have the right to use. A session stores the path of your own file, not the file; if it is missing, Space says so and plays the first bundled one.
- Changing Space's Size, Decay, Damp, Start or Reverse rebuilds the impulse response in the background, so these knobs follow your hand in steps about every half second when automated.
- Every effect, built or not, still reports the same latency (about 22.7 ms at 48 kHz).

Every effect has a **Tweak** button for its hidden controls. Shift-drag a knob for fine control, double-click to reset,
right-click for the exact value. The header has presets (Church Vocal, Podcast Voice, Choir, Music, Creative + your own),
Save, Revert, Undo, A/B compare, window Size and Bypass.

**Latency:** every effect reports the same delay, about 22.7 ms (1088 samples at 48 kHz, 1010 at 44.1 kHz, 2176 at 96 kHz), so
switching effects or Bypass never moves your track in time. It comes from Voice Morph's 20 ms look-ahead; the host compensates it.
For live monitoring through the plug-in that delay is audible.

Your presets are saved in **Music → ProTunez FX Toys → Presets**, rhythm patterns in **Music → ProTunez FX Toys → Patterns**.

## Install

1. Download the latest `.pkg` from **Releases**.
2. Double-click it. If macOS blocks it: right-click → **Open**.
3. In Logic Pro: **Audio FX → Audio Units → The Revivalists Media → ProTunez FX Toys**.

## Project layout

- `Source/DSP/` — the sound engines in plain C++ (no JUCE), one file per effect.
- `Source/Params/` — each effect's parameter list.
- `Source/UI/` — the header, shared controls, and one screen per effect.
- `Source/PresetManager.*`, `Source/FactoryPresets.cpp` — presets.
- `Tests/` — automated checks (sound engines and presets).
- `tools/Screenshots.cpp` — renders every screen to PNG (Linux build only).
- `docs/feature-spec.md` — the full feature list; `docs/mockups/` — the screen designs.

## Build it yourself

```bash
cmake -B build -G Xcode
cmake --build build --config Release
```
