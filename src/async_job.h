#pragma once

#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace x3d {

template <typename Result>
struct AsyncJob {
    std::mutex mutex;
    bool done = false;
    Result result;
};

// Runs `fn` on a detached worker thread and stores its result in a shared job
// object. The worker never touches UI state; the UI polls poll_job() from its
// own main-loop timer, so closing the window mid-flight is safe.
template <typename Result, typename Fn>
std::shared_ptr<AsyncJob<Result>> start_job(Fn&& fn) {
    auto job = std::make_shared<AsyncJob<Result>>();
    std::thread worker([job, fn = std::forward<Fn>(fn)]() mutable {
        Result value = fn();
        std::lock_guard<std::mutex> lock(job->mutex);
        job->result = std::move(value);
        job->done = true;
    });
    worker.detach();
    return job;
}

template <typename Result>
bool poll_job(const std::shared_ptr<AsyncJob<Result>>& job, Result& out) {
    if (!job) return false;
    std::lock_guard<std::mutex> lock(job->mutex);
    if (!job->done) return false;
    out = job->result;
    return true;
}

} // namespace x3d
