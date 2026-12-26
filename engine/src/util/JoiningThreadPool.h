#pragma once

#include <juce_core/juce_core.h>

#include <mutex>
#include <vector>

// ─── JoiningThreadPool ───────────────────────────────────────────────────────
// A juce::ThreadPool whose destructor waits for its workers, however long that
// takes. Use it for every pool that is ever destroyed.
//
// juce::~ThreadPool gives each worker 500 ms to leave (5.5 s if it is inside a
// job) and then calls TerminateThread. On a busy PC a low-priority worker can go
// that long without the CPU. A thread killed while Windows is still starting it
// takes the DLL loader's lock with it, and one killed inside malloc takes the
// heap's: from then on every thread that exits (or allocates) waits forever, and
// the process hangs in some unrelated join().

namespace xleth::util {

class JoiningThreadPool : public juce::ThreadPool
{
public:
    using juce::ThreadPool::ThreadPool;

    ~JoiningThreadPool()
    {
        removeAllJobs(/*interruptRunningJobs=*/true, /*timeOutMs=*/-1);

        // JUCE keeps its worker objects private, so each worker hands itself in:
        // one job per worker, and a worker that has run one leaves its loop, so
        // no worker can take two.
        std::mutex                 mutex;
        std::vector<juce::Thread*> leaving;
        const auto numWorkers = static_cast<size_t>(getNumThreads());
        for (size_t i = 0; i < numWorkers; ++i)
            addJob([&] {
                auto* const worker = juce::Thread::getCurrentThread();
                worker->signalThreadShouldExit();
                std::lock_guard<std::mutex> lock(mutex);
                leaving.push_back(worker);
            });

        const auto allLeaving = [&] {
            std::lock_guard<std::mutex> lock(mutex);
            return leaving.size() == numWorkers;
        };
        while (!allLeaving())
            juce::Thread::sleep(1);
        for (juce::Thread* worker : leaving)
            worker->waitForThreadToExit(-1);
        // ~ThreadPool now finds no running thread, so it has nothing to kill.
    }
};

} // namespace xleth::util
