#include "concurrent_queue.hpp"
#include "task.hpp"
#include "thread_pool.hpp"

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <future>
#include <iostream>
#include <list>
#include <map>
#include <memory>
#include <numeric>
#include <semaphore>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace AsyncLab;
using namespace std::literals;

TEST_CASE("ConcurrentQueue - basic operations")
{
    ConcurrentQueue<int> queue;

    SECTION("push and pop")
    {
        queue.push(1);
        queue.push(2);
        queue.push(3);

        std::optional<int> value;
        value = queue.pop();
        REQUIRE(value.has_value());
        REQUIRE(value.value() == 1);

        value = queue.pop();
        REQUIRE(value.has_value());
        REQUIRE(value.value() == 2);

        value = queue.pop();
        REQUIRE(value.has_value());
        REQUIRE(value.value() == 3);
    }

    SECTION("try_pop")
    {
        queue.push(10);
        int value;

        ConqueueStatus errc = queue.try_pop(value);
        REQUIRE(errc == ConqueueStatus::Success);
        REQUIRE(value == 10);

        errc = queue.try_pop(value);
        REQUIRE(errc == ConqueueStatus::Empty);
    }

    SECTION("empty")
    {
        REQUIRE(queue.empty());

        queue.push(42);
        REQUIRE_FALSE(queue.empty());

        int value;
        std::optional<int> opt_value = queue.pop();
        REQUIRE(queue.empty());
    }

    SECTION("close")
    {
        SECTION("push after close")
        {
            queue.close();
            bool result = queue.push(100);
            REQUIRE_FALSE(result);
        }

        SECTION("try_pop after close")
        {
            queue.close();
            int value;
            ConqueueStatus errc = queue.try_pop(value);
            REQUIRE(errc == ConqueueStatus::Closed);
        }

        SECTION("try_pop drains a closed queue")
        {
            REQUIRE(queue.push(1));
            REQUIRE(queue.push(2));
            queue.close();

            int value = 0;
            REQUIRE(queue.try_pop(value) == ConqueueStatus::Success);
            REQUIRE(value == 1);
            REQUIRE(queue.try_pop(value) == ConqueueStatus::Success);
            REQUIRE(value == 2);
            REQUIRE(queue.try_pop(value) == ConqueueStatus::Closed);
            REQUIRE(value == 2);
        }

        SECTION("pop after close")
        {
            queue.close();
            std::optional<int> value = queue.pop();
            REQUIRE_FALSE(value.has_value());
        }

        SECTION("close on non-empty queue")
        {
            queue.push(1);
            queue.push(2);
            queue.close();

            std::optional<int> value = queue.pop();
            REQUIRE(value.has_value());
            REQUIRE(value.value() == 1);

            value = queue.pop();
            REQUIRE(value.has_value());
            REQUIRE(value.value() == 2);

            value = queue.pop();
            REQUIRE_FALSE(value.has_value());

            ConqueueStatus errc = queue.try_pop(value.emplace());
            REQUIRE(errc == ConqueueStatus::Closed);
        }

		SECTION("all waiting threads are unblocked on close")
		{
			std::thread t1([&queue] {
				std::optional<int> value = queue.pop();
				REQUIRE_FALSE(value.has_value());
			});

			std::thread t2([&queue] {
				std::optional<int> value = queue.pop();
				REQUIRE_FALSE(value.has_value());
			});

			std::this_thread::sleep_for(200ms);
			queue.close();

			t1.join();
			t2.join();
		}
    }

    SECTION("push & pop - multithreading")
    {
        const int num_items = 100;

        int items_pushed = 0;
        int items_popped = 0;

        std::thread producer([&queue, &items_pushed, num_items] {
			for (int i = 0; i < num_items; ++i) {
				queue.push(i);
				++items_pushed;
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			} });

        std::thread consumer([&queue, &items_popped, num_items] {
			for (int i = 0; i < num_items; ++i) {
				std::optional<int> value = queue.pop();
				REQUIRE(value.has_value());
				++items_popped;
			} });

        producer.join();

        queue.close();

        consumer.join();

        REQUIRE(items_pushed == num_items);
    }
}

TEST_CASE("ConcurrentQueue - close in multithreading")
{
    ConcurrentQueue<int> queue;

    std::atomic<int> items_popped{0};

    std::thread producer([&queue] {
		for (int i = 0; i < 50; ++i) {
			queue.push(i);
			std::this_thread::sleep_for(5ms);
		} 

		queue.close();
	});

    std::thread consumer([&queue, &items_popped] {
        while (true)
        {
            std::this_thread::sleep_for(10ms);
            std::optional<int> value = queue.pop();
            if (!value.has_value())
            {
                break;
            }
            ++items_popped;
        }
    });

    producer.join();
    consumer.join();

    REQUIRE(items_popped == 50);
	REQUIRE(queue.empty());
	REQUIRE(queue.is_closed());
}

TEST_CASE("ConcurrentQueue async_pop handles buffered values and closure", "[concurrent_queue][async]")
{
    ConcurrentQueue<int> queue;
    REQUIRE(queue.push(1));
    REQUIRE(queue.push(2));
    queue.close();

    auto consume = [&]() -> Task<std::optional<int>> {
        co_return co_await queue.async_pop();
    };
    auto first = consume();
    auto second = consume();
    auto end = consume();
    first.handle().resume();
    second.handle().resume();
    end.handle().resume();

    REQUIRE(first.handle().done());
    REQUIRE(second.handle().done());
    REQUIRE(end.handle().done());
    REQUIRE(first.await_resume() == 1);
    REQUIRE(second.await_resume() == 2);
    REQUIRE_FALSE(end.await_resume());
}

TEST_CASE("ConcurrentQueue async_pop resumes FIFO waiters on push and close", "[concurrent_queue][async]")
{
    ConcurrentQueue<int> queue;
    std::thread::id resumed_on;
    auto consume = [&]() -> Task<std::optional<int>> {
        auto value = co_await queue.async_pop();
        resumed_on = std::this_thread::get_id();
        co_return value;
    };
    auto first = consume();
    auto second = consume();
    auto third = consume();
    
    // start all consumers before any values are pushed
    first.handle().resume();
    second.handle().resume();
    third.handle().resume();
    REQUIRE_FALSE(first.handle().done());
    REQUIRE_FALSE(second.handle().done());
    REQUIRE_FALSE(third.handle().done());

    std::thread::id producer_thread;
    std::thread producer([&] {
        producer_thread = std::this_thread::get_id();
        queue.push(42);
    });
    producer.join();
    REQUIRE(resumed_on == producer_thread);
    REQUIRE(first.handle().done());
    REQUIRE_FALSE(second.handle().done());
    REQUIRE_FALSE(third.handle().done());
    REQUIRE(first.await_resume() == 42);

    queue.close();
    REQUIRE(resumed_on == std::this_thread::get_id());
    REQUIRE(second.handle().done());
    REQUIRE(third.handle().done());
    REQUIRE_FALSE(second.await_resume());
    REQUIRE_FALSE(third.await_resume());
    REQUIRE_FALSE(queue.push(99));
}

TEST_CASE("ConcurrentQueue async_pop supports reentrant and move-only values", "[concurrent_queue][async]")
{
    ConcurrentQueue<std::unique_ptr<int>> queue;
    auto consume = [&]() -> Task<std::unique_ptr<int>> {
        auto value = co_await queue.async_pop();
        queue.push(std::make_unique<int>(84));
        co_return std::move(*value);
    };
    auto task = consume();
    task.handle().resume();
    REQUIRE_FALSE(task.handle().done());

    REQUIRE(queue.push(std::make_unique<int>(42)));
    REQUIRE(task.handle().done());
    REQUIRE(*task.await_resume() == 42);
    auto next = queue.pop();
    REQUIRE(**next == 84);
}

TEST_CASE("ConcurrentQueue async_pop keeps waiter when a copy fails", "[concurrent_queue][async]")
{
    struct Value
    {
        bool* fail;
        int number;

        Value(bool& should_fail, int n) : fail(&should_fail), number(n) { }
        Value(const Value& other) : fail(other.fail), number(other.number)
        {
            if (*fail)
                throw std::runtime_error("copy failed");
        }
        Value(Value&&) = default;
        Value& operator=(Value&&) = default;
    };

    ConcurrentQueue<Value> queue;
    auto consume = [&]() -> Task<std::optional<Value>> {
        co_return co_await queue.async_pop();
    };
    auto task = consume();
    task.handle().resume();
    bool fail = true;
    Value value{fail, 42};

    REQUIRE_THROWS_AS(queue.push(value), std::runtime_error);
    REQUIRE_FALSE(task.handle().done());
    fail = false;
    REQUIRE(queue.push(value));
    REQUIRE(task.handle().done());
    REQUIRE(task.await_resume()->number == 42);
}

