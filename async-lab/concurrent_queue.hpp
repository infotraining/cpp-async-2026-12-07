#pragma once

#include <condition_variable>
#include <expected>
#include <mutex>
#include <optional>
#include <queue>
#include <syncstream>
#include <iostream>

namespace AsyncLab
{
    enum class ConqueueStatus {
        Empty,
        Busy,
        Closed
    };

    template <typename T>
    class ConcurrentQueue
    {
        std::queue<T> q_;
        std::mutex m_;
        std::condition_variable cv_q_not_empty_;
        bool is_closed_{false};

    public:
        ConcurrentQueue() = default;

        ConcurrentQueue(const ConcurrentQueue&) = delete;
        ConcurrentQueue& operator=(const ConcurrentQueue&) = delete;

        void push(const T& value)
        {
            {
                std::lock_guard guard(m_);
                q_.push(value);
            }

            cv_q_not_empty_.notify_one();
        }

        void push(T&& value)
        {
            {
                std::lock_guard guard(m_);

                if (is_closed_)
                    throw std::logic_error("Queue is closed");

                q_.push(std::move(value));
            }

            cv_q_not_empty_.notify_one();
        }

        [[nodiscard]] std::optional<T> pop()
        {
            std::unique_lock guard(m_);
            cv_q_not_empty_.wait(guard, [this] { return !q_.empty() || is_closed_; });

            if (q_.empty())
                return std::nullopt;

            T value = std::move(q_.front());
            q_.pop();

            return value;
        }

        void close()
        {
            std::lock_guard guard{m_};
            is_closed_ = true;

            cv_q_not_empty_.notify_all();
        }

        [[nodiscard]] bool is_closed() const
        {
            std::lock_guard guard(m_);
            return is_closed_;
        }

        [[nodiscard]] std::expected<T, ConqueueStatus> try_pop()
        {
            std::unique_lock guard(m_, std::try_to_lock);

            if (guard.owns_lock())
            {
                if (is_closed_ && q_.empty())
                    return std::unexpected(ConqueueStatus::Closed);

                if (q_.empty())
                {
                    return std::unexpected(ConqueueStatus::Empty);
                }

                T value = std::move(q_.front());
                q_.pop();

                return value;
            }

            return std::unexpected(ConqueueStatus::Busy);
        }
    };

    inline std::osyncstream synced_cout()
    {
        return std::osyncstream(std::cout);
    }
} // namespace AsyncLab