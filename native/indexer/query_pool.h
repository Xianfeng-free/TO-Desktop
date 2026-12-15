// Persistent low-latency worker pool for parallel VolumeStore scans (zero per-query thread creation).
#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace atrium::index {

class QueryWorkerPool {
public:
    static constexpr size_t kMaxAutoThreads = 16;

    static QueryWorkerPool& Instance()
    {
        static QueryWorkerPool pool;
        return pool;
    }

    ~QueryWorkerPool()
    {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        workCv_.notify_all();
        for (std::thread& w : workers_) {
            if (w.joinable())
                w.join();
        }
    }

    QueryWorkerPool(const QueryWorkerPool&) = delete;
    QueryWorkerPool& operator=(const QueryWorkerPool&) = delete;

    size_t MaxThreads() const { return maxThreads_; }
    size_t SpawnCount() const { return spawnCount_.load(std::memory_order_relaxed); }

    std::unique_lock<std::mutex> AcquireSession() { return std::unique_lock<std::mutex>(dispatchMutex_); }

    // Runs fn(0..activeThreads-1) using persistent workers for 1..activeThreads-1 and the caller for 0.
    // Caller must hold the session lock from AcquireSession() when activeThreads > 1.
    template<class Fn> void ParallelRunLocked(size_t activeThreads, Fn&& fn)
    {
        if (activeThreads <= 1) {
            fn(0);
            return;
        }
        const size_t threads = std::min(activeThreads, maxThreads_);
        if (threads <= 1) {
            fn(0);
            return;
        }
        EnsureWorkersStarted(threads - 1);

        auto trampoline = [](void* raw, size_t threadIdx) { (*static_cast<Fn*>(raw))(threadIdx); };
        struct ActiveRunGuard {
            explicit ActiveRunGuard(QueryWorkerPool& p) : pool_(p) {}
            ActiveRunGuard(const ActiveRunGuard&) = delete;
            ActiveRunGuard& operator=(const ActiveRunGuard&) = delete;
            ~ActiveRunGuard()
            {
                std::unique_lock lock(pool_.mutex_);
                pool_.doneCv_.wait(lock, [this] { return pool_.remaining_.load(std::memory_order_acquire) == 0; });
                pool_.activeTask_ = nullptr;
                pool_.activeCtx_ = nullptr;
                pool_.activeCount_ = 0;
            }

        private:
            QueryWorkerPool& pool_;
        };

        {
            std::lock_guard lock(mutex_);
            activeTask_ = trampoline;
            activeCtx_ = &fn;
            activeCount_ = threads;
            remaining_.store(threads - 1, std::memory_order_release);
            ++generation_;
        }
        ActiveRunGuard runGuard(*this);
        workCv_.notify_all();

        fn(0);
    }

private:
    QueryWorkerPool()
    {
        const size_t hw = std::max<size_t>(1, std::thread::hardware_concurrency());
        maxThreads_ = std::clamp<size_t>(hw, 1, kMaxAutoThreads);
    }

    void EnsureWorkersStarted(size_t neededWorkers)
    {
        if (workers_.size() >= neededWorkers)
            return;
        uint64_t initialGen = 0;
        {
            std::lock_guard lock(mutex_);
            initialGen = generation_;
        }
        workers_.reserve(neededWorkers);
        while (workers_.size() < neededWorkers) {
            const size_t workerIndex = workers_.size() + 1;
            workers_.emplace_back([this, workerIndex, initialGen] { WorkerLoop(workerIndex, initialGen); });
            spawnCount_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void WorkerLoop(size_t workerIndex, uint64_t initialGen)
    {
        uint64_t seenGen = initialGen;
        for (;;) {
            void (*task)(void*, size_t) = nullptr;
            void* ctx = nullptr;
            size_t activeCount = 0;
            {
                std::unique_lock lock(mutex_);
                workCv_.wait(lock, [this, seenGen] { return stop_ || generation_ != seenGen; });
                if (stop_)
                    return;
                seenGen = generation_;
                task = activeTask_;
                ctx = activeCtx_;
                activeCount = activeCount_;
            }

            if (workerIndex < activeCount && task != nullptr) {
                struct WorkerTaskGuard {
                    explicit WorkerTaskGuard(QueryWorkerPool& p) : pool_(p) {}
                    WorkerTaskGuard(const WorkerTaskGuard&) = delete;
                    WorkerTaskGuard& operator=(const WorkerTaskGuard&) = delete;
                    ~WorkerTaskGuard()
                    {
                        if (pool_.remaining_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                            std::lock_guard lock(pool_.mutex_);
                            pool_.doneCv_.notify_one();
                        }
                    }

                private:
                    QueryWorkerPool& pool_;
                } taskGuard(*this);
                task(ctx, workerIndex);
            }
        }
    }

    size_t maxThreads_ = 1;
    std::mutex dispatchMutex_;
    std::mutex mutex_;
    std::condition_variable workCv_;
    std::condition_variable doneCv_;
    std::vector<std::thread> workers_;
    std::atomic<size_t> spawnCount_{0};
    std::atomic<size_t> remaining_{0};
    void (*activeTask_)(void*, size_t) = nullptr;
    void* activeCtx_ = nullptr;
    size_t activeCount_ = 0;
    uint64_t generation_ = 0;
    bool stop_ = false;
};

} // namespace atrium::index
