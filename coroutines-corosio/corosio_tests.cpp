#include <algorithm>
#include <boost/capy.hpp>
#include <boost/corosio.hpp>
#include <boost/capy/io/any_stream.hpp>
#include <boost/capy/test/stream.hpp>
#include <catch2/catch_test_macros.hpp>
#include <expected>
#include <iostream>
#include <list>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <string>
#include <syncstream>
#include <thread>
#include <vector>
#include <functional>

namespace capy = boost::capy;
namespace corosio = boost::corosio;
using namespace std::literals;

inline std::osyncstream synced_cout()
{
    return std::osyncstream(std::cout);
}

auto compute_fnv1a(char const* data, std::size_t len) -> capy::task<std::uint64_t>
{
    std::cout << "Computing FNV-1a hash for " << std::string_view(data, len) 
        << " on thread " << std::this_thread::get_id() << "\n";

    constexpr std::uint64_t basis = 14695981039346656037ULL;
    constexpr std::uint64_t prime = 1099511628211ULL;

    std::uint64_t h = basis;
    for (std::size_t i = 0; i < len; ++i)
    {
        h ^= static_cast<unsigned char>(data[i]);
        h *= prime;
    }
    co_return h;
}

std::string to_hex(std::uint64_t value)
{
    constexpr char hex_chars[] = "0123456789abcdef";
    std::string result(16, '0');
    for (int i = 15; i >= 0; --i)
    {
        result[i] = hex_chars[value & 0xf];
        value >>= 4;
    }
    return result;
}


capy::task<> do_session(corosio::tcp_socket peer, capy::thread_pool& pool)
{
    std::cout << "Starting session on thread " << std::this_thread::get_id() << "\n";
    std::cout << "Waiting for data from client..." << std::endl;

    char buffer[4096];

    auto [ec, n] = co_await peer.read_some(capy::mutable_buffer(buffer, sizeof(buffer)));

    if (ec)
    {
        peer.close();
        co_return;
    }

    std::cout << "Received " << std::string_view(buffer, n) << " from client\n";

    auto hash = co_await capy::run(pool.get_executor())(compute_fnv1a(buffer, n));

    std::cout << "Computed hash: " << to_hex(hash) << "\n";
    std::cout << "Sending hash back to client...\n";
    std::string hash_str = to_hex(hash);
    auto [write_ec, write_n] = co_await peer.write_some(capy::const_buffer(hash_str.data(), hash_str.size()));
    if (write_ec)
    {
        std::cout << "Error sending hash to client: " << write_ec.message() << "\n";
    }
    std::cout << "Result sent to client. Session ended\n";
    peer.close();
}

capy::task<void> do_accept(corosio::io_context& ioc, corosio::tcp_acceptor& acceptor, capy::thread_pool& pool)
{
    int session_count = 0;

    while (true)
    {
        corosio::tcp_socket peer(ioc);
        auto [ec] = co_await acceptor.accept(peer);
        
        if (ec)
        {
            synced_cout() << "Accept error: " << ec.message() << "\n";
            break;
        }

        ++session_count;

        std::cout << "\n---------------------------------------------\n";
        std::cout << "Accepted new connection - session count: " << session_count << "\n";

        capy::run_async(ioc.get_executor())(do_session(std::move(peer), pool));
    }
}

TEST_CASE("Server")
{
    corosio::io_context ioc;
    capy::thread_pool thd_pool;

    int port = 12346;

    corosio::tcp_acceptor acceptor(ioc, corosio::endpoint(port));

    std::cout << "Server listening on port " << port << "\n";

    capy::run_async(ioc.get_executor())(do_accept(ioc, acceptor, thd_pool));

    ioc.run();
    thd_pool.join();
}

capy::task<int> do_client(corosio::io_context& ioc, int port, std::string message)
{
    corosio::tcp_socket socket(ioc);
    corosio::endpoint ep(corosio::ipv4_address::loopback(), port);

    auto [ec] = co_await socket.connect(ep);
    if (ec)
    {
        std::cout << "Error connecting to server: " << ec.message() << "\n";
        throw std::runtime_error("Failed to connect to server");
    }

    std::cout << "Connected to server on port " << port << "\n";

    std::cout << "Sending message to server: " << message << "\n";

    auto [wec, wn] = co_await capy::write(socket, capy::const_buffer{message.data(), message.size()});

    if (wec)
    {
        std::cerr << "Failed to send message to server" << wec.message() << "\n";
        throw std::runtime_error("Failed to send data to server");
    }
    else
    {
        std::cout << "Message sent  successfully (" << wn << " bytes)\n";
    }

    char buffer[4096];

    auto [rec, rn] = co_await socket.read_some(capy::mutable_buffer(buffer, sizeof(buffer)));

    if (rec)
    {
        socket.close();
        throw std::runtime_error("Failed to read data from server");
    }

    std::cout << "Received " << std::string_view(buffer, rn) << " from server\n";
    socket.close();

    co_return 0;
}

TEST_CASE("Client")
{
    corosio::io_context ioc;

    auto on_complete = [](int value) { std::cout << "Client completed without errors!\n"; };
    auto on_error = [](std::exception_ptr eptr) {
        try
        {
            if (eptr)
                std::rethrow_exception(eptr);
        }
        catch (const std::runtime_error& e)
        {
            std::cout << e.what() << "\n";
        }
        catch(...)
        {
            std::cout << "Another error!!!\n";
        }
    };

    capy::run_async(ioc.get_executor(), on_complete, on_error)(do_client(ioc, 12346, "Hello from client..."));
    ioc.run();
}

auto wrap(auto inner) -> capy::task<capy::results<decltype(inner.await_resume())>>
{
    co_return capy::results<decltype(inner.await_resume())>{
        std::error_code(), co_await std::move(inner)};
};

TEST_CASE("Hash.Client.Batch")
{
    corosio::io_context ioc;

    std::vector<std::string> messages = {
        "Hello, server!\n",
        "Another message to server\n",
        "Yet another message to server\n",
        "Final message to server\n"};

    auto batch = [](corosio::io_context& ioc, std::vector<std::string>& messages) -> capy::task<void> {
        std::vector<capy::task<capy::results<int>>> tasks;

        for (const auto& message : messages)
        {
            tasks.push_back(wrap(do_client(ioc, 12346, message)));
        }

        auto [ec, results] = co_await capy::when_all(std::move(tasks));
    };

    capy::run_async(ioc.get_executor())(batch(ioc, messages));

    ioc.run();
}