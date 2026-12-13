#pragma once
#include "WorkspaceInspection.hpp"
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <thread>
#include <utility>

namespace BootstrapForge::CLI::Details
{
    // Request-owned pool, with at most one bounded wave queued at a time.
    // All workers are joined before request state is destroyed.
    class BatchWorkerPool final
    {
        using Task = std::packaged_task<WorkspaceInspectionResult()>;
        std::mutex Mutex;
        std::condition_variable Ready;
        std::deque<Task> Queue;
        bool Closing = false;
        std::vector<std::thread> Threads;
        void Close() noexcept
        {
            {
                std::lock_guard lock(Mutex);
                Closing = true;
            }
            Ready.notify_all();
            for (auto& thread : Threads)
                if (thread.joinable()) thread.join();
        }
    public:
        explicit BatchWorkerPool(std::size_t jobs)
        {
            try
            {
                Threads.reserve(jobs);
                for (std::size_t i = 0; i < jobs; ++i)
                    Threads.emplace_back([this] {
                        for (;;)
                        {
                            Task task;
                            {
                                std::unique_lock lock(Mutex);
                                Ready.wait(lock, [&] { return Closing || !Queue.empty(); });
                                if (Queue.empty()) return;
                                task = std::move(Queue.front());
                                Queue.pop_front();
                            }
                            task();
                        }
                    });
            }
            catch (...) { Close(); throw; }
        }
        ~BatchWorkerPool() { Close(); }
        BatchWorkerPool(const BatchWorkerPool&) = delete;
        BatchWorkerPool& operator=(const BatchWorkerPool&) = delete;
        template<class F>
        auto Submit(F&& work)
        {
            Task task(std::forward<F>(work));
            auto future = task.get_future();
            {
                std::lock_guard lock(Mutex);
                Queue.push_back(std::move(task));
            }
            Ready.notify_one();
            return future;
        }
    };
}
