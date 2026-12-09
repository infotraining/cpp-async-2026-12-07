#ifndef DELAY_HPP
#define DELAY_HPP

#include "io_context.hpp"

#include <chrono>
#include <coroutine>
#include <cstdint>
#include <stdexcept>
#include <uv.h>

namespace AsyncLab
{
    namespace Helpers
    {
        class Immovable
        {
        public:
            Immovable() = default;
            Immovable(const Immovable&) = delete;
            Immovable& operator=(const Immovable&) = delete;
        };

    } // namespace Helpers

    inline auto delay(IoContext& io_context, std::chrono::milliseconds duration)
    {
        struct DelayAwaitable : Helpers::Immovable
        {
            IoContext& io_context_;
            std::uint64_t timeout_ms_;
            uv_timer_t timer_{};
            std::coroutine_handle<> awaiting_coroutine_{};
            int error_ = 0;

            DelayAwaitable(IoContext& io_context, std::chrono::milliseconds duration)
                : io_context_(io_context)
                , timeout_ms_(duration.count() > 0 ? static_cast<std::uint64_t>(duration.count()) : 0)
            {
            }

            bool await_ready() const noexcept { return timeout_ms_ == 0; }

            bool await_suspend(std::coroutine_handle<> awaiting_coroutine) noexcept
            {
                error_ = uv_timer_init(io_context_.get_native_handle(), &timer_);
                if (error_ < 0)
                {
                    return false;
                }

                awaiting_coroutine_ = awaiting_coroutine;
                timer_.data = this;

                error_ = uv_timer_start(&timer_, [](uv_timer_t* handle) { static_cast<DelayAwaitable*>(handle->data)->close_timer(); }, timeout_ms_, 0);

                if (error_ < 0)
                {
                    close_timer();
                }
                return true;
            }

            void await_resume()
            {
                if (error_ < 0)
                {
                    throw std::runtime_error(uv_strerror(error_));
                }
            }

            void close_timer() noexcept
            {
                uv_close(reinterpret_cast<uv_handle_t*>(&timer_), [](uv_handle_t* handle) {
                    auto* awaitable = static_cast<DelayAwaitable*>(handle->data);
                    awaitable->awaiting_coroutine_.resume();
                });
            }
        };

        return DelayAwaitable(io_context, duration);
    }
} // namespace AsyncLab
#endif // DELAY_HPP