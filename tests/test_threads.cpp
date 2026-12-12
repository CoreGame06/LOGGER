// 并发写入测试：
// - 多个线程共享同一个 Logger / Appender；
// - 每条日志必须完整成行，不能被其它线程截断或拼接到中间；
// - 行数必须等于所有线程写入次数之和。
#include <charconv>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <logger/log.h>
#include <logger/thread_utils.h>

#include "test_support.h"

namespace {

constexpr int THREAD_COUNT = 8;
constexpr int RECORDS_PER_THREAD = 1000;

// 解析形如 "w3|T3-941" 的行，返回线程序号；格式不符返回 -1。
int ParseThreadIndex(std::string_view line)
{
    if(line.size() < 4 || line[0] != 'w' || line[1] < '0' || line[1] > '9' || line[2] != '|')
    {
        return -1;
    }
    return line[1] - '0';
}

} // namespace

int main()
{
    // %N 来自公开的线程工具接口。
    logger::SetThreadName("main");
    CHECK_EQ(std::string(logger::GetThreadName()), std::string("main"));
    CHECK(logger::GetThreadId() != 0);

    // 空名字表示恢复系统线程名，不应崩溃，也不应为空。
    logger::SetThreadName("");
    CHECK(!logger::GetThreadName().empty());

    const std::filesystem::path output_path = test::TempLogPath("threads");

    auto logger = std::make_shared<logger::Logger>("threads");
    logger->setFormatter("%N|%m%n");
    logger->addAppender(logger::MakeFileAppender(output_path.string()));

    std::vector<std::thread> threads;
    threads.reserve(THREAD_COUNT);
    for(int thread_index = 0; thread_index < THREAD_COUNT; ++thread_index)
    {
        threads.emplace_back([logger, thread_index]() {
            logger::SetThreadName("w" + std::to_string(thread_index));
            const std::string prefix = "T" + std::to_string(thread_index) + "-";
            for(int record = 0; record < RECORDS_PER_THREAD; ++record)
            {
                LOGGER_LOG_INFO(logger) << prefix << record;
            }
        });
    }

    for(std::thread& thread : threads)
    {
        thread.join();
    }
    logger->sync();

    const std::string content = test::ReadFile(output_path);
    CHECK_EQ(test::CountLines(content), std::size_t{THREAD_COUNT * RECORDS_PER_THREAD});

    // 逐行校验：
    // 1) 每行都必须以 '\n' 结尾（最后一行之后不应有残缺数据）；
    // 2) 每行只能包含一个 "T<digit>-<number>"，说明没有被其它线程插入内容；
    // 3) 每个线程的 1000 条记录都必须出现且只出现一次。
    std::vector<int> counts(THREAD_COUNT, 0);
    std::vector<bool> seen(THREAD_COUNT * RECORDS_PER_THREAD, false);
    std::size_t line_count = 0;
    std::size_t position = 0;
    while(position < content.size())
    {
        const std::size_t newline = content.find('\n', position);
        CHECK(newline != std::string::npos);
        if(newline == std::string::npos)
        {
            break;
        }

        const std::string_view line(content.data() + position, newline - position);
        ++line_count;

        const int thread_index = ParseThreadIndex(line);
        CHECK(thread_index >= 0 && thread_index < THREAD_COUNT);
        if(thread_index >= 0 && thread_index < THREAD_COUNT)
        {
            ++counts[static_cast<std::size_t>(thread_index)];

            // 行的剩余部分必须是 "T<idx>-<record>"，且不能再出现 '|'。
            const std::string_view payload = line.substr(3);
            CHECK(payload.rfind('|') == std::string_view::npos);
            CHECK(payload.size() >= 4); // "T0-0"
            CHECK_EQ(payload.substr(0, 2),
                     std::string("T") + static_cast<char>('0' + thread_index));
            CHECK(payload[2] == '-');

            int record = -1;
            const auto result = std::from_chars(payload.data() + 3, payload.data() + payload.size(), record);
            CHECK(result.ec == std::errc());
            CHECK(result.ptr == payload.data() + payload.size());
            CHECK(record >= 0 && record < RECORDS_PER_THREAD);
            if(record >= 0 && record < RECORDS_PER_THREAD)
            {
                const std::size_t index =
                    static_cast<std::size_t>(thread_index * RECORDS_PER_THREAD + record);
                CHECK(!seen[index]); // 同一条记录不能重复出现
                seen[index] = true;
            }
        }

        position = newline + 1;
    }

    CHECK_EQ(line_count, std::size_t{THREAD_COUNT * RECORDS_PER_THREAD});
    for(const int count : counts)
    {
        CHECK_EQ(count, RECORDS_PER_THREAD);
    }

    std::error_code error;
    std::filesystem::remove(output_path, error);

    return test::Summary("test_threads");
}
