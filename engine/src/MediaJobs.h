#pragma once
// One-off FFmpeg reads for the app: a file's length and audio format, a thumbnail,
// a piece of audio as a WAV. They run on threads of their own, so neither a slow
// disk nor a broken file holds up the thread that owns the engine's state.

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace xleth {

class MediaJobs
{
public:
    MediaJobs() = default;
    ~MediaJobs();   // stops every job, including one stuck in a read

    // request: { id, kind, path, timeoutMs, ... }. The time limit starts when a
    // thread picks the job up. Results come from takeFinished():
    //   "probe"  -> duration?, audio?: { sampleRate, channels, layout }
    //   "still"  -> jpeg (base64): the first picture, 320 wide
    //   "cover"  -> jpeg: the first picture of the second video stream, full size;
    //               or png: PNG cover art as it is, this FFmpeg has no PNG decoder
    //   "frame"  (seek)                   -> jpeg: that moment, fitted into 320x180
    //   "audio"  (output, start?, length?) -> writes a 16-bit WAV
    void start(nlohmann::json request);

    // The jobs that ended since the last call: [{ id, ok, error?, ... }]. Also ends
    // the ones past their limit, so call it for as long as any is running.
    nlohmann::json takeFinished();

private:
    struct Worker {
        std::thread thread;
        nlohmann::json id;                                  // null while idle
        std::chrono::steady_clock::time_point deadline;
        bool reported = false;                              // as timed out
    };
    void run(Worker& self);

    // The file picker asks for 4 at a time; the other 2 keep thumbnails moving.
    static constexpr size_t kMaxThreads = 6;

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<nlohmann::json> queue_;
    std::vector<std::unique_ptr<Worker>> workers_;
    size_t idle_ = 0;
    nlohmann::json finished_ = nlohmann::json::array();
    std::atomic<bool> stopping_ { false };
};

} // namespace xleth
