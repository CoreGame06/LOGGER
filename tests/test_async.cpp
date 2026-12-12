// MakeAsyncAppender 单元测试（覆盖 Stage 2B 全量并发契约）：
// 1. 空 target 参数校验；
// 2. 超大 poll_interval (5000ms) 下 flush() 毫秒级立即唤醒（验证无 Lost Wakeup）；
// 3. 析构自动排空零丢日志；
// 4. 持续高并发写入期间水位线 flush() 不饿死；
// 5. 8 线程 × 2000 条（8KB 小环高频触发 Block 背压与回绕）完整性与单线程内严格 FIFO 有序校验；
// 6. 包装后底层 target->setLevel() 级别过滤生效；
// 7. 超长单条记录在 Block 下保序直写、在 Drop 下非阻塞计数丢弃；
// 8. Drop 策略满环丢弃计数与“落盘数 + 丢弃数 == 总写入数”守恒校验；
// 9. 对称生命周期：短命线程退出后 RingSlot 自动回收归零 + 常驻线程不拖延已移除 Appender 析构。
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <logger/log.h>
#include <logger/thread_utils.h>

#include "appender_impl.h"
#include "test_support.h"

namespace {

int ParseThreadIndex(std::string_view line)
{
    if(line.size() < 4 || line[0] != 'w' || line[1] < '0' || line[1] > '9' || line[2] != '|')
    {
        return -1;
    }
    return line[1] - '0';
}

void RemoveTempFile(const std::filesystem::path& path)
{
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

} // namespace

int main()
{
    // 1. 空 target 必须抛 std::invalid_argument
    {
        bool threw = false;
        try
        {
            (void)logger::MakeAsyncAppender(nullptr);
        }
        catch(const std::invalid_argument&)
        {
            threw = true;
        }
        CHECK(threw);
    }

    // 2. 基本异步写入 + 5000ms 超大 poll_interval 下 flush() 立即唤醒（验证无 Lost Wakeup）
    {
        const auto path = test::TempLogPath("async_basic_wakeup");
        auto log = std::make_shared<logger::Logger>("async_basic");
        log->setFormatter("%p|%c|%m%n");

        logger::AsyncAppenderOptions opts;
        opts.poll_interval = std::chrono::milliseconds(5000);
        auto async_appender = logger::MakeAsyncAppender(logger::MakeFileAppender(path.string()), opts);
        log->addAppender(async_appender);

        // 稍微停顿让后台线程先进入 wait_for(5000ms) 休眠态
        std::this_thread::sleep_for(std::chrono::milliseconds(15));

        const auto t0 = std::chrono::steady_clock::now();
        for(int i = 0; i < 100; ++i)
        {
            LOGGER_LOG_INFO(log) << "record-" << i;
        }
        LOGGER_LOG_WARN(log) << "warning-999";
        log->flush();
        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();

        // 若存在 Lost Wakeup 会卡满 5000ms；正常唤醒应在几毫秒内完成
        CHECK(elapsed_ms < 1000);

        const std::string content = test::ReadFile(path);
        CHECK_EQ(test::CountLines(content), std::size_t{101});
        CHECK(content.find("INFO|async_basic|record-0\n") != std::string::npos);
        CHECK(content.find("INFO|async_basic|record-99\n") != std::string::npos);
        CHECK(content.find("WARN|async_basic|warning-999\n") != std::string::npos);
        CHECK_EQ(logger::GetAsyncDroppedCount(async_appender), std::size_t{0});

        RemoveTempFile(path);
    }

    // 3. 析构自动排空（不显式调用 flush / sync）
    {
        const auto path = test::TempLogPath("async_dtor");
        {
            auto log = std::make_shared<logger::Logger>("async_dtor");
            log->setFormatter("%m%n");
            log->addAppender(logger::MakeAsyncAppender(logger::MakeFileAppender(path.string())));
            for(int i = 0; i < 300; ++i)
            {
                LOGGER_LOG_INFO(log) << "dtor-line-" << i;
            }
        }
        CHECK_EQ(test::CountLines(test::ReadFile(path)), std::size_t{300});
        RemoveTempFile(path);
    }

    // 4. 持续高并发写入下水位线 flush() 不饿死，且调用前锚点必已落盘
    {
        const auto path = test::TempLogPath("async_watermark_flush");
        auto log = std::make_shared<logger::Logger>("async_wm");
        log->setFormatter("%m%n");
        log->addAppender(logger::MakeAsyncAppender(logger::MakeFileAppender(path.string())));

        std::atomic<bool> keep_writing{true};
        std::vector<std::thread> writers;
        for(int t = 0; t < 2; ++t)
        {
            writers.emplace_back([&]() {
                std::size_t seq = 0;
                while(keep_writing.load(std::memory_order_relaxed))
                {
                    LOGGER_LOG_INFO(log) << "bg-noise-" << seq++;
                }
            });
        }

        LOGGER_LOG_INFO(log) << "WATERMARK-ANCHOR-LINE";
        log->flush();

        // flush() 返回瞬间，锚点行必须已经在磁盘文件中，哪怕后台线程仍在疯狂写新日志
        const std::string snapshot_content = test::ReadFile(path);
        CHECK(snapshot_content.find("WATERMARK-ANCHOR-LINE\n") != std::string::npos);

        keep_writing.store(false, std::memory_order_relaxed);
        for(auto& w : writers)
        {
            w.join();
        }
        log->sync();
        RemoveTempFile(path);
    }

    // 5. 8 线程 × 2000 条（8KB 小环高频触发 Block 背压、自旋与 CV 唤醒）完整性与单线程严格有序校验
    {
        constexpr int THREAD_COUNT = 8;
        constexpr int RECORDS_PER_THREAD = 2000;

        const auto path = test::TempLogPath("async_threads_order");
        auto log = std::make_shared<logger::Logger>("async_mt");
        log->setFormatter("%N|%m%n");

        logger::AsyncAppenderOptions opts;
        opts.ring_buffer_size = 8192; // 刻意用 8KB 小环，高频锻炼满环 Block 与回绕
        opts.overflow_policy = logger::AsyncOverflowPolicy::Block;
        log->addAppender(logger::MakeAsyncAppender(logger::MakeFileAppender(path.string()), opts));

        std::vector<std::thread> threads;
        threads.reserve(THREAD_COUNT);
        for(int tid = 0; tid < THREAD_COUNT; ++tid)
        {
            threads.emplace_back([log, tid]() {
                logger::SetThreadName("w" + std::to_string(tid));
                const std::string prefix = "T" + std::to_string(tid) + "-";
                for(int rec = 0; rec < RECORDS_PER_THREAD; ++rec)
                {
                    LOGGER_LOG_INFO(log) << prefix << rec;
                }
            });
        }

        for(auto& t : threads)
        {
            t.join();
        }
        log->sync();

        const std::string content = test::ReadFile(path);
        CHECK_EQ(test::CountLines(content), std::size_t{THREAD_COUNT * RECORDS_PER_THREAD});

        // 逐行校验：不仅总条数一致，而且每个线程内部序号必须严格等于 0, 1, 2, ..., 1999（单线程严格 FIFO）
        std::vector<int> expected_next_seq(THREAD_COUNT, 0);
        std::size_t pos = 0;
        bool order_ok = true;
        while(pos < content.size())
        {
            const std::size_t nl = content.find('\n', pos);
            if(nl == std::string::npos)
            {
                order_ok = false;
                break;
            }
            const std::string_view line(content.data() + pos, nl - pos);
            const int tid = ParseThreadIndex(line);
            if(tid < 0 || tid >= THREAD_COUNT)
            {
                order_ok = false;
                break;
            }
            const std::string_view payload = line.substr(3); // 跳过 "wX|"
            int rec = -1;
            const auto res = std::from_chars(payload.data() + 3, payload.data() + payload.size(), rec);
            if(res.ec != std::errc() || rec != expected_next_seq[static_cast<std::size_t>(tid)])
            {
                order_ok = false;
                break;
            }
            ++expected_next_seq[static_cast<std::size_t>(tid)];
            pos = nl + 1;
        }
        CHECK(order_ok);
        for(int tid = 0; tid < THREAD_COUNT; ++tid)
        {
            CHECK_EQ(expected_next_seq[static_cast<std::size_t>(tid)], RECORDS_PER_THREAD);
        }

        RemoveTempFile(path);
    }

    // 6. 包装后底层 target->setLevel() 级别过滤依然生效
    {
        const auto path = test::TempLogPath("async_target_level");
        auto target = logger::MakeFileAppender(path.string());
        target->setLevel(logger::LogLevel::Level::LOG_LV_WARN);

        auto log = std::make_shared<logger::Logger>("async_level");
        log->setFormatter("%p|%m%n");
        log->addAppender(logger::MakeAsyncAppender(target));

        LOGGER_LOG_DEBUG(log) << "d";
        LOGGER_LOG_INFO(log) << "i";
        LOGGER_LOG_WARN(log) << "w";
        LOGGER_LOG_ERROR(log) << "e";
        log->flush();

        CHECK_EQ(test::ReadFile(path), std::string("WARN|w\nERROR|e\n"));
        RemoveTempFile(path);
    }

    // 7. 超长单条记录（> 4KB Ring 容量）：Block 下保序完整写出，Drop 下直接丢弃计数
    {
        const std::string huge_msg(16384, 'Q');

        // 7a. Block 保序验证：before -> huge -> after
        {
            const auto path = test::TempLogPath("async_huge_block");
            auto log = std::make_shared<logger::Logger>("async_huge_block");
            log->setFormatter("%m%n");

            logger::AsyncAppenderOptions opts;
            opts.ring_buffer_size = 4096;
            opts.overflow_policy = logger::AsyncOverflowPolicy::Block;
            log->addAppender(logger::MakeAsyncAppender(logger::MakeFileAppender(path.string()), opts));

            LOGGER_LOG_INFO(log) << "before";
            LOGGER_LOG_INFO(log) << huge_msg;
            LOGGER_LOG_INFO(log) << "after";
            log->sync();

            CHECK_EQ(test::ReadFile(path), "before\n" + huge_msg + "\nafter\n");
            RemoveTempFile(path);
        }

        // 7b. Drop 非阻塞丢弃验证
        {
            const auto path = test::TempLogPath("async_huge_drop");
            auto log = std::make_shared<logger::Logger>("async_huge_drop");
            log->setFormatter("%m%n");

            logger::AsyncAppenderOptions opts;
            opts.ring_buffer_size = 4096;
            opts.overflow_policy = logger::AsyncOverflowPolicy::Drop;
            auto async_appender = logger::MakeAsyncAppender(logger::MakeFileAppender(path.string()), opts);
            log->addAppender(async_appender);

            LOGGER_LOG_INFO(log) << huge_msg;
            log->flush();

            CHECK_EQ(logger::GetAsyncDroppedCount(async_appender), std::size_t{1});
            CHECK(test::ReadFile(path).empty());
            RemoveTempFile(path);
        }
    }

    // 8. Drop 策略满环真实触发丢弃计数 + “落盘行数 + 丢弃数 == 总发送数”守恒校验
    {
        constexpr std::size_t TOTAL_SENT = 400;
        const auto path = test::TempLogPath("async_drop_full");
        auto log = std::make_shared<logger::Logger>("async_drop");
        log->setFormatter("%m%n");

        logger::AsyncAppenderOptions opts;
        opts.ring_buffer_size = 4096; // 4KB 小环，400 条（每条约 40B+16B头 ≈ 22KB）必然溢出
        opts.poll_interval = std::chrono::milliseconds(2000);
        opts.overflow_policy = logger::AsyncOverflowPolicy::Drop;
        auto async_appender = logger::MakeAsyncAppender(logger::MakeFileAppender(path.string()), opts);
        log->addAppender(async_appender);

        logger::PrewarmAsyncAppender(async_appender);
        std::this_thread::sleep_for(std::chrono::milliseconds(15)); // 让后台进入休眠，确保写爆小环

        const std::string payload(32, 'D');
        for(std::size_t i = 0; i < TOTAL_SENT; ++i)
        {
            LOGGER_LOG_INFO(log) << payload << i;
        }
        log->flush();

        const std::size_t written_lines = test::CountLines(test::ReadFile(path));
        const std::size_t dropped_lines = logger::GetAsyncDroppedCount(async_appender);
        CHECK(dropped_lines > 0);
        CHECK_EQ(written_lines + dropped_lines, TOTAL_SENT);

        RemoveTempFile(path);
    }

    // 9. 对称生命周期：短命线程退出自动回收 RingSlot + 常驻线程不拖延已移除 Appender 析构
    {
        const auto path = test::TempLogPath("async_lifecycle");
        auto target = logger::MakeFileAppender(path.string());

        // 9a. 30 个短命线程依次写日志退出，后台空闲后活跃 Ring 数量必须回收到 0
        {
            logger::AsyncAppenderOptions opts;
            opts.ring_buffer_size = 4096;
            opts.poll_interval = std::chrono::milliseconds(2);
            auto async_appender = logger::MakeAsyncAppender(target, opts);
            auto log = std::make_shared<logger::Logger>("async_reclaim");
            log->setFormatter("%m%n");
            log->addAppender(async_appender);

            for(int i = 0; i < 30; ++i)
            {
                std::thread short_lived([log, i]() {
                    LOGGER_LOG_INFO(log) << "ephemeral-" << i;
                });
                short_lived.join();
            }

            // 注意：主线程自己没在这个 log 上打过日志，因此全部 30 个 Ring 都来自已退出的短命线程
            log->flush();

            bool reclaimed_all = false;
            for(int attempt = 0; attempt < 100; ++attempt)
            {
                if(logger::detail::AppenderAccess::GetActiveRingCount(async_appender) == 0)
                {
                    reclaimed_all = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            CHECK(reclaimed_all);
            CHECK_EQ(test::CountLines(test::ReadFile(path)), std::size_t{30});
        }

        // 9b. 当前主线程保持存活（TLS 仍活着），移除并 reset AsyncAppender 后对象必须立即析构
        {
            auto log = std::make_shared<logger::Logger>("async_remove_immediate");
            log->setFormatter("%m%n");
            auto async_appender = logger::MakeAsyncAppender(target);
            std::weak_ptr<logger::Appender> weak_ref = async_appender;

            log->addAppender(async_appender);
            LOGGER_LOG_INFO(log) << "from-alive-main-thread";
            log->removeAppender(async_appender);
            async_appender.reset();

            CHECK(weak_ref.expired());
            CHECK_EQ(test::CountLines(test::ReadFile(path)), std::size_t{31});
        }

        RemoveTempFile(path);
    }

    return test::Summary("test_async");
}
