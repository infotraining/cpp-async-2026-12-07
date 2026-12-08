#pragma once

#include <coroutine>
#include <exception>
#include <optional>

namespace AsyncLab
{
    namespace Details
    {
        template <typename T>
        struct PromiseBase
        {
            std::optional<T> result_;

            void return_value(T value)
            {
                result_ = std::move(value);
            }

            T&& result() noexcept
            {
                return std::move(result_.value());
            }
        };

        template <>
        struct PromiseBase<void>
        {
            void return_void() { }
        };
    } // namespace Details

    template <typename T = void>
    class Task
    {
    public:
        struct promise_type : Details::PromiseBase<T>
        {
            std::exception_ptr eptr_;
            std::coroutine_handle<> continuation_handle_{nullptr};

            Task<T> get_return_object()
            {
                return Task(std::coroutine_handle<promise_type>::from_promise(*this));
            }

            std::suspend_always initial_suspend() { return {}; }

            struct FinalAwaiter
            {   
                bool await_ready() const noexcept { return false; }

                template <typename TPromise>
                std::coroutine_handle<> await_suspend(std::coroutine_handle<TPromise> handle) const noexcept
                {
                    if (auto continuation_handle = handle.promise().continuation_handle_; continuation_handle)
                    {
                        return continuation_handle;
                    }

                    return std::noop_coroutine();
                }

                void await_resume() const noexcept {}
            };

            FinalAwaiter final_suspend() noexcept { return {}; }

            void unhandled_exception()
            {
                eptr_ = std::current_exception();
            }

            void set_continuation(std::coroutine_handle<> continuation_handle) noexcept
            {
                continuation_handle_ = continuation_handle;
            }
        };

        explicit Task(std::coroutine_handle<promise_type> h)
            : handle_{h}
        { }

        Task(const Task&) = delete;
        Task& operator=(const Task&) = delete;

        ~Task()
        {
            if (handle_)
                handle_.destroy(); // deallocation of coroutine frame
        }

        bool resume()
        {
            if (!handle_ || handle_.done())
                return false;

            handle_.resume(); // resuming suspended coroutine
            return true;
        }

        T result()
        {
            auto& promise = handle_.promise();

            if (promise.eptr_)
            {
                std::rethrow_exception(promise.eptr_);
            }

            if constexpr (!std::is_same_v<T, void>)
                return promise.result();
            else
                return;
        }

        //////////////////////////////////////////////////////////////
        // Awaitable

        bool await_ready() const noexcept
        {
            return false;
        }

        std::coroutine_handle<> await_suspend(std::coroutine_handle<> awaiting_coroutine)
        {
            handle_.promise().set_continuation(awaiting_coroutine);

            return handle_; // start of awaited coroutine
        }

        auto await_resume()
        {
            return result();
        }

    private:
        std::coroutine_handle<promise_type> handle_; // pointer to coroutine frame with promise object
    };
} // namespace AsyncLab