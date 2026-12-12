#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>

#include <logger/log.h>

#include "test_support.h"

int main()
{
    const std::filesystem::path output_path = test::TempLogPath("basic");

    // 基本写入：流式接口和自定义格式。
    {
        auto logger = std::make_shared<logger::Logger>("basic");
        logger->setFormatter("%p|%c|%m%n");
        logger->addAppender(logger::MakeFileAppender(output_path.string()));

        LOGGER_LOG_DEBUG(logger) << "debug message";
        LOGGER_LOG_INFO(logger) << "info message";
        LOGGER_LOG_WARN(logger) << "warn message";
        LOGGER_LOG_ERROR(logger) << "error message";
        LOGGER_LOG_FATAL(logger) << "fatal message";

        const char character = 'a';
        const int integer = 42;
        LOGGER_LOG_INFO(logger) << "c=" << character << " i=" << integer << " str=text";

        logger->sync();

        const std::string content = test::ReadFile(output_path);
        CHECK_EQ(test::CountLines(content), std::size_t{6});
        CHECK(content.find("DEBUG|basic|debug message\n") != std::string::npos);
        CHECK(content.find("INFO|basic|info message\n") != std::string::npos);
        CHECK(content.find("WARN|basic|warn message\n") != std::string::npos);
        CHECK(content.find("ERROR|basic|error message\n") != std::string::npos);
        CHECK(content.find("FATAL|basic|fatal message\n") != std::string::npos);
        CHECK(content.find("INFO|basic|c=a i=42 str=text\n") != std::string::npos);
    }

    // 级别过滤：logger 级别高于记录级别时不写。
    {
        const std::filesystem::path level_path = test::TempLogPath("level");
        auto logger = std::make_shared<logger::Logger>("level");
        logger->setFormatter("%p|%m%n");
        logger->setLevel(logger::LogLevel::Level::LOG_LV_WARN);
        logger->addAppender(logger::MakeFileAppender(level_path.string()));

        LOGGER_LOG_DEBUG(logger) << "hidden debug";
        LOGGER_LOG_INFO(logger) << "hidden info";
        LOGGER_LOG_WARN(logger) << "visible warn";
        LOGGER_LOG_ERROR(logger) << "visible error";

        logger->sync();

        const std::string content = test::ReadFile(level_path);
        CHECK_EQ(test::CountLines(content), std::size_t{2});
        CHECK(content.find("hidden") == std::string::npos);
        CHECK(content.find("WARN|visible warn\n") != std::string::npos);
        CHECK(content.find("ERROR|visible error\n") != std::string::npos);
    }

    // Appender 级别的二次过滤。
    {
        const std::filesystem::path appender_path = test::TempLogPath("appender_level");
        auto logger = std::make_shared<logger::Logger>("appender_level");
        logger->setFormatter("%p|%m%n");
        logger->addAppender(logger::MakeFileAppender(appender_path.string()));

        // Logger 允许所有级别，但 Appender 只接受 ERROR 及以上。
        auto appender = logger::MakeFileAppender((std::filesystem::path(output_path).parent_path() /
                                                  "logger_test_appender_level_second.log")
                                                     .string());
        appender->setLevel(logger::LogLevel::Level::LOG_LV_ERROR);
        logger->addAppender(appender);

        LOGGER_LOG_INFO(logger) << "info to both";
        LOGGER_LOG_ERROR(logger) << "error to both";

        logger->sync();

        const std::string all_levels = test::ReadFile(appender_path);
        CHECK_EQ(test::CountLines(all_levels), std::size_t{2});

        appender->sync();
        const std::string error_only =
            test::ReadFile(std::filesystem::path(output_path).parent_path() /
                           "logger_test_appender_level_second.log");
        CHECK_EQ(test::CountLines(error_only), std::size_t{1});
        CHECK(error_only.find("error to both") != std::string::npos);
        CHECK(error_only.find("info to both") == std::string::npos);
    }

    // 超长消息必须完整保留（覆盖 InlineBuffer 的堆切换路径）。
    {
        const std::filesystem::path long_path = test::TempLogPath("long");
        auto logger = std::make_shared<logger::Logger>("long");
        logger->setFormatter("%m%n");
        logger->addAppender(logger::MakeFileAppender(long_path.string()));

        const std::string long_message(8192, 'z');
        LOGGER_LOG_INFO(logger) << long_message;
        logger->sync();

        const std::string content = test::ReadFile(long_path);
        CHECK_EQ(content.size(), long_message.size() + 1);
        CHECK_EQ(content, long_message + "\n");
    }

    // Logger 级别 / 名称 / 格式的读写接口。
    {
        auto logger = std::make_shared<logger::Logger>("config");
        CHECK_EQ(std::string(logger->getName()), std::string("config"));
        CHECK(logger->getLevel() == logger::LogLevel::Level::LOG_LV_DEBUG);

        logger->setLevel(logger::LogLevel::Level::LOG_LV_ERROR);
        CHECK(logger->getLevel() == logger::LogLevel::Level::LOG_LV_ERROR);
        CHECK(!logger->shouldLog(logger::LogLevel::Level::LOG_LV_INFO));
        // 直接构造的 Logger 没有 Appender，也没有挂到 root 上；
        // shouldLog() 在"没有输出目的地"时返回 false。
        CHECK(!logger->shouldLog(logger::LogLevel::Level::LOG_LV_ERROR));

        logger->setFormatter("%m%n");
        CHECK_EQ(logger->getFormatterPattern(), std::string("%m%n"));

        logger->clearAppenders();
        logger->addAppender(nullptr); // 空指针被忽略，不应崩溃

        // 通过 GetLogger 创建的 logger 会自动挂到 root 上；
        // root 默认带 stdout appender，因此即使自己没有 appender 也能输出。
        auto fallback = logger::GetLogger("config.fallback");
        fallback->setLevel(logger::LogLevel::Level::LOG_LV_ERROR);
        CHECK(fallback->shouldLog(logger::LogLevel::Level::LOG_LV_ERROR));
        CHECK(!fallback->shouldLog(logger::LogLevel::Level::LOG_LV_INFO));
    }

    // 同名 logger 必须返回同一个实例。
    {
        auto first = logger::GetLogger("shared_name");
        auto second = logger::GetLogger("shared_name");
        CHECK(first != nullptr);
        CHECK(first == second);
        CHECK(logger::GetRootLogger() != nullptr);
        CHECK_EQ(std::string(logger::GetRootLogger()->getName()), std::string("root"));

        // 空名字返回 nullptr。
        CHECK(logger::GetLogger("") == nullptr);
    }

    // 非法格式串必须抛出 std::invalid_argument。
    {
        auto logger = std::make_shared<logger::Logger>("invalid_pattern");
        bool threw = false;
        try
        {
            logger->setFormatter("%d{missing-brace");
        }
        catch(const std::invalid_argument&)
        {
            threw = true;
        }
        CHECK(threw);
    }

    std::error_code error;
    std::filesystem::remove(output_path, error);
    std::filesystem::remove(std::filesystem::path(output_path).parent_path() /
                                "logger_test_appender_level_second.log",
                            error);

    return test::Summary("test_logger");
}
