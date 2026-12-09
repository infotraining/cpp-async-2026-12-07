#ifndef THREAD_POOL_HPP
#define THREAD_POOL_HPP

#include "concurrent_queue.hpp"
#include "executor.hpp"

#include <thread>
#include <algorithm>
#include <vector>
#include <optional>
#include <cassert>
#include <condition_variable>
#include <utility>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <variant>

namespace AsyncLab
{
    namespace detail
    {
        template <typename T, typename StartWorker>
        void start_pool_workers(std::vector<std::thread>& threads, std::size_t count,
            ConcurrentQueue<T>& tasks, StartWorker&& start_worker)
        {
            threads.reserve(count);
            try
            {
                for (std::size_t i = 0; i < count; ++i)
                    threads.emplace_back(start_worker());
            }
            catch (...)
            {
                tasks.close();
                for (auto& thread : threads)
                    thread.join();
                throw;
            }
        }
    } // namespace detail

    class ThreadPool
    {
        using Task = std::move_only_function<void()>;

    public:
        class PoolExecutor
        {
        public:
            explicit PoolExecutor(ThreadPool& pool) noexcept : pool_(&pool) { }

            void on_work_started() const { pool_->start_work(); }
            void on_work_finished() const noexcept { pool_->finish_work(); }

            void post(std::coroutine_handle<> continuation) const
            {
                if (!pool_->tasks_.push([continuation] { continuation.resume(); }))
                    throw std::runtime_error("ThreadPool is closed");
            }

        private:
            ThreadPool* pool_;
        };

        PoolExecutor get_executor() noexcept { return PoolExecutor{*this}; }

        ThreadPool(size_t no_of_threads = 0)
        {
            if (no_of_threads == 0)
            {
                no_of_threads = (std::max)(1u, std::thread::hardware_concurrency());
            }

            assert(no_of_threads > 0);

            detail::start_pool_workers(threads_, no_of_threads, tasks_,
                [this] { return std::thread([this] { run(); }); });
        }

        ThreadPool(const ThreadPool&) = delete;
        ThreadPool& operator=(const ThreadPool&) = delete;

        ~ThreadPool()
        {
            // std::cout << "ThreadPool shutting down\n";
            tasks_.close();
            
            for (auto& thd : threads_)
            {
                if (thd.joinable())
                {
                    // std::cout << "Joining thread " << thd.get_id() << "\n";
                    thd.join();
                }
            }

            // std::cout << "ThreadPool shutdown complete\n";
            assert(tasks_.empty());
        }

        void join()
        {
            std::call_once(join_once_, [this] {
                {
                    std::unique_lock lock(work_mutex_);
                    work_finished_.wait(lock, [this] { return work_count_ == 0; });
                    work_closed_ = true;
                }
                tasks_.close();
                for (auto& thread : threads_)
                {
                    if (thread.joinable())
                        thread.join();
                }
            });
        }

        auto switch_to()
        {
            struct Awaitable
            {
                ThreadPool& pool_;

                bool await_ready() const noexcept { return false; }

                void await_suspend(std::coroutine_handle<> continuation)
                {
                    pool_.get_executor().post(continuation);
                }

                void await_resume() const noexcept { }
            };
            return Awaitable{*this};
        }

        template <typename F>
        decltype(auto) submit(F&& f)
        {
            using ReturnType = std::invoke_result_t<F>;
            using PackagedTask = std::packaged_task<ReturnType()>;

            PackagedTask ptask(std::forward<F>(f));
            auto future = ptask.get_future();

            [[maybe_unused]] bool result = tasks_.push(std::move(ptask));
            if (!result)
                throw std::runtime_error("ThreadPool is closed");

            return future;
        }

        template <typename F>
        auto run_async(F&& f)
        {
            using Function = std::decay_t<F>;
            using ReturnType = std::invoke_result_t<Function&>;
            static_assert(!std::is_reference_v<ReturnType>, "run_async does not support reference results");

            struct RunAwaitable
            {
                Function func_;
                ThreadPool& pool_;
                std::conditional_t<std::is_void_v<ReturnType>, std::monostate, std::optional<ReturnType>> result_;
                std::exception_ptr exception_;

                bool await_ready() const noexcept { return false; }

                void await_suspend(std::coroutine_handle<> awaiting_coroutine)
                {
                    auto task_wrapper = [this, awaiting_coroutine] () mutable {
                        try
                        {
                            if constexpr (std::is_void_v<ReturnType>)
                                std::invoke(func_);
                            else
                                result_.emplace(std::invoke(func_));
                        }
                        catch (...)
                        {
                            exception_ = std::current_exception();
                        }
                        awaiting_coroutine.resume();
                    };

                    if (!pool_.tasks_.push(std::move(task_wrapper)))
                        throw std::runtime_error("ThreadPool is closed");
                }

                auto await_resume()
                {
                    if (exception_)
                        std::rethrow_exception(exception_);
                    if constexpr (!std::is_void_v<ReturnType>)
                        return std::move(*result_);
                }
            };

            return RunAwaitable{std::forward<F>(f), *this};
        }

    private:
        ConcurrentQueue<Task> tasks_;
        std::vector<std::thread> threads_;
        std::mutex work_mutex_;
        std::condition_variable work_finished_;
        std::size_t work_count_ = 0;
        bool work_closed_ = false;
        std::once_flag join_once_;

        void start_work()
        {
            std::lock_guard lock(work_mutex_);
            if (work_closed_)
                throw std::runtime_error("ThreadPool is closed");
            ++work_count_;
        }

        void finish_work() noexcept
        {
            std::lock_guard lock(work_mutex_);
            assert(work_count_ > 0);
            if (--work_count_ == 0)
                work_finished_.notify_all();
        }

        void run()
        {
            // std::cout << "Thread " << std::this_thread::get_id() << " started\n";

            while (true)
            {
                std::optional<Task> task = tasks_.pop();
                if (task.has_value())
                {
                    // std::cout << "Thread " << std::this_thread::get_id() << " executing task\n";
                    (*task)();
                }
                else
                {
                    // std::cout << "Thread " << std::this_thread::get_id() << " received shutdown signal\n";
                    break;
                }
            }
            // std::cout << "Thread " << std::this_thread::get_id() << " stopping\n";
        }
    };
} // namespace AsyncLab

#endif // THREAD_POOL_HPP