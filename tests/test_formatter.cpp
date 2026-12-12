// 覆盖所有格式指令，确认 %d/%u/%r/%p/%c/%t/%N/%f/%l/%%/%T/%m 的输出形状。
#include <charconv>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <logger/log.h>
#include <logger/thread_utils.h>

#include "test_support.h"

namespace {

std::vector<std::string> Split(std::string_view text, char delimiter)
{
    std::vector<std::string> fields;
    std::size_t begin = 0;
    while(begin <= text.size())
    {
        const std::size_t end = text.find(delimiter, begin);
        if(end == std::string_view::npos)
        {
            fields.emplace_back(text.substr(begin));
            break;
        }
        fields.emplace_back(text.substr(begin, end - begin));
        begin = end + 1;
    }
    return fields;
}

bool AllDigits(std::string_view text)
{
    if(text.empty())
    {
        return false;
    }
    for(const char character : text)
    {
        if(character < '0' || character > '9')
        {
            return false;
        }
    }
    return true;
}

bool EndsWith(std::string_view text, std::string_view suffix)
{
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

} // namespace

int main()
{
    const std::filesystem::path output_path = test::TempLogPath("formatter");

    logger::SetThreadName("fmt");

    auto logger = std::make_shared<logger::Logger>("formatter");
    // 日期 | 微秒 | 起服毫秒 | 级别 | Logger 名 | 线程 ID | 线程名 | 文件 | 行号 | 字面 % | 制表符 | 消息
    logger->setFormatter("%d{%Y-%m-%d}|%u|%r|%p|%c|%t|%N|%f|%l|%%|%T|%m%n");
    logger->addAppender(logger::MakeFileAppender(output_path.string()));

    const int expected_line = __LINE__ + 1;
    LOGGER_LOG_INFO(logger) << "payload";

    logger->sync();
    const std::string content = test::ReadFile(output_path);
    CHECK_EQ(test::CountLines(content), std::size_t{1});
    CHECK(!content.empty() && content.back() == '\n');

    const std::vector<std::string> fields = Split(std::string_view(content).substr(0, content.size() - 1), '|');
    CHECK_EQ(fields.size(), std::size_t{12});
    if(fields.size() != 12)
    {
        return test::Summary("test_formatter");
    }

    // %d{%Y-%m-%d}
    CHECK_EQ(fields[0].size(), std::size_t{10});
    CHECK(fields[0][4] == '-' && fields[0][7] == '-');
    CHECK(AllDigits(fields[0].substr(0, 4)));
    CHECK(AllDigits(fields[0].substr(5, 2)));
    CHECK(AllDigits(fields[0].substr(8, 2)));

    // %u 固定 6 位微秒
    CHECK_EQ(fields[1].size(), std::size_t{6});
    CHECK(AllDigits(fields[1]));

    // %r 起服毫秒
    CHECK(AllDigits(fields[2]));
    unsigned long long elapsed = 0;
    const auto elapsed_result =
        std::from_chars(fields[2].data(), fields[2].data() + fields[2].size(), elapsed);
    CHECK(elapsed_result.ec == std::errc());
    CHECK(elapsed < 365ULL * 24 * 60 * 60 * 1000); // 进程启动时间应短于一年

    // %p / %c
    CHECK_EQ(fields[3], std::string("INFO"));
    CHECK_EQ(fields[4], std::string("formatter"));

    // %t
    CHECK(AllDigits(fields[5]));
    unsigned long long thread_id = 0;
    const auto thread_result =
        std::from_chars(fields[5].data(), fields[5].data() + fields[5].size(), thread_id);
    CHECK(thread_result.ec == std::errc());
    CHECK_EQ(thread_id, logger::GetThreadId());

    // %N
    CHECK_EQ(fields[6], std::string("fmt"));

    // %f / %l
    CHECK(EndsWith(fields[7], "test_formatter.cpp"));
    unsigned int line = 0;
    const auto line_result = std::from_chars(fields[8].data(), fields[8].data() + fields[8].size(), line);
    CHECK(line_result.ec == std::errc());
    CHECK_EQ(static_cast<int>(line), expected_line);

    // %% 字面量
    CHECK_EQ(fields[9], std::string("%"));

    // %T
    CHECK_EQ(fields[10], std::string("\t"));

    // %m
    CHECK_EQ(fields[11], std::string("payload"));

    std::error_code error;
    std::filesystem::remove(output_path, error);

    return test::Summary("test_formatter");
}