TEST_CASE("ConcurrentQueue gives async waiters priority over blocking consumers", "[concurrent_queue][async]")
{
    ConcurrentQueue<int> queue;
    std::promise<void> started;
    auto started_future = started.get_future();
    auto blocked = std::async(std::launch::async, [&] {
        started.set_value();
        return queue.pop();
    });
    started_future.wait();

    auto consume = [&]() -> Task<std::optional<int>> {
        co_return co_await queue.async_pop();
    };
    auto task = consume();
    task.handle().resume();
    const bool pushed = queue.push(42);
    queue.close();
    auto blocking_result = blocked.get();

    REQUIRE(pushed);
    REQUIRE(task.handle().done());
    REQUIRE(task.await_resume() == 42);
    REQUIRE_FALSE(blocking_result);
}

TEST_CASE("ConcurrentQueue delivers concurrent pushes to async waiters", "[concurrent_queue][async]")
{
    ConcurrentQueue<int> queue;
    constexpr int count = 32;
    auto consume = [&]() -> Task<std::optional<int>> {
        co_return co_await queue.async_pop();
    };
    std::vector<Task<std::optional<int>>> tasks;
    for (int i = 0; i < count; ++i)
    {
        tasks.push_back(consume());
        tasks.back().handle().resume();
    }

    {
        std::vector<std::jthread> producers;
        for (int i = 0; i < count; ++i)
            producers.emplace_back([&, i] { queue.push(i); });
    }

    std::vector<int> values;
    for (auto& task : tasks)
    {
        REQUIRE(task.handle().done());
        auto value = task.await_resume();
        REQUIRE(value);
        values.push_back(*value);
    }
    std::sort(values.begin(), values.end());
    for (int i = 0; i < count; ++i)
        REQUIRE(values[i] == i);
}

TEST_CASE("ConcurrentQueue async_pop races with push and close", "[concurrent_queue][async]")
{
    ThreadPool pool{2};
    for (int i = 0; i < 64; ++i)
    {
        ConcurrentQueue<int> queue;
        std::binary_semaphore started{0};
        auto consume = [&]() -> Task<std::optional<int>> {
            started.release();
            co_return co_await queue.async_pop();
        };
        auto result = run_async(pool.get_executor(), consume());
        started.acquire();
        if (i % 2 == 0)
            REQUIRE(queue.push(i));
        queue.close();

        auto value = result.get();
        if (i % 2 == 0)
            REQUIRE(value == i);
        else
            REQUIRE_FALSE(value);
    }
    pool.join();
}

TEST_CASE("ConcurrentQueue close resumes every waiter if a continuation throws", "[concurrent_queue][async]")
{
    struct ThrowingTask
    {
        struct promise_type
        {
            ThrowingTask get_return_object()
            {
                return {std::coroutine_handle<promise_type>::from_promise(*this)};
            }
            std::suspend_always initial_suspend() const noexcept { return {}; }
            std::suspend_always final_suspend() const noexcept { return {}; }
            void return_void() const noexcept { }
            void unhandled_exception() { throw std::runtime_error("continuation failed"); }
        };

        std::coroutine_handle<promise_type> handle;
        ~ThrowingTask() { handle.destroy(); }
    };

    ConcurrentQueue<int> queue;
    auto throw_after_close = [&]() -> ThrowingTask {
        co_await queue.async_pop();
        throw std::runtime_error("task failed");
    };
    auto consume = [&]() -> Task<std::optional<int>> {
        co_return co_await queue.async_pop();
    };
    auto first = throw_after_close();
    auto second = consume();
    first.handle.resume();
    second.handle().resume();

    REQUIRE_THROWS_AS(queue.close(), std::runtime_error);
    REQUIRE(second.handle().done());
    REQUIRE_FALSE(second.await_resume());
}
