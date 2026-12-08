#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <coroutine>
#include <generator>
#include <iostream>
#include <list>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "composite_with_iterator.hpp"

template <typename T>
class Generator
{
public:
    struct promise_type
    {
        T value_;
        std::exception_ptr eptr_;

        Generator get_return_object()
        {
            return Generator{std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        std::suspend_always initial_suspend()
        {
            return {};
        }

        std::suspend_always final_suspend() noexcept
        {
            return {};
        }

        void unhandled_exception()
        {
            eptr_ = std::current_exception();
        }

        std::suspend_always yield_value(T value)
        {
            value_ = std::move(value);

            return {};
        }

        void return_void()
        { }

        void rethrow_if_failed() const
        {
            if (eptr_)
                std::rethrow_exception(eptr_);
        }
    };

    Generator(std::coroutine_handle<promise_type> handle)
        : handle_{handle}
    { }

    ~Generator()
    {
        if (handle_)
            handle_.destroy();
    }

    struct Iterator
    {
        using reference = T&;
        using value_type = T;

        std::coroutine_handle<promise_type> handle_;

        Iterator()
            : handle_{nullptr}
        { }

        explicit Iterator(std::coroutine_handle<promise_type> handle)
            : handle_{handle}
        { }

        reference operator*() const
        {
            return handle_.promise().value_;
        }

        Iterator& operator++() // ++it
        {
            handle_.resume();

            if (handle_.done())
            {
                handle_.promise().rethrow_if_failed();

                handle_ = nullptr;
            }

            return *this;
        }

        Iterator operator++(int) = delete;

        bool operator==(const Iterator& other) const
        {
            return handle_ == other.handle_;
        }
    };

    Iterator begin()
    {
        handle_.resume();

        if (handle_.done())
        {
            handle_.promise().rethrow_if_failed();

            handle_ = nullptr;
        }

        return Iterator{handle_};
    }

    Iterator end()
    {
        return Iterator{};
    }

private:
    std::coroutine_handle<promise_type> handle_;
};

int long_op(int i)
{
    using namespace std::literals;
    std::this_thread::sleep_for(1s);
    return i;
}

std::generator<int> sequence(int start, int end, int step = 1)
{
    std::cout << "Starting sequence...\n";

    for (int i = start; i <= end; i += step)
    {
        co_yield long_op(i);
    }

    co_return;
}

TEST_CASE("Generator basics")
{
    {
        std::generator<int> gen = sequence(1, 10, 1);

        for (auto it = gen.begin(); it != gen.end(); ++it)
        {
            std::cout << *it << " ";
        }
        std::cout << "\n";
    }
}

template <std::ranges::range TRng1, std::ranges::range TRng2>
auto zip(const TRng1& rng1, const TRng2& rng2) -> std::generator<
    std::pair<std::ranges::range_value_t<TRng1>, std::ranges::range_value_t<TRng2>>>
{
    std::cout << "Starting zip....\n";

    auto it1 = rng1.begin();
    auto it2 = rng2.begin();
    for (; it1 != rng1.end() && it2 != rng2.end(); ++it1, ++it2)
    {
        co_yield {*it1, *it2};
    }

    co_return;
}

TEST_CASE("zip")
{
    std::vector<std::string> words = {"one", "two", "three"};
    std::list numbers = {1, 2, 3};

    for (auto [v1, v2] : zip(words, numbers))
    {
        std::cout << "v1: " << v1 << " v2: " << v2 << "\n";
    }
}

struct Array
{
    int data[10];

    template <typename Self = const Array&>
    decltype(auto) operator[](this Array& self, size_t index)
    {
        return self.data[index];
    }
};

struct X
{
    // void foo() &
    // {
    //     std::cout << "foo()&\n";
    // }

    // void foo() &&
    // {
    //     std::cout << "foo()&&\n";
    // }

    // void foo() const &
    // {
    //     std::cout << "foo()const &\n";
    // }

    template <typename Self>
    void foo(this Self&& self)
    {
    }
};

TEST_CASE("X")
{
    X x;
    const X cx;

    x.foo();
    cx.foo();
    X{}.foo();
}


TEST_CASE("Composite with generator")
{
    std::cout << "Testing Composite with Iterator\n";

    // Create a tree structure for composite with iterator
    auto root = std::make_shared<CompositeWithIterator::Composite>("root");
    root->add(std::make_shared<Leaf>("Leaf A"));
    root->add(std::make_shared<Leaf>("Leaf B"));

    auto comp = std::make_shared<CompositeWithIterator::Composite>("Composite X");
    comp->add(std::make_shared<Leaf>("Leaf XA"));
    comp->add(std::make_shared<Leaf>("Leaf XB"));
    root->add(comp);

    root->add(std::make_shared<Leaf>("Leaf C"));
    root->add(std::make_shared<Leaf>("Leaf D"));

    std::cout << "\nIterating over children using range-based for loop (non-recursive):\n";
    // Iterate over the children using range-based for loop
    for (const auto& child : *root)
    {
        std::cout << "Leaf: " << child.name() << std::endl;
    }

    std::cout << "\nIterating over the tree using the iterator (non-recursive):\n";
    // Iterate over the tree using the iterator
    for (auto it = root->begin(); it != root->end(); ++it)
    {
        std::cout << "Leaf: " << it->name() << std::endl;
    }

    std::cout << "\nIterating over the tree recursively using children_recursive():\n";
    for (auto& child : root->children_recursive())
    {
        std::cout << "Leaf: " << child.name() << std::endl;
    }
}