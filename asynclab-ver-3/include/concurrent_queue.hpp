#ifndef CONCURRENT_QUEUE_HPP
#define CONCURRENT_QUEUE_HPP

#include <condition_variable>
#include <coroutine>
#include <exception>
#include <mutex>
#include <optional>
#include <queue>
#include <thread>
#include <utility>

namespace AsyncLab
{
    enum class ConqueueStatus 
    {
        Success,
        Empty,
        Closed,
        Busy
    };

    template <typename T>
    class ConcurrentQueue
    {
    public:
        class AsyncPopAwaitable;

    private:
        std::queue<T> q_;
        mutable std::mutex mtx_q_;
        std::condition_variable cv_q_not_empty_;
        bool is_closed_{false};
        AsyncPopAwaitable* async_head_ = nullptr;
        AsyncPopAwaitable* async_tail_ = nullptr;

    public:
        ConcurrentQueue()
        {
        }

        ConcurrentQueue(const ConcurrentQueue&) = delete;
        ConcurrentQueue& operator=(const ConcurrentQueue&) = delete;

        using value_type = T;

        class AsyncPopAwaitable
        {
        public:
            explicit AsyncPopAwaitable(ConcurrentQueue& queue) noexcept : queue_(queue) { }
            AsyncPopAwaitable(const AsyncPopAwaitable&) = delete;
            AsyncPopAwaitable& operator=(const AsyncPopAwaitable&) = delete;

            bool await_ready() const noexcept { return false; }

            bool await_suspend(std::coroutine_handle<> continuation)
            {
                std::lock_guard lock(queue_.mtx_q_);
                if (!queue_.q_.empty())
                {
                    value_.emplace(std::move(queue_.q_.front()));
                    queue_.q_.pop();
                    return false;
                }
                if (queue_.is_closed_)
                    return false;

                continuation_ = continuation;
                if (queue_.async_tail_)
                    queue_.async_tail_->next_ = this;
                else
                    queue_.async_head_ = this;
                queue_.async_tail_ = this;
                return true;
            }

            std::optional<T> await_resume()
            {
                return std::move(value_);
            }

        private:
            friend class ConcurrentQueue;
            ConcurrentQueue& queue_;
            std::optional<T> value_;
            std::coroutine_handle<> continuation_{};
            AsyncPopAwaitable* next_ = nullptr;
        };

        [[nodiscard]] AsyncPopAwaitable async_pop() noexcept
        {
            return AsyncPopAwaitable{*this};
        }

        /*
         * @brief Checks if the queue is empty.
         * @return true if the queue is empty, false otherwise.
         */
        bool empty() const
        {
            std::lock_guard lock(mtx_q_);
            return q_.empty();
        }

        /*
         * @brief Pushes a value into the queue.
         * @param value The value to be pushed.
         * @return true if the value was pushed, false if the queue is closed.
         */
        bool push(const T& value)
        {
            return push_impl(value);
        }

        /*
         * @brief Pushes a value into the queue.
         * @param value The value to be pushed.
         * @return true if the value was pushed, false if the queue is closed.
         */
        bool push(T&& value)
        {
            return push_impl(std::move(value));
        }

        /*
         * @brief Pops a value from the queue. Blocks if the queue is empty.
         * @return An optional containing the popped value, or std::nullopt if the queue is closed.
         * @note If the queue is closed and empty, returns std::nullopt. If the queue is closed but not empty, pops all remaining items before returning std::nullopt on the next call.
         */
        [[nodiscard]] std::optional<T> pop()
        {
            std::unique_lock lock(mtx_q_);

            auto open_and_not_empty = [this] { return !q_.empty() || is_closed_; };
            cv_q_not_empty_.wait(lock, open_and_not_empty);

            if (q_.empty() && is_closed_)
                return std::nullopt;

            T value = std::move(q_.front());
            q_.pop();
            return value;
        }

        /*
         * @brief Tries to pop a value from the queue. Does not block.
         * @param value The value to be popped.
         * @return Success for a value, Empty or Closed for an empty queue, or Busy if locked.
         */
        [[nodiscard]] ConqueueStatus try_pop(T& value)
        {
            std::unique_lock lock(mtx_q_, std::try_to_lock);

            if (!lock.owns_lock())
                return ConqueueStatus::Busy;

            if (q_.empty())
                return is_closed_ ? ConqueueStatus::Closed : ConqueueStatus::Empty;

            value = std::move(q_.front());
            q_.pop();
            return ConqueueStatus::Success;
        }

        /*
         * @brief Closes the queue. After calling this method, no more items can be pushed into the queue, and
         * all waiting pop operations will be unblocked and return std::nullopt if the queue is empty.
         * If the queue is not empty when closed, pop operations will continue to return items until the queue is empty, after which they will return std::nullopt.
         */
        void close()
        {
            AsyncPopAwaitable* waiters;
            {
                std::lock_guard lock(mtx_q_);
                is_closed_ = true;
                waiters = std::exchange(async_head_, nullptr);
                async_tail_ = nullptr;
            }
            cv_q_not_empty_.notify_all();
            std::exception_ptr error;
            while (waiters)
            {
                auto* next = waiters->next_;
                auto continuation = waiters->continuation_;
                try
                {
                    continuation.resume();
                }
                catch (...)
                {
                    if (!error)
                        error = std::current_exception();
                }
                waiters = next;
            }
            if (error)
                std::rethrow_exception(error);
        }

        /*
         * @brief Checks if the queue is closed.
         * @return true if the queue is closed, false otherwise.
         */
        bool is_closed() const
        {
            std::lock_guard lock(mtx_q_);
            return is_closed_;
        }

    private:
        template <typename U>
        bool push_impl(U&& value)
        {
            std::coroutine_handle<> continuation;
            {
                std::lock_guard lock(mtx_q_);
                if (is_closed_)
                    return false;

                if (async_head_)
                {
                    auto* waiter = async_head_;
                    waiter->value_.emplace(std::forward<U>(value));
                    async_head_ = waiter->next_;
                    if (!async_head_)
                        async_tail_ = nullptr;
                    continuation = waiter->continuation_;
                }
                else
                {
                    q_.push(std::forward<U>(value));
                    cv_q_not_empty_.notify_one();
                }
            }
            if (continuation)
                continuation.resume();
            return true;
        }
    };
} // namespace AsyncLab

#endif // CONCURRENT_QUEUE_HPP