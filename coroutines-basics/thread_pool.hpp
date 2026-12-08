#include "concurrent_queue.hpp"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <coroutine>
#include <expected>
#include <iostream>
#include <list>
#include <map>
#include <mutex>
#include <numeric>
#include <queue>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <future>

namespace AsyncLab
{
    class ThreadPool
    {
        using Task = std::move_only_function<void()>;

        ConcurrentQueue<Task> tasks_;
        std::vector<std::thread> threads_;

    public:
        explicit ThreadPool(size_t no_of_threads = std::max(1u, std::thread::hardware_concurrency()))
        {
            for (size_t i = 0; i < no_of_threads; ++i)
            {
                threads_.emplace_back([this] { run(); });
            }
        }

        ThreadPool(const ThreadPool&) = delete;
        ThreadPool& operator=(const ThreadPool&) = delete;

        ~ThreadPool()
        {
            tasks_.close();

            for (auto& thd : threads_)
                thd.join();
        }

        template <typename TFunc, typename... TArgs>
        auto submit(TFunc&& func, TArgs&&... args) -> std::future<std::invoke_result_t<TFunc, TArgs...>>
        {
            using TResult = std::invoke_result_t<TFunc, TArgs...>;

            std::packaged_task<TResult(TArgs...)> pt(std::forward<TFunc>(func));
            std::future<TResult> f_result = pt.get_future();

            tasks_.push([pt = std::move(pt), ... args = std::forward<TArgs>(args)]() mutable { pt(args...); });

            return f_result;
        }

    private:
        void run()
        {
            while (true)
            {
                auto task = tasks_.pop();

                if (!task)
                    return;

                (*task)();
            }
        }
    };
} // namespace AsyncLab