// 演示同步与异步 Appender 的用法对比：
// 业务侧打日志、flush()、sync() 的代码完全一致，仅在初始化时多包一层 MakeAsyncAppender()。
#include <logger/log.h>
#include <logger/thread_utils.h>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>
#include <vector>

namespace {

void WriteSampleOrders(const logger::LoggerPtr& log, const char* tag)
{
    for(int i = 0; i < 3; ++i)
    {
        LOGGER_LOG_INFO(log) << "mode=" << tag
                             << " order_id=" << (1000 + i)
                             << " price=" << (99.5 + i);
    }
}

} // namespace

int main()
{
    const std::filesystem::path sync_log_path = "logger_sync_example.log";
    const std::filesystem::path async_log_path = "logger_async_example.log";

    std::error_code error;
    std::filesystem::remove(sync_log_path, error);
    std::filesystem::remove(async_log_path, error);

    // ------------------------------------------------------------------------
    // 1. 同步用法：直接挂 FileAppender
    // ------------------------------------------------------------------------
    auto sync_logger = logger::GetLogger("order.sync");
    sync_logger->setLevel(logger::LogLevel::Level::LOG_LV_INFO);
    sync_logger->setFormatter("%d{%Y-%m-%d %H:%M:%S}.%u%T[%p]%T%c%T[%N]%T%m%n");
    sync_logger->addAppender(logger::MakeFileAppender(sync_log_path.string()));

    logger::SetThreadName("main");
    WriteSampleOrders(sync_logger, "sync");
    sync_logger->sync();

    // ------------------------------------------------------------------------
    // 2. 异步用法：用 MakeAsyncAppender 包装底层 FileAppender（装饰器模式）
    // ------------------------------------------------------------------------
    auto async_logger = logger::GetLogger("order.async");
    async_logger->setLevel(logger::LogLevel::Level::LOG_LV_INFO);
    async_logger->setFormatter("%d{%Y-%m-%d %H:%M:%S}.%u%T[%p]%T%c%T[%N]%T%m%n");

    logger::AsyncAppenderOptions opts;
    opts.ring_buffer_size = 2 * 1024 * 1024;                   // 每线程 2 MiB 无锁 SPSC 环
    opts.poll_interval = std::chrono::milliseconds(2);         // 后台空闲轮询间隔
    opts.overflow_policy = logger::AsyncOverflowPolicy::Block; // Block(零丢日志) 或 Drop(满环丢弃)
    opts.worker_cpu_affinity = -1;                             // >= 0 时把后台消费线程绑到指定 CPU 核

    auto file_appender = logger::MakeFileAppender(async_log_path.string());
    auto async_appender = logger::MakeAsyncAppender(file_appender, opts);
    async_logger->addAppender(async_appender);

    // 多线程并发写入：业务代码与同步版完全一致
    std::vector<std::thread> workers;
    workers.reserve(2);
    for(int t = 0; t < 2; ++t)
    {
        workers.emplace_back([async_logger, async_appender, t] {
            logger::SetThreadName("worker-" + std::to_string(t));

            // （可选）线程启动时提前预热本线程的 SPSC 环，避免首条日志触发内存分配与缺页
            logger::PrewarmAsyncAppender(async_appender);

            WriteSampleOrders(async_logger, "async");
        });
    }
    for(auto& worker : workers)
    {
        worker.join();
    }

    // 水位线刷盘：等待后台消费完当前所有已提交日志并落盘
    async_logger->sync();

    std::cout << "sync  log written to " << std::filesystem::absolute(sync_log_path) << '\n';
    std::cout << "async log written to " << std::filesystem::absolute(async_log_path)
              << " (dropped=" << logger::GetAsyncDroppedCount(async_appender) << ")\n";
    return 0;
}
