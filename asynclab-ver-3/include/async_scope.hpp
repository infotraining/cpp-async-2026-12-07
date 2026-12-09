#ifndef ASYNC_LAB_ASYNC_SCOPE_HPP
#define ASYNC_LAB_ASYNC_SCOPE_HPP

#include "executor.hpp"

#include <algorithm>
#include <coroutine>
#include <cstddef>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace AsyncLab
{
    class AsyncScopeError : public std::exception
    {
    public:
        explicit AsyncScopeError(std::vector<std::exception_ptr> errors) noexcept
            : errors_(std::move(errors)) { }

        const char* what() const noexcept override { return "AsyncScope failed"; }
        const std::vector<std::exception_ptr>& errors() const noexcept { return errors_; }

    private:
        std::vector<std::exception_ptr> errors_;
    };

    struct DefaultCompletion
    {
        void operator()() const noexcept { }
    };

    template <Executor TExecutor>
    class AsyncScope
    {
    public:
        template <typename Completion>
        AsyncScope(TExecutor executor, Completion&& completion)
            : executor_(std::move(executor)), completion_(std::forward<Completion>(completion)),
              work_guard_(executor_) { }

        AsyncScope(TExecutor executor)
            : AsyncScope(std::move(executor), DefaultCompletion{}) { }

        AsyncScope(const AsyncScope&) = delete;
        AsyncScope& operator=(const AsyncScope&) = delete;

        ~AsyncScope()
        {
            std::lock_guard lock(mutex_);
            if (remaining_ != 0 || joining_)
                std::terminate();
        }

        template <typename Factory>
            requires std::same_as<std::invoke_result_t<Factory&>, Task<void>>
        bool spawn(Factory&& factory)
        {
            std::size_t index;
            {
                std::lock_guard lock(mutex_);
                if (closed_)
                    throw std::logic_error("Cannot spawn into a closed AsyncScope");
                try
                {
                    index = errors_.size();
                    errors_.emplace_back();
                }
                catch (...)
                {
                    errors_[0] = std::current_exception();
                    closed_ = true;
                    return false;
                }
                ++remaining_;
            }

            try
            {
                auto task = std::invoke(factory);
                if (!task.handle())
                    throw std::invalid_argument("AsyncScope requires a valid Task");
                auto operation = complete_child(this, index, std::move(task));
                auto continuation = operation.release();
                try
                {
                    executor_.post(continuation);
                }
                catch (...)
                {
                    continuation.destroy();
                    throw;
                }
                return true;
            }
            catch (...)
            {
                child_finished(index, std::current_exception(), true);
                return false;
            }
        }

        void close()
        {
            std::lock_guard lock(mutex_);
            closed_ = true;
        }

        Task<void> join()
        {
            {
                std::lock_guard lock(mutex_);
                if (!closed_)
                    throw std::logic_error("Close AsyncScope before joining");
                if (joining_ || joined_)
                    throw std::logic_error("AsyncScope can only be joined once");
                joining_ = true;
            }

            co_await ChildrenFinished{*this};

            std::exception_ptr scheduling_error;
            try
            {
                co_await Schedule{executor_};
            }
            catch (...)
            {
                scheduling_error = std::current_exception();
            }

            std::exception_ptr completion_error;
            try
            {
                completion_();
            }
            catch (...)
            {
                completion_error = std::current_exception();
            }

            work_guard_.reset();
            std::vector<std::exception_ptr> errors;
            {
                std::lock_guard lock(mutex_);
                errors_[1] = std::move(scheduling_error);
                errors_[2] = std::move(completion_error);
                errors = std::move(errors_);
                joined_ = true;
                joining_ = false;
            }

            std::erase(errors, std::exception_ptr{});
            if (!errors.empty())
                throw AsyncScopeError{std::move(errors)};
        }

    private:
        struct ChildrenFinished
        {
            AsyncScope& scope;

            bool await_ready() const noexcept { return false; }
            bool await_suspend(std::coroutine_handle<> continuation)
            {
                std::lock_guard lock(scope.mutex_);
                if (scope.remaining_ == 0)
                    return false;
                scope.waiter_ = continuation;
                return true;
            }
            void await_resume() const noexcept { }
        };

        struct Schedule
        {
            TExecutor& executor;

            bool await_ready() const noexcept { return false; }
            void await_suspend(std::coroutine_handle<> continuation) { executor.post(continuation); }
            void await_resume() const noexcept { }
        };

        static detail::FutureTask complete_child(AsyncScope* scope, std::size_t index, Task<void> task)
        {
            std::exception_ptr error;
            try
            {
                auto owned_task = std::move(task);
                co_await owned_task;
            }
            catch (...)
            {
                error = std::current_exception();
            }
            scope->child_finished(index, std::move(error), false);
        }

        void child_finished(std::size_t index, std::exception_ptr error, bool startup_failure)
        {
            std::coroutine_handle<> waiter;
            {
                std::lock_guard lock(mutex_);
                errors_[index] = std::move(error);
                if (startup_failure)
                    closed_ = true;
                if (--remaining_ == 0)
                    waiter = std::exchange(waiter_, {});
            }
            if (waiter)
                waiter.resume();
        }

        TExecutor executor_;
        std::function<void()> completion_;
        WorkGuard<TExecutor> work_guard_;
        std::mutex mutex_;
        std::vector<std::exception_ptr> errors_ = std::vector<std::exception_ptr>(3);
        std::coroutine_handle<> waiter_;
        std::size_t remaining_ = 0;
        bool closed_ = false;
        bool joining_ = false;
        bool joined_ = false;
    };
} // namespace AsyncLab

#endif // ASYNC_LAB_ASYNC_SCOPE_HPP
