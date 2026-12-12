// 微基准：比较自定义 InlineBuffer + streambuf 与 std::stringstream 的写入开销。
//
//   ./bench_buffer 200000
//
// 小消息命中栈内联区，不分配堆内存；std::stringstream 每次都会构造/扩容。
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>

#include "buffer.h"
#include "logger/buffer_config.h"
#include <logger/types.h>

constexpr int RUNS = 7;
logger::u64 g_target = 0;

// 防止编译器把整个写入过程优化掉。
std::atomic<logger::u64> BENCHMARK_SINK{0};

namespace {

logger::u64 Observe(std::string_view value) noexcept
{
    return static_cast<logger::u64>(value.size()) +
           static_cast<unsigned char>(value.front()) +
           static_cast<unsigned char>(value[value.size() / 2]) +
           static_cast<unsigned char>(value.back());
}

logger::u64 WriteWithSmallStreamBuffer(std::string_view message)
{
    using Buffer = logger::detail::InlineBuffer<logger::detail::LOG_MESSAGE_INLINE_CAPACITY>;
    using StreamBuffer = logger::detail::SmallStreamBuffer<logger::detail::LOG_MESSAGE_INLINE_CAPACITY>;

    Buffer buffer;
    StreamBuffer stream_buffer(buffer);
    std::ostream stream(&stream_buffer);
    stream << message;
    return Observe(buffer.view());
}

logger::u64 WriteWithStringStream(std::string_view message)
{
    std::stringstream stream;
    stream << message;
    return Observe(stream.view());
}

template <typename Operation>
std::chrono::nanoseconds BenchmarkWrites(Operation&& operation)
{
    logger::u64 checksum = 0;
    const auto begin = std::chrono::steady_clock::now();
    for(logger::u64 iteration = 0; iteration < g_target; ++iteration)
    {
        checksum += operation();
    }
    const auto end = std::chrono::steady_clock::now();
    BENCHMARK_SINK.fetch_xor(checksum, std::memory_order_relaxed);
    return std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin);
}

template <typename Benchmark>
double Run(Benchmark&& benchmark)
{
    long double total_nanoseconds = 0.0L;
    for(int run = 0; run < RUNS; ++run)
    {
        total_nanoseconds += static_cast<long double>(benchmark().count());
    }
    return static_cast<double>(total_nanoseconds / RUNS);
}

void PrintResult(std::string_view name, double total_nanoseconds)
{
    std::cout << std::left << std::setw(30) << name << std::right << total_nanoseconds
              << " ns total, " << total_nanoseconds / static_cast<double>(g_target) << " ns/op\n";
}

} // namespace

int main(int argc, char** argv)
{
    g_target = argc == 2 ? std::stoull(argv[1]) : 100000;

    std::cout << std::fixed << std::setprecision(2);
    std::cout << "operations: " << g_target << ", average of " << RUNS << " runs\n\n";

    constexpr std::array<std::size_t, 6> MESSAGE_SIZES = {50, 100, 200, 500, 1000, 2048};
    for(const std::size_t message_size : MESSAGE_SIZES)
    {
        const std::string message(message_size, 'x');
        const double small_stream_buffer_nanoseconds =
            Run([&]() { return BenchmarkWrites([&]() { return WriteWithSmallStreamBuffer(message); }); });
        const double stringstream_nanoseconds =
            Run([&]() { return BenchmarkWrites([&]() { return WriteWithStringStream(message); }); });

        std::cout << "message: " << message_size << " characters\n";
        PrintResult("SmallStreamBuffer", small_stream_buffer_nanoseconds);
        PrintResult("std::stringstream", stringstream_nanoseconds);
        std::cout << "speedup: " << stringstream_nanoseconds / small_stream_buffer_nanoseconds << "x\n\n";
    }

    return 0;
}
