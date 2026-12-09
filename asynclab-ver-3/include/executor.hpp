#ifndef ASYNC_LAB_EXECUTOR_HPP
#define ASYNC_LAB_EXECUTOR_HPP

#include "task.hpp"

#include <concepts>
#include <coroutine>
#include <exception>
#include <future>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace AsyncLab
{
    template <typename T>
    concept Executor = std::copy_constructible<T> && requires(const T& executor, std::coroutine_handle<> continuation) {
        { executor.post(continuation) } -> std::same_as<void>;
        { executor.on_work_started() } -> std::same_as<void>;
        { executor.on_work_finished() } noexcept -> std::same_as<void>;
    };

    template <Executor TExecutor>
    class WorkGuard
    {
    public:
        explicit WorkGuard(TExecutor executor) : executor_(std::move(executor))
        {
            executor_.on_work_started();
            owns_work_ = true;
        }

        WorkGuard(const WorkGuard& other) : executor_(other.executor_)
        {
            if (other.owns_work_)
            {
                executor_.on_work_started();
                owns_work_ = true;
            }
        }

        WorkGuard(WorkGuard&& other) noexcept(std::is_nothrow_move_constructible_v<TExecutor>)
            : executor_(std::move(other.executor_)), owns_work_(std::exchange(other.owns_work_, false))
        {
        }

        WorkGuard& operator=(const WorkGuard&) = delete;
        WorkGuard& operator=(WorkGuard&&) = delete;

        ~WorkGuard() { reset(); }

        void reset() noexcept
        {
            if (std::exchange(owns_work_, false))
                executor_.on_work_finished();
        }

    private:
        TExecutor executor_;
        bool owns_work_ = false;
    };

    namespace detail
    {
        class FutureTask
        {
        public:
            struct promise_type
            {
                FutureTask get_return_object() noexcept
                {
                    return FutureTask{std::coroutine_handle<promise_type>::from_promise(*this)};
                }

                std::suspend_always initial_suspend() const noexcept { return {}; }
                std::suspend_never final_suspend() const noexcept { return {}; }
                void return_void() const noexcept { }
                void unhandled_exception() const noexcept { std::terminate(); }
            };

            explicit FutureTask(std::coroutine_handle<promise_type> handle) noexcept : handle_(handle) { }
            FutureTask(const FutureTask&) = delete;
            FutureTask& operator=(const FutureTask&) = delete;

            ~FutureTask()
            {
                // fallback for destroying the coroutine if it wasn't released
                if (handle_)
                    handle_.destroy();
            }

            std::coroutine_handle<> release() noexcept
            {
                return std::exchange(handle_, {});
            }

        private:
            std::coroutine_handle<promise_type> handle_;
        };

        template <typename T, typename TWorkGuard>
        FutureTask complete_task(Task<T> task, std::promise<T> promise, TWorkGuard work_guard)
        {
            (void)work_guard;
            try
            {
                if constexpr (std::is_void_v<T>)
                {
                    {
                        auto owned_task = std::move(task);
                        co_await owned_task;
                    }
                    promise.set_value();
                }
                else
                {
                    std::optional<T> result;
                    {
                        auto owned_task = std::move(task);
                        result.emplace(co_await owned_task);
                    }
                    promise.set_value(std::move(*result));
                }
            }
            catch (...)
            {
                promise.set_exception(std::current_exception());
            }
        }
    } // namespace detail

    template <Executor TExecutor, typename T>
    std::future<T> run_async(TExecutor executor, Task<T>&& task)
    {
        if (!task.handle())
            throw std::invalid_argument("run_async requires a valid Task");

        std::promise<T> promise;
        auto future = promise.get_future();
        WorkGuard work_guard{executor};
        auto operation = detail::complete_task(std::move(task), std::move(promise), std::move(work_guard));
        auto continuation = operation.release();
        try
        {
            executor.post(continuation);
        }
        catch (...)
        {
            continuation.destroy();
            throw;
        }
        return future;
    }
} // namespace AsyncLab

#endif // ASYNC_LAB_EXECUTOR_HPP
