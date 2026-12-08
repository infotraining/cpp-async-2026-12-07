#include "task.hpp"
#include <iostream>
#include <catch2/catch_test_macros.hpp>
#include "sync_wait.hpp"

using namespace AsyncLab;

Task<int> simple_coroutine(int x)
{
    std::cout << "Simple coroutine started\n";
    
    co_return x * x;
}

Task<int> nested_coroutine(int x)
{
    std::cout << "Nested coroutine started\n";

    int value1 = co_await simple_coroutine(x);

    int value2 = co_await simple_coroutine(x + 1);
    
    co_return value1 + value2;
}

TEST_CASE("Task basic test")
{
    Task<int> tsk = nested_coroutine(3);

    int result = sync_wait(std::move(tsk));
    
    std::cout << "Result of nested_coroutine(3): " << result << "\n";
}
