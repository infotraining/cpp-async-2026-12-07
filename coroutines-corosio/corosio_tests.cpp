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
    auto [write_ec, write_n] = co_await peer.write_some(capy::const_buffer(&hash, sizeof(hash)));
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