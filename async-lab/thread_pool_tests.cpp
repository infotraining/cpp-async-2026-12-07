#include "concurrent_queue.hpp"
#include "thread_pool.hpp"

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

void long_running_work(std::stop_token stop_tkn, int n)
{
    synced_cout() << "Work started in thread#" << std::this_thread::get_id() << "\n";

    for(int i = 0; i < n; ++i)
    {
        if (i % 100 == 0 && stop_tkn.stop_requested())
        {
            synced_cout() << "Stop requested. Thread#" << std::this_thread::get_id() << " cancelled\n";
            return;
        }
        
        std::this_thread::sleep_for(1ms);
    }

    synced_cout() << "work done...\n";
}

TEST_CASE("Cooperative cancellation")
{
    synced_cout() << "Main thread#" << std::this_thread::get_id() << "\n";

    {
        std::stop_source stop_src;

        std::stop_token tkn = stop_src.get_token();

        std::stop_callback callback(tkn, []
        {
            synced_cout() << "Stop callback executed by thread: "
                          << std::this_thread::get_id() << '\n';
        });
        
        std::jthread thd_1{long_running_work, stop_src.get_token(), 1'000};
        std::jthread thd_2{long_running_work, 2'000}; // internal stop_source

        std::this_thread::sleep_for(2s);

        stop_src.request_stop(); // request for cancellations
    }
}