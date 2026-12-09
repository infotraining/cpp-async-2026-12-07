#ifndef ASYNC_LAB_IO_CONTEXT_HPP
#define ASYNC_LAB_IO_CONTEXT_HPP

#include "executor.hpp"

#include <coroutine>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <uv.h>

namespace AsyncLab
{
    class IoContext
    {
    public:
        class IoExecutor
        {
        public:
            explicit IoExecutor(IoContext& context) noexcept : context_(&context) { }

            void on_work_started() const { context_->start_work(); }
            void on_work_finished() const noexcept { context_->release_work(); }

            void post(std::coroutine_handle<> continuation) const
            {
                context_->post([continuation] { continuation.resume(); });
            }

        private:
            IoContext* context_;
        };

        IoExecutor get_executor() noexcept { return IoExecutor{*this}; }

        IoContext()
        {
            int error = uv_loop_init(&loop_);
            if (error < 0)
                throw std::runtime_error(uv_strerror(error));

            wakeup_.data = this;
            error = uv_async_init(&loop_, &wakeup_, [](uv_async_t* handle) {
                static_cast<IoContext*>(handle->data)->dispatch();
            });
            if (error < 0)
            {
                uv_loop_close(&loop_);
                throw std::runtime_error(uv_strerror(error));
            }
            uv_unref(reinterpret_cast<uv_handle_t*>(&wakeup_));
        }

        IoContext(const IoContext&) = delete;
        IoContext& operator=(const IoContext&) = delete;

        ~IoContext()
        {
            uv_close(reinterpret_cast<uv_handle_t*>(&wakeup_), nullptr);
            uv_run(&loop_, UV_RUN_DEFAULT);
            if (uv_loop_close(&loop_) != 0)
                std::terminate();
        }

        uv_loop_t* get_native_handle() noexcept { return &loop_; }

        void run()
        {
            drain_until_idle_ = true;
            uv_ref(reinterpret_cast<uv_handle_t*>(&wakeup_));
            const int error = uv_async_send(&wakeup_);
            if (error < 0)
            {
                uv_unref(reinterpret_cast<uv_handle_t*>(&wakeup_));
                drain_until_idle_ = false;
                throw std::runtime_error(uv_strerror(error));
            }
            uv_run(&loop_, UV_RUN_DEFAULT);
            uv_unref(reinterpret_cast<uv_handle_t*>(&wakeup_));
            drain_until_idle_ = false;
        }

        void run_until_stopped()
        {
            uv_ref(reinterpret_cast<uv_handle_t*>(&wakeup_));
            uv_run(&loop_, UV_RUN_DEFAULT);
            uv_unref(reinterpret_cast<uv_handle_t*>(&wakeup_));
        }

        void stop()
        {
            post([this] { uv_stop(&loop_); });
        }

        auto switch_to()
        {
            struct Awaitable
            {
                IoContext& context_;

                bool await_ready() const noexcept { return false; }

                void await_suspend(std::coroutine_handle<> continuation)
                {
                    context_.get_executor().post(continuation);
                }

                void await_resume() const noexcept { }
            };
            return Awaitable{*this};
        }

    private:
        void start_work()
        {
            std::lock_guard lock(mutex_);
            ++work_count_;
            const int error = uv_async_send(&wakeup_);
            if (error < 0)
            {
                --work_count_;
                throw std::runtime_error(uv_strerror(error));
            }
        }

        void release_work() noexcept
        {
            std::lock_guard lock(mutex_);
            --work_count_;
            if (uv_async_send(&wakeup_) < 0)
                std::terminate();
        }

        void post(std::function<void()> callback)
        {
            std::lock_guard lock(mutex_);
            callbacks_.push_back(std::move(callback));
            const int error = uv_async_send(&wakeup_);
            if (error < 0)
            {
                callbacks_.pop_back();
                throw std::runtime_error(uv_strerror(error));
            }
        }

        void dispatch()
        {
            std::deque<std::function<void()>> callbacks;
            {
                std::lock_guard lock(mutex_);
                callbacks.swap(callbacks_);
            }
            while (!callbacks.empty())
            {
                auto callback = std::move(callbacks.front());
                callbacks.pop_front();
                callback();
            }
            if (drain_until_idle_)
            {
                std::lock_guard lock(mutex_);
                if (work_count_ == 0 && callbacks_.empty())
                    uv_unref(reinterpret_cast<uv_handle_t*>(&wakeup_));
                else
                    uv_ref(reinterpret_cast<uv_handle_t*>(&wakeup_));
            }
        }

        uv_loop_t loop_{};
        uv_async_t wakeup_{};
        std::mutex mutex_;
        std::deque<std::function<void()>> callbacks_;
        std::size_t work_count_ = 0;
        bool drain_until_idle_ = false;
    };
} // namespace AsyncLab

#endif // ASYNC_LAB_IO_CONTEXT_HPP
