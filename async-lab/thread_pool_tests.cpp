#include "concurrent_queue.hpp"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <coroutine>
#include <expected>
#include <functional>
#include <future>
#include <iostream>
#include <list>
#include <map>
#include <mutex>
#include <numeric>
#include <queue>
#include <random>
#include <set>
#include <string>
#include <syncstream>
#include <thread>
#include <vector>

using namespace AsyncLab;

using namespace std::literals;

std::osyncstream synced_cout()
{
    return std::osyncstream(std::cout);
}

void save_to_file(const std::string& filename)
{
    synced_cout() << "Saving to file: " << filename
                  << " in thread#" << std::this_thread::get_id() << std::endl;

    std::this_thread::sleep_for(250ms);

    synced_cout() << "File saved: " << filename << std::endl;
}

int calculate_square(int x)
{
    synced_cout() << "Starting calculation for " << x << " on thread " << std::this_thread::get_id() << std::endl;

    std::random_device rd;
    std::uniform_int_distribution<> distr(100, 500);

    std::this_thread::sleep_for(std::chrono::milliseconds(distr(rd)));

    if (x % 3 == 0)
        throw std::runtime_error("Error#3");

    return x * x;
}

class ThreadPool
{
    using Task = std::move_only_function<void()>;

    ConcurrentQueue<Task> tasks_;
    std::vector<std::thread> threads_;

public:
    explicit ThreadPool(size_t no_of_threads = std::max(1u, std::thread::hardware_concurrency()))
    {
        for (size_t i = 0; i < no_of_threads; ++i)
        {
            threads_.emplace_back([this] { run(); });
        }
    }

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    ~ThreadPool()
    {
        tasks_.close();

        for (auto& thd : threads_)
            thd.join();
    }

    template <typename TFunc, typename... TArgs>
    auto submit(TFunc&& func, TArgs&&... args) -> std::future<std::invoke_result_t<TFunc, TArgs...>>
    {
        using TResult = std::invoke_result_t<TFunc, TArgs...>;

        std::packaged_task<TResult(TArgs...)> pt(std::forward<TFunc>(func));
        std::future<TResult> f_result = pt.get_future();

        tasks_.push([pt = std::move(pt), ...args = std::forward<TArgs>(args)]() mutable { pt(args...); });

        return f_result;
    }

private:
    void run()
    {
        while (true)
        {
            auto task = tasks_.pop();

            if (!task)
                return;

            (*task)();
        }
    }
};

TEST_CASE("ThreadPool")
{
    {
        ThreadPool thd_pool(8);

        thd_pool.submit([] { save_to_file("data1.txt"); });
        thd_pool.submit([] { save_to_file("data2.txt"); });
        thd_pool.submit([] { save_to_file("data3.txt"); });
        std::future<int> f_result = thd_pool.submit(&calculate_square, 13);

        std::vector<std::future<int>> f_squares;

        for (int i = 4; i <= 20; ++i)
            f_squares.push_back(thd_pool.submit([i] { return calculate_square(i); }));

        for (auto& f : f_squares)
        {
            try
            {
                int result = f.get();
                synced_cout() << "Result: " << result << "\n";
            }
            catch (const std::runtime_error& e)
            {
                synced_cout() << "Error: " << e.what() << "\n";
            }
        }
    }
}

TEST_CASE("std::future")
{
    std::future<int> f_13 = std::async(std::launch::async, calculate_square, 13);
    std::future<int> f_9 = std::async(std::launch::async, calculate_square, 9);

    int r_13 = f_13.get();

    try
    {
        int r_9 = f_9.get();
    }
    catch (const std::runtime_error& e)
    {
        std::cout << e.what() << "\n";
    }

    std::function<int(int)> f_calc(&calculate_square);
    int rf = f_calc(13);

    std::packaged_task<int(int)> pt_calc(&calculate_square);
    std::future<int> fpt = pt_calc.get_future();

    // pt_calc(13); // synchronous call of calculate_square(13)

    std::jthread(std::move(pt_calc), 13).detach(); // asynchronous call of calculate_square(13)
    REQUIRE(fpt.get() == 169);
}