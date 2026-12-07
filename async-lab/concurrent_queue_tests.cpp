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
    bool is_closed_;

public:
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

TEST_CASE("Concurrent Queue")
{
    ConcurrentQueue<int> queue;

    auto producer = [&queue] {
        queue.push(42);
        queue.push(665);
        queue.close();
    };

    auto consumer = [&queue] {
        std::optional<int> item;

        item = queue.pop(); // blocking pop - blocks current thread waiting for items to consume
        if (item)
            std::cout << "Item popped " << item.value() << "\n";
        else
            std::cout << "Queue is closed\n";

        std::expected<int, ConqueueStatus> result = queue.try_pop(); // non-blocking operation

        if (result)
        {
            std::cout << "Item popped: " << *result << "\n";
        }
        else
        {
            std::cout << "Pop failed: " << static_cast<int>(result.error()) << "\n";
        }
    };

    {
        std::jthread thd_producer(producer);
        std::jthread thd_consumer_1(consumer);
        std::jthread thd_consumer_2(consumer);
    }
}
