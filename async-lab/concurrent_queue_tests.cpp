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

#include "concurrent_queue.hpp"

using namespace AsyncLab;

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
