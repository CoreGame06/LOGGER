// 端到端吞吐量与前端延迟分位数对标压测（1 / 2 / 4 / 8 线程）
// 公平同台对比：
//   - logger (Sync / Async-SPSC)
//   - spdlog (Sync / Async) [若检测到 spdlog 头文件则自动启用]
//
// 公平性保证：
// 1. 生产线程绑核完全相同：线程 t 均绑定到独立物理核 (t * 2) % total_cpus；
// 2. 异步后台消费线程绑核完全相同：logger 与 spdlog 的后台线程均绑定到同一独立核心（CPU 16）；
// 3. 输出内容与字段逐字节对齐：时间(微秒) + 线程ID + 级别 + 文件:行号 + 3 动态字段量化订单回报；
// 4. 吞吐测量均包含最终 flush() 完全落盘耗时，取 3 轮中位数；延迟测量自动扣除时钟调用基底。

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <latch>
#include <memory>
#include <numeric>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <pthread.h>
#include <sched.h>

#include <logger/log.h>

#if defined(LOGGER_BENCH_HAS_SPDLOG)
#include <spdlog/async.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/spdlog.h>
#endif

namespace {

constexpr std::array<int, 4> THREAD_COUNTS = {1, 2, 4, 8};
constexpr int RUNS_PER_CASE = 3;
constexpr std::size_t BURST_PER_THREAD = 10'000; //每个线程连续突发打 10,000 条
constexpr std::string_view LOGGER_PATTERN = "[%d{%Y-%m-%d %H:%M:%S}.%u] [%t] [%p] [%f:%l] %m%n";

//=====================================================
//=====================几个测试帮助函数===================
//=====================================================

// ===============CPU绑定核心==================
void PinCurrentThreadToCpu(int cpu_id) noexcept
{
    if(cpu_id < 0 || cpu_id >= CPU_SETSIZE)
    {
        return;
    }
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(static_cast<std::size_t>(cpu_id), &cpuset);
    (void)pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
}

void PinProducerThread(int thread_index) noexcept
{
    const int total_cpus = static_cast<int>(std::thread::hardware_concurrency());
    if(total_cpus <= 0)
    {
        return;
    }
    PinCurrentThreadToCpu((thread_index * 2) % total_cpus);
}

int GetWorkerCpu() noexcept
{
    const int total_cpus = static_cast<int>(std::thread::hardware_concurrency());
    return (total_cpus > 16 && 16 < CPU_SETSIZE) ? 16 : -1;
}

//=================多次测量每次我们获得时间需要多长时间，后续计时时减去这个============
std::uint64_t CalibrateClockOverheadNs() noexcept
{
    std::array<std::uint64_t, 10'000> samples{};
    for(std::size_t i = 0; i < samples.size(); ++i)
    {
        const auto t0 = std::chrono::steady_clock::now();
        const auto t1 = std::chrono::steady_clock::now();
        samples[i] = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

//给这一轮压测在 /tmp 下生成一个干净的临时日志文件路径（比如
//  /tmp/logger_bench_async_logger_t8.log），删掉同名旧残留文件，保证每轮压测都是从空文件开始写。
std::filesystem::path MakeBenchPath(std::string_view tag, int threads)
{
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path(ec);
    const auto full_path = dir / ("logger_bench_" + std::string(tag) + "_t" + std::to_string(threads) + ".log");
    std::filesystem::remove(full_path, ec);
    return full_path;
}

//================将采集到的延迟样本排好序，然后可以去百分位数
//===========ratio = 0.50（P50）就是取第 50% 位置的数
std::uint64_t Percentile(const std::vector<std::uint64_t>& sorted, double ratio) noexcept
{
    if(sorted.empty())
    {
        return 0;
    }
    const std::size_t idx = std::min(
        sorted.size() - 1,
        static_cast<std::size_t>(static_cast<double>(sorted.size()) * ratio));
    return sorted[idx];
}


// 吞吐结果
struct ThroughputResult
{
    std::string engine;
    int threads = 1;
    double throughput_mops = 0.0;
    double bandwidth_mbps = 0.0;
    double avg_thread_ns = 0.0;
};

// 延迟结果
struct LatencyResult
{
    std::string engine;
    int threads = 1;
    double mean_ns = 0.0;
    std::uint64_t p50_ns = 0;
    std::uint64_t p90_ns = 0;
    std::uint64_t p99_ns = 0;
    std::uint64_t p999_ns = 0;
};


//   • setup(path)：创建当前日志器并打开文件，异步测试时会创建后台线程
//   • on_thread_init()：每个子线程刚起来时做什么（异步版用来调 PrewarmAsyncAppender 预热 Ring）
//   • log_one(id)：打 1 条日志
//   • flush_all()：刷盘
//   • teardown()：销毁日志器释放资源

//==============测量吞吐量================
template <typename SetupFn, typename ThreadInitFn, typename LogFn, typename FlushFn, typename TeardownFn>
ThroughputResult RunThroughputMedian(std::string_view engine_name,
                                     std::string_view tag,
                                     int threads,
                                     std::size_t total_messages,
                                     SetupFn&& setup,
                                     ThreadInitFn&& on_thread_init,
                                     LogFn&& log_one,
                                     FlushFn&& flush_all,
                                     TeardownFn&& teardown)
{
    std::vector<ThroughputResult> runs;
    runs.reserve(RUNS_PER_CASE);

    const std::size_t per_thread = total_messages / static_cast<std::size_t>(threads);
    const std::size_t actual_total = per_thread * static_cast<std::size_t>(threads);

    for(int run = 0; run < RUNS_PER_CASE; ++run) //多轮测试
    {
        const auto path = MakeBenchPath(tag, threads);
        setup(path.string());

        std::latch ready_latch(threads);
        std::latch start_latch(1);
        std::vector<double> thread_ns(static_cast<std::size_t>(threads), 0.0); // 每个线程各自用时
        std::vector<std::thread> workers;
        workers.reserve(static_cast<std::size_t>(threads));

        for(int t = 0; t < threads; ++t)
        {
            workers.emplace_back([&, t]() {
                PinProducerThread(t); // 绑核
                on_thread_init();  // 预热
                for(std::size_t w = 0; w < 1000; ++w)
                {
                    log_one(w); // 预热
                }

                ready_latch.count_down();
                start_latch.wait();

                const auto t0 = std::chrono::steady_clock::now();
                const std::size_t base = static_cast<std::size_t>(t) * per_thread; //分配不重叠的订单编号
                for(std::size_t i = 0; i < per_thread; ++i)
                {
                    log_one(base + i);
                }
                const auto t1 = std::chrono::steady_clock::now();
                thread_ns[static_cast<std::size_t>(t)] =
                    static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
            });
        }

        ready_latch.wait();
        flush_all(); // 刷盘
        std::error_code ec;
        // 删去热身时写的大小
        const auto warmup_bytes = std::filesystem::exists(path, ec) ? std::filesystem::file_size(path, ec) : 0ULL;

        // 计时开始
        const auto global_start = std::chrono::steady_clock::now();
        start_latch.count_down(); // 线程开跑
        for(auto& w : workers)
        {
            w.join();
        }
        flush_all(); //刷盘
        const auto global_end = std::chrono::steady_clock::now(); // 结束

        const auto total_bytes = std::filesystem::exists(path, ec) ? std::filesystem::file_size(path, ec) : 0ULL;
        const auto measured_bytes = (total_bytes > warmup_bytes) ? (total_bytes - warmup_bytes) : total_bytes;

        teardown(); // 释放资源
        std::filesystem::remove(path, ec); 

        const double elapsed_sec = std::chrono::duration<double>(global_end - global_start).count();
        const double sum_thread_ns = std::accumulate(thread_ns.begin(), thread_ns.end(), 0.0);

        // 测试结果打包
        ThroughputResult r;
        r.engine = std::string(engine_name);
        r.threads = threads;
        r.throughput_mops = (static_cast<double>(actual_total) / elapsed_sec) / 1e6;
        r.bandwidth_mbps = (static_cast<double>(measured_bytes) / (1024.0 * 1024.0)) / elapsed_sec;
        r.avg_thread_ns = sum_thread_ns / static_cast<double>(actual_total);
        runs.push_back(r);
    }


    // 取测量中间值
    std::sort(runs.begin(), runs.end(), [](const ThroughputResult& a, const ThroughputResult& b) {
        return a.throughput_mops < b.throughput_mops;
    });
    return runs[runs.size() / 2];
}

//===========测量延迟==================
template <typename SetupFn, typename ThreadInitFn, typename LogFn, typename FlushFn, typename TeardownFn>
LatencyResult RunBurstLatency(std::string_view engine_name,
                              std::string_view tag,
                              int threads,
                              std::uint64_t clock_overhead_ns,
                              SetupFn&& setup,
                              ThreadInitFn&& on_thread_init,
                              LogFn&& log_one,
                              FlushFn&& flush_all,
                              TeardownFn&& teardown)
{
    const auto path = MakeBenchPath(tag, threads);
    setup(path.string());

    std::latch ready_latch(threads);
    std::latch start_latch(1);
    std::vector<std::vector<std::uint64_t>> thread_samples(static_cast<std::size_t>(threads));
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(threads));

    for(int t = 0; t < threads; ++t)
    {
        workers.emplace_back([&, t]() {
            PinProducerThread(t);
            on_thread_init();
            auto& samples = thread_samples[static_cast<std::size_t>(t)];
            samples.resize(BURST_PER_THREAD);
            // 日志打每一条的耗时

            for(std::size_t w = 0; w < 2000; ++w)
            {
                log_one(w);
            }

            ready_latch.count_down();
            start_latch.wait();

            const std::size_t base = static_cast<std::size_t>(t) * BURST_PER_THREAD;
            for(std::size_t i = 0; i < BURST_PER_THREAD; ++i)
            {
                const auto s0 = std::chrono::steady_clock::now();
                log_one(base + i);
                const auto s1 = std::chrono::steady_clock::now();
                const auto raw_ns = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(s1 - s0).count());
                samples[i] = (raw_ns > clock_overhead_ns) ? (raw_ns - clock_overhead_ns) : 1ULL;
            }
        });
    }

    ready_latch.wait();
    flush_all();
    start_latch.count_down();
    for(auto& w : workers)
    {
        w.join();
    }
    flush_all();
    teardown();

    std::error_code ec;
    std::filesystem::remove(path, ec);

    // 合并所有线程的结果
    std::vector<std::uint64_t> all_samples;
    all_samples.reserve(static_cast<std::size_t>(threads) * BURST_PER_THREAD);
    for(const auto& s : thread_samples)
    {
        all_samples.insert(all_samples.end(), s.begin(), s.end());
    }
    std::sort(all_samples.begin(), all_samples.end());

    const double sum = std::accumulate(all_samples.begin(), all_samples.end(), 0.0);
    LatencyResult res;
    res.engine = std::string(engine_name);
    res.threads = threads;
    res.mean_ns = sum / static_cast<double>(all_samples.size());
    res.p50_ns = Percentile(all_samples, 0.50);
    res.p90_ns = Percentile(all_samples, 0.90);
    res.p99_ns = Percentile(all_samples, 0.99);
    res.p999_ns = Percentile(all_samples, 0.999);
    return res;
}

//==================参数打印====================
void PrintThroughputHeader(std::string_view title)
{
    std::cout << "\n=====================================================================================\n"
              << " " << title << "\n"
              << "=====================================================================================\n"
              << std::left << std::setw(24) << "Engine"
              << std::right << std::setw(8) << "Threads"
              << std::setw(18) << "Throughput(M/s)"
              << std::setw(16) << "Rate(MB/s)"
              << std::setw(15) << "Avg(ns/op)" << "\n"
              << "-------------------------------------------------------------------------------------\n";
}

void PrintThroughputRow(const ThroughputResult& r)
{
    std::cout << std::left << std::setw(24) << r.engine
              << std::right << std::setw(8) << r.threads
              << std::setw(18) << std::fixed << std::setprecision(2) << r.throughput_mops
              << std::setw(16) << std::fixed << std::setprecision(1) << r.bandwidth_mbps
              << std::setw(15) << std::fixed << std::setprecision(1) << r.avg_thread_ns << "\n";
}

void PrintLatencyHeader(std::string_view title)
{
    std::cout << "\n=========================================================================================\n"
              << " " << title << "\n"
              << "=========================================================================================\n"
              << std::left << std::setw(24) << "Engine"
              << std::right << std::setw(8) << "Threads"
              << std::setw(12) << "Mean(ns)"
              << std::setw(11) << "P50(ns)"
              << std::setw(11) << "P90(ns)"
              << std::setw(11) << "P99(ns)"
              << std::setw(13) << "P99.9(ns)" << "\n"
              << "-----------------------------------------------------------------------------------------\n";
}

void PrintLatencyRow(const LatencyResult& r)
{
    std::cout << std::left << std::setw(24) << r.engine
              << std::right << std::setw(8) << r.threads
              << std::setw(12) << std::fixed << std::setprecision(1) << r.mean_ns
              << std::setw(11) << r.p50_ns
              << std::setw(11) << r.p90_ns
              << std::setw(11) << r.p99_ns
              << std::setw(13) << r.p999_ns << "\n";
}

} // namespace

int main(int argc, char** argv)
{
    const std::size_t total_messages = (argc >= 2) ? std::stoull(argv[1]) : 500'000ULL;
    const std::uint64_t clock_overhead_ns = CalibrateClockOverheadNs();
    const int worker_cpu = GetWorkerCpu();

    std::cout << "Benchmark Configuration:\n"
              << "  Total messages / run     : " << total_messages << " (Median of " << RUNS_PER_CASE << " runs)\n"
              << "  Producer core pinning    : CPUs 0, 2, 4, 6, 8, 10, 12, 14\n"
              << "  Async worker pinning     : CPU " << worker_cpu << " (Applied equally to BOTH logger and spdlog)\n"
              << "  Calibrated clock overhead: " << clock_overhead_ns << " ns\n";

    // 1. 同步文件吞吐对比
    PrintThroughputHeader("1. Synchronous File Logging Throughput (Includes flush())");
    for(const int threads : THREAD_COUNTS)
    {
        logger::LoggerPtr my_log;
        PrintThroughputRow(RunThroughputMedian(
            "logger (Sync)",
            "sync_logger",
            threads,
            total_messages,
            [&](const std::string& path) {
                my_log = std::make_shared<logger::Logger>("bench_sync");
                my_log->setFormatter(LOGGER_PATTERN);
                my_log->addAppender(logger::MakeFileAppender(path));
            },
            []() {},
            [&](std::size_t id) {
                const std::size_t px = 6'842'000ULL + (id & 1023ULL);
                const std::size_t qty = 1ULL + (id & 15ULL);
                LOGGER_LOG_INFO(my_log) << "order_id=" << id
                                        << " symbol=BTCUSDT side=BUY price_ticks=" << px
                                        << " qty=" << qty << " status=FILLED";
            },
            [&]() { my_log->flush(); },
            [&]() { my_log.reset(); }));

#if defined(LOGGER_BENCH_HAS_SPDLOG)
        std::shared_ptr<spdlog::logger> spd_sync;
        PrintThroughputRow(RunThroughputMedian(
            "spdlog (Sync)",
            "sync_spd",
            threads,
            total_messages,
            [&](const std::string& path) {
                spd_sync = spdlog::basic_logger_mt("spd_sync_" + std::to_string(threads), path, true);
                spd_sync->set_pattern("[%Y-%m-%d %H:%M:%S.%f] [%t] [%l] [%g:%#] %v");
            },
            []() {},
            [&](std::size_t id) {
                const std::size_t px = 6'842'000ULL + (id & 1023ULL);
                const std::size_t qty = 1ULL + (id & 15ULL);
                spd_sync->log(spdlog::source_loc{__FILE__, __LINE__, SPDLOG_FUNCTION},
                              spdlog::level::info,
                              "order_id={} symbol=BTCUSDT side=BUY price_ticks={} qty={} status=FILLED",
                              id, px, qty);
            },
            [&]() { spd_sync->flush(); },
            [&]() {
                spdlog::drop(spd_sync->name());
                spd_sync.reset();
            }));
#endif
        std::cout << "-------------------------------------------------------------------------------------\n";
    }

    // 2. 异步文件吞吐对比（双方后台线程均绑定到同一 CPU 16，Block 零丢日志）
    PrintThroughputHeader("2. Asynchronous File Logging Throughput (Block 0-Drop, Includes flush())");
    for(const int threads : THREAD_COUNTS)
    {
        logger::LoggerPtr my_log;
        logger::AppenderPtr my_async;
        PrintThroughputRow(RunThroughputMedian(
            "logger (Async-SPSC)",
            "async_logger",
            threads,
            total_messages,
            [&](const std::string& path) {
                my_log = std::make_shared<logger::Logger>("bench_async");
                my_log->setFormatter(LOGGER_PATTERN);
                logger::AsyncAppenderOptions opts;
                opts.ring_buffer_size = 4 * 1024 * 1024;
                opts.overflow_policy = logger::AsyncOverflowPolicy::Block;
                opts.worker_cpu_affinity = worker_cpu;
                my_async = logger::MakeAsyncAppender(logger::MakeFileAppender(path), opts);
                my_log->addAppender(my_async);
            },
            [&]() { logger::PrewarmAsyncAppender(my_async); },
            [&](std::size_t id) {
                const std::size_t px = 6'842'000ULL + (id & 1023ULL);
                const std::size_t qty = 1ULL + (id & 15ULL);
                LOGGER_LOG_INFO(my_log) << "order_id=" << id
                                        << " symbol=BTCUSDT side=BUY price_ticks=" << px
                                        << " qty=" << qty << " status=FILLED";
            },
            [&]() { my_log->flush(); },
            [&]() {
                my_log.reset();
                my_async.reset();
            }));

#if defined(LOGGER_BENCH_HAS_SPDLOG)
        std::shared_ptr<spdlog::logger> spd_async;
        PrintThroughputRow(RunThroughputMedian(
            "spdlog (Async)",
            "async_spd",
            threads,
            total_messages,
            [&](const std::string& path) {
                spdlog::init_thread_pool(131072, 1, [worker_cpu]() {
                    PinCurrentThreadToCpu(worker_cpu);
                });
                auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path, true);
                spd_async = std::make_shared<spdlog::async_logger>(
                    "spd_async_" + std::to_string(threads),
                    sink,
                    spdlog::thread_pool(),
                    spdlog::async_overflow_policy::block);
                spd_async->set_pattern("[%Y-%m-%d %H:%M:%S.%f] [%t] [%l] [%g:%#] %v");
                spdlog::register_logger(spd_async);
            },
            []() {},
            [&](std::size_t id) {
                const std::size_t px = 6'842'000ULL + (id & 1023ULL);
                const std::size_t qty = 1ULL + (id & 15ULL);
                spd_async->log(spdlog::source_loc{__FILE__, __LINE__, SPDLOG_FUNCTION},
                               spdlog::level::info,
                               "order_id={} symbol=BTCUSDT side=BUY price_ticks={} qty={} status=FILLED",
                               id, px, qty);
            },
            [&]() { spd_async->flush(); },
            [&]() {
                spdlog::drop(spd_async->name());
                spd_async.reset();
                spdlog::shutdown();
            }));
#endif
        std::cout << "-------------------------------------------------------------------------------------\n";
    }

    // 3. 异步突发前端热路径延迟分位数对比（双方后台线程均绑定到同一 CPU 16）
    PrintLatencyHeader("3. Async Front-End Burst Latency Percentiles (10,000 msgs/thread)");
    for(const int threads : THREAD_COUNTS)
    {
        logger::LoggerPtr my_log;
        logger::AppenderPtr my_async;
        PrintLatencyRow(RunBurstLatency(
            "logger (Async-SPSC)",
            "lat_logger",
            threads,
            clock_overhead_ns,
            [&](const std::string& path) {
                my_log = std::make_shared<logger::Logger>("lat_async");
                my_log->setFormatter(LOGGER_PATTERN);
                logger::AsyncAppenderOptions opts;
                opts.ring_buffer_size = 8 * 1024 * 1024;
                opts.overflow_policy = logger::AsyncOverflowPolicy::Block;
                opts.worker_cpu_affinity = worker_cpu;
                my_async = logger::MakeAsyncAppender(logger::MakeFileAppender(path), opts);
                my_log->addAppender(my_async);
            },
            [&]() { logger::PrewarmAsyncAppender(my_async); },
            [&](std::size_t id) {
                const std::size_t px = 6'842'000ULL + (id & 1023ULL);
                const std::size_t qty = 1ULL + (id & 15ULL);
                LOGGER_LOG_INFO(my_log) << "order_id=" << id
                                        << " symbol=BTCUSDT side=BUY price_ticks=" << px
                                        << " qty=" << qty << " status=FILLED";
            },
            [&]() { my_log->flush(); },
            [&]() {
                my_log.reset();
                my_async.reset();
            }));

#if defined(LOGGER_BENCH_HAS_SPDLOG)
        std::shared_ptr<spdlog::logger> spd_async;
        PrintLatencyRow(RunBurstLatency(
            "spdlog (Async)",
            "lat_spd",
            threads,
            clock_overhead_ns,
            [&](const std::string& path) {
                spdlog::init_thread_pool(131072, 1, [worker_cpu]() {
                    PinCurrentThreadToCpu(worker_cpu);
                });
                auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path, true);
                spd_async = std::make_shared<spdlog::async_logger>(
                    "lat_spd_" + std::to_string(threads),
                    sink,
                    spdlog::thread_pool(),
                    spdlog::async_overflow_policy::block);
                spd_async->set_pattern("[%Y-%m-%d %H:%M:%S.%f] [%t] [%l] [%g:%#] %v");
                spdlog::register_logger(spd_async);
            },
            []() {},
            [&](std::size_t id) {
                const std::size_t px = 6'842'000ULL + (id & 1023ULL);
                const std::size_t qty = 1ULL + (id & 15ULL);
                spd_async->log(spdlog::source_loc{__FILE__, __LINE__, SPDLOG_FUNCTION},
                               spdlog::level::info,
                               "order_id={} symbol=BTCUSDT side=BUY price_ticks={} qty={} status=FILLED",
                               id, px, qty);
            },
            [&]() { spd_async->flush(); },
            [&]() {
                spdlog::drop(spd_async->name());
                spd_async.reset();
                spdlog::shutdown();
            }));
#endif
        std::cout << "-----------------------------------------------------------------------------------------\n";
    }

    return 0;
}
