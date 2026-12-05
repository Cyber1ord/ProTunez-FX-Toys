// ProTunez FX Toys — IR loading for Space (v0.6 Task 19, Ruling 17). JUCE side: file reading, a loader thread and the hand-over of kernels.
// Reads WAV / AIFF / FLAC (1, 2 or 4 channels), resamples to the session rate, shapes (Start, Size, Decay, Damp, Reverse), normalises to equal energy
// and builds the partitioned kernel on the loader thread. The audio thread only ever sees the finished kernel (Space::setKernel).
// A missing or unreadable user file plays the first bundled IR and says so. The bundled IRs come from IrLibrary (Task 20): the files in the bundle, or the same IR rendered in memory.
#pragma once
#include "DSP/IrTools.h"
#include "DSP/Space.h"
#include "IrLibrary.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <memory>
#include <optional>
#include <vector>

namespace ptfx
{
class IrLoader : private juce::Thread
{
public:
    static constexpr int kBundledCount = 8;
    static constexpr double kMaxSeconds = 20.0, kMaxSecondsFourCh = 10.0;
    /** The `space_ir` choice names, in index order. */
    static const char* bundledName (int index);

    struct Request
    {
        bool user = false;           // false: the bundled IR `bundledIndex`; true: the file `path`
        int bundledIndex = 0;
        juce::String path;
        double sr = 48000.0;         // the session rate
        int B = 1024;                // Space::partitionFor (sr)
        irtools::Shape shape;
    };

    struct Result
    {
        std::unique_ptr<IrKernel> kernel; // null when B is not a valid partition size
        irtools::Channels ir;             // the shaped IR as the kernel was built (session rate)
        juce::String message;             // "" = nothing to say
        juce::String fileName;            // the file that was asked for ("" for a bundled IR)
        bool missing = false;             // the user file does not exist
        bool fallback = false;            // the first bundled IR was used instead
        bool cut = false;                 // the IR was longer than the limit
        IrLibrary::Source librarySource = IrLibrary::Source::none; // where a bundled IR came from (none for a user file)
        juce::String libraryMessage;      // IrLibrary's message for a bundled IR ("" = read from the bundle file)
        double rt60 = 0.0;                // of the shaped IR (before Reverse), 0 = not measurable
        int channels = 0, length = 0;
    };

    /** Synchronous (any thread but the audio thread): everything above in one go. */
    static Result load (const Request&);

    IrLoader();
    ~IrLoader() override;

    /** Message thread: asks for an IR; a request that has not started yet is replaced (the latest wins). */
    void request (const Request&);
    /** Message thread: a finished result, if there is one. */
    bool takeResult (Result&);
    bool busy() const { return working.load(); }
    /** True while a finished result waits for takeResult()/pump(). */
    bool hasResult() const { const juce::ScopedLock sl (lock); return ready != nullptr; }
    /** The loader thread's id (the only thread that touches IrLibrary and the file system). */
    juce::Thread::ThreadID loaderThreadId() const { return getThreadId(); }
    /** Message thread: gives a finished kernel to Space and frees every kernel the audio thread has let go of. The loader owns the kernels until then.
        Returns true when a new result arrived (its details are in `last()`). */
    bool pump (Space& space);
    /** Message thread, audio STOPPED (prepareToPlay): drops the waiting request and result, waits for a build that is running, takes every kernel back
        from `space` (waiting or retired) and frees all of them. Afterwards the engine must be prepared again (Space::prepare clears its convolvers). */
    void releaseAll (Space& space);
    /** The details of the result pump() handed over last (the kernel in it is gone). */
    const Result& last() const { return lastResult; }
    /** Kernels still owned by the loader (in use or waiting). The caller must have stopped the audio thread before the loader is destroyed. */
    size_t ownedKernels() const { return owned.size(); }

private:
    void run() override;

    mutable juce::CriticalSection lock;
    std::optional<Request> pending;
    std::unique_ptr<Result> ready;
    std::atomic<bool> working { false };
    std::vector<std::unique_ptr<IrKernel>> owned;
    Result lastResult;
};
}
