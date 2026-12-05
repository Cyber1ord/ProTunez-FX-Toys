// Renders every effect screen to PNG exactly as the plug-in draws it (used for checks and progress shots).
#include "../Source/PluginEditor.h"
#include "../Source/UI/TuneGraphView.h"

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    const juce::File out (argc > 1 ? juce::String (argv[1]) : juce::File::getCurrentWorkingDirectory().getFullPathName());
    out.createDirectory();
    ProTunezFXToysProcessor proc;
    proc.prepareToPlay (48000.0, 512);
    for (int i = 0; i < ptfx::kNumEffects; ++i)
    {
        auto* p = proc.apvts.getParameter ("effect");
        p->setValueNotifyingHost (p->convertTo0to1 ((float) i));
        if (i == (int) ptfx::EffectId::space)
        {
            // Space shows the IR that is playing: let the loader build it and the engine take it (a fake message-thread clock, a little audio)
            juce::AudioBuffer<float> blk (2, 512);
            juce::MidiBuffer none;
            double now = 1000.0;
            for (int it = 0; it < 4000 && ! proc.isSpaceSettled(); ++it)
            {
                blk.clear();
                proc.processBlock (blk, none);
                now += 25.0;
                proc.pumpSpace (now);
                juce::Thread::sleep (2);
            }
        }
        for (int tweak = 0; tweak < 2; ++tweak)
        {
            std::unique_ptr<juce::AudioProcessorEditor> ed (proc.createEditor());
            ed->setSize (1000, 600);
            if (tweak)
            {
                bool any = false;
                std::function<void (juce::Component&)> openTweak = [&] (juce::Component& c)
                {
                    if (auto* v = dynamic_cast<ptfx::ui::EffectView*> (&c)) { v->setTweakOpen (true); any = true; }
                    for (auto* ch : c.getChildren()) openTweak (*ch);
                };
                openTweak (*ed);
                if (! any) continue;
            }
            const auto base = juce::String (i + 1) + "-" + juce::String (ptfx::effectName ((ptfx::EffectId) i)).removeCharacters (" ").toLowerCase();
            auto shoot = [&] (const juce::String& suffix)
            {
                auto img = ed->createComponentSnapshot (ed->getLocalBounds(), true, 2.0f);
                juce::FileOutputStream os (out.getChildFile (base + suffix + ".png"));
                os.setPosition (0); os.truncate();
                juce::PNGImageFormat().writeImageToStream (img, os);
            };
            shoot (tweak ? "-tweak" : "");
            if (tweak)
            {
                // Extra shots for each Tweak tab, if the screen has tabs.
                std::function<void (juce::Component&)> tabs = [&] (juce::Component& c)
                {
                    for (auto* ch : c.getChildren())
                    {
                        if (auto* b = dynamic_cast<juce::TextButton*> (ch))
                            if (b->getButtonText() == "STYLE EDIT" || b->getButtonText() == "RHYTHM EDITOR" || b->getButtonText() == "EQ" || b->getButtonText() == "ENGINE")
                            {
                                if (b->onClick) b->onClick();
                                shoot ("-tweak-" + b->getButtonText().removeCharacters (" ").toLowerCase());
                            }
                        tabs (*ch);
                    }
                };
                tabs (*ed);
            }
        }
    }

    // Tune in Graph mode with a demo take (a short sung phrase: notes at the sung pitch, a few retargeted)
    {
        auto setp = [&] (const char* id, float v) { auto* q = proc.apvts.getParameter (id); q->setValueNotifyingHost (q->convertTo0to1 (v)); };
        setp ("effect", (float) (int) ptfx::EffectId::tune);
        setp ("tune_mode", 1.0f);
        setp ("tune_key", 2.0f);
        setp ("tune_scale", 2.0f);
        const std::int64_t base = 480000;
        struct N { double t0, t1; float det, tgt, speed, keep; };
        const N demo[] = { { 0.0, 0.55, 62.2f, 62.0f, 25, 1 }, { 0.55, 1.1, 64.4f, 65.0f, 40, 1 }, { 1.1, 1.5, 65.7f, 65.7f, 25, 1 }, { 1.7, 2.4, 67.8f, 67.0f, 10, 0.4f },
                           { 2.4, 3.0, 66.1f, 69.0f, 25, 1 }, { 3.0, 3.9, 62.9f, 62.0f, 60, 0.7f } };
        std::vector<ptfx::GraphNote> notes;
        for (const auto& n : demo) notes.push_back ({ base + (std::int64_t) (n.t0 * 48000.0), base + (std::int64_t) (n.t1 * 48000.0), n.det, n.tgt, n.speed, n.keep });
        proc.setGraphNotes (notes);
        std::unique_ptr<juce::AudioProcessorEditor> ed (proc.createEditor());
        ed->setSize (1000, 600);
        std::function<void (juce::Component&)> pick = [&] (juce::Component& c)
        {
            if (auto* v = dynamic_cast<ptfx::ui::TuneGraphView*> (&c)) { v->select (3); v->fitToNotes(); }
            for (auto* ch : c.getChildren()) pick (*ch);
        };
        pick (*ed);
        auto img = ed->createComponentSnapshot (ed->getLocalBounds(), true, 2.0f);
        juce::FileOutputStream os (out.getChildFile ("9-tune-graph.png"));
        os.setPosition (0); os.truncate();
        juce::PNGImageFormat().writeImageToStream (img, os);

        // the same take with freehand curves over the blocks (Task 10): a ramp over the first three blocks and a wavy line over the next two
        std::vector<ptfx::DrawnCurve> curves;
        const ptfx::StrokePoint ramp[] = { { base + 7200, 61.0f }, { base + 40000, 62.5f }, { base + 70000, 66.5f } };
        ptfx::applyStroke (curves, ptfx::resampleStroke (ramp, 3, 48000.0, false));
        std::vector<ptfx::StrokePoint> wave;
        for (int i = 0; i <= 40; ++i) wave.push_back ({ base + 81600 + 1440LL * i, 68.0f + 1.2f * std::sin (0.45f * (float) i) });
        ptfx::applyStroke (curves, ptfx::resampleStroke (wave.data(), (int) wave.size(), 48000.0, false));
        proc.setGraph (notes, curves);
        std::unique_ptr<juce::AudioProcessorEditor> ed2 (proc.createEditor());
        ed2->setSize (1000, 600);
        pick = [&] (juce::Component& c)
        {
            if (auto* v = dynamic_cast<ptfx::ui::TuneGraphView*> (&c)) { v->select (3); v->fitToNotes(); v->setTool (ptfx::ui::TuneGraphView::Tool::draw); }
            for (auto* ch : c.getChildren()) pick (*ch);
        };
        pick (*ed2);
        auto img2 = ed2->createComponentSnapshot (ed2->getLocalBounds(), true, 2.0f);
        juce::FileOutputStream os2 (out.getChildFile ("9-tune-draw.png"));
        os2.setPosition (0); os2.truncate();
        juce::PNGImageFormat().writeImageToStream (img2, os2);
    }
    // Echo with a non-Style engine (Pitch, +7 st, Loop): the Style chooser dims, the ENGINE LED shows the minimum time, and the ENGINE tab opens (Task 12)
    {
        auto setp = [&] (const char* id, float v) { auto* q = proc.apvts.getParameter (id); q->setValueNotifyingHost (q->convertTo0to1 (v)); };
        setp ("effect", (float) (int) ptfx::EffectId::echo);
        setp ("echo_x_engine", 3.0f); setp ("echo_x_pitch", 7.0f);
        for (int tweak = 0; tweak < 2; ++tweak)
        {
            std::unique_ptr<juce::AudioProcessorEditor> ed (proc.createEditor());
            ed->setSize (1000, 600);
            std::function<void (juce::Component&)> go = [&] (juce::Component& c)
            {
                if (auto* v = dynamic_cast<ptfx::ui::EffectView*> (&c)) if (tweak) v->setTweakOpen (true);
                if (auto* b = dynamic_cast<juce::TextButton*> (&c)) if (tweak && b->getButtonText() == "ENGINE" && b->onClick) b->onClick();
                for (auto* ch : c.getChildren()) go (*ch);
            };
            go (*ed);
            auto img = ed->createComponentSnapshot (ed->getLocalBounds(), true, 2.0f);
            juce::FileOutputStream os (out.getChildFile (tweak ? "2-echo-engine-tweak.png" : "2-echo-engine.png"));
            os.setPosition (0); os.truncate();
            juce::PNGImageFormat().writeImageToStream (img, os);
        }
    }
    // Freeze holding a pink-ish noise with the stutter on (Task 15): the spectrum shows the frozen sound and the repeat row lights up
    {
        auto setp = [&] (const char* id, float v) { auto* q = proc.apvts.getParameter (id); q->setValueNotifyingHost (q->convertTo0to1 (v)); };
        setp ("effect", (float) (int) ptfx::EffectId::freeze);
        setp ("freeze_drift", 35.0f); setp ("freeze_st_on", 1.0f); setp ("freeze_st_trig", 1.0f); setp ("freeze_st_repeats", 16.0f); setp ("freeze_st_note", 5.0f);
        juce::Random rnd (7);
        juce::AudioBuffer<float> buf (2, 512);
        juce::MidiBuffer midi;
        float lp = 0.0f;
        auto pump = [&] (int blocks)
        {
            for (int b = 0; b < blocks; ++b)
            {
                for (int i = 0; i < 512; ++i) { lp += 0.15f * ((rnd.nextFloat() * 2.0f - 1.0f) - lp); buf.setSample (0, i, lp * 1.5f); buf.setSample (1, i, lp * 1.5f); }
                proc.processBlock (buf, midi);
            }
        };
        pump (200);
        setp ("freeze_on", 1.0f);
        pump (100);
        for (int tweak = 0; tweak < 2; ++tweak)
        {
            std::unique_ptr<juce::AudioProcessorEditor> ed (proc.createEditor());
            ed->setSize (1000, 600);
            std::function<void (juce::Component&)> go = [&] (juce::Component& c)
            {
                if (auto* v = dynamic_cast<ptfx::ui::EffectView*> (&c)) if (tweak) v->setTweakOpen (true);
                for (auto* ch : c.getChildren()) go (*ch);
            };
            go (*ed);
            auto img = ed->createComponentSnapshot (ed->getLocalBounds(), true, 2.0f);
            juce::FileOutputStream os (out.getChildFile (tweak ? "10-freeze-hold-tweak.png" : "10-freeze-hold.png"));
            os.setPosition (0); os.truncate();
            juce::PNGImageFormat().writeImageToStream (img, os);
        }
    }
    // Crystal Echo with a vowel-like tone playing (Task 17): the strip shows live grains, Sync on so Splice and Delay read as notes
    {
        auto setp = [&] (const char* id, float v) { auto* q = proc.apvts.getParameter (id); q->setValueNotifyingHost (q->convertTo0to1 (v)); };
        setp ("effect", (float) (int) ptfx::EffectId::crystal);
        setp ("crystal_sync", 1.0f); setp ("crystal_delay", 300.0f); setp ("crystal_pspray", 900.0f); setp ("crystal_density", 5.0f); setp ("crystal_recycle", 45.0f);
        juce::AudioBuffer<float> buf (2, 512);
        juce::MidiBuffer midi;
        double ph = 0.0;
        for (int b = 0; b < 400; ++b)
        {
            for (int i = 0; i < 512; ++i)
            {
                ph += 2.0 * juce::MathConstants<double>::pi * 220.0 / 48000.0;
                const float v = 0.3f * (float) (std::sin (ph) + 0.5 * std::sin (2.0 * ph) + 0.25 * std::sin (3.0 * ph));
                buf.setSample (0, i, v); buf.setSample (1, i, v);
            }
            proc.processBlock (buf, midi);
        }
        for (int tweak = 0; tweak < 2; ++tweak)
        {
            std::unique_ptr<juce::AudioProcessorEditor> ed (proc.createEditor());
            ed->setSize (1000, 600);
            std::function<void (juce::Component&)> go = [&] (juce::Component& c)
            {
                if (auto* v = dynamic_cast<ptfx::ui::EffectView*> (&c)) if (tweak) v->setTweakOpen (true);
                for (auto* ch : c.getChildren()) go (*ch);
            };
            go (*ed);
            auto img = ed->createComponentSnapshot (ed->getLocalBounds(), true, 2.0f);
            juce::FileOutputStream os (out.getChildFile (tweak ? "7-crystal-playing-tweak.png" : "7-crystal-playing.png"));
            os.setPosition (0); os.truncate();
            juce::PNGImageFormat().writeImageToStream (img, os);
        }
    }
    return 0;
}
