#include <string>
#include <string_view>

#include <logger/log_level.h>

#include "test_support.h"

namespace {

constexpr logger::LogLevel::Level ALL_LEVELS[] = {
    logger::LogLevel::Level::LOG_LV_DEBUG,
    logger::LogLevel::Level::LOG_LV_INFO,
    logger::LogLevel::Level::LOG_LV_WARN,
    logger::LogLevel::Level::LOG_LV_ERROR,
    logger::LogLevel::Level::LOG_LV_FATAL,
    logger::LogLevel::Level::LOG_LV_OFF,
};

constexpr std::string_view ALL_NAMES[] = {"DEBUG", "INFO", "WARN", "ERROR", "FATAL", "OFF"};

} // namespace

int main()
{
    // ToString / FromString 必须一一对应。
    for(std::size_t index = 0; index < std::size(ALL_LEVELS); ++index)
    {
        CHECK_EQ(logger::LogLevel::ToString(ALL_LEVELS[index]), std::string(ALL_NAMES[index]));
        CHECK(logger::LogLevel::FromString(ALL_NAMES[index]) == ALL_LEVELS[index]);
    }

    // 大小写不敏感。
    CHECK(logger::LogLevel::FromString("debug") == logger::LogLevel::Level::LOG_LV_DEBUG);
    CHECK(logger::LogLevel::FromString("Info") == logger::LogLevel::Level::LOG_LV_INFO);
    CHECK(logger::LogLevel::FromString("wArN") == logger::LogLevel::Level::LOG_LV_WARN);
    CHECK(logger::LogLevel::FromString("error") == logger::LogLevel::Level::LOG_LV_ERROR);
    CHECK(logger::LogLevel::FromString("FATAL") == logger::LogLevel::Level::LOG_LV_FATAL);

    // 未识别的短输入回退到 OFF。
    CHECK(logger::LogLevel::FromString("TRACE") == logger::LogLevel::Level::LOG_LV_OFF);
    CHECK(logger::LogLevel::FromString("") == logger::LogLevel::Level::LOG_LV_OFF);

    // 长度达到 6 字节时回退到 INFO。
    CHECK(logger::LogLevel::FromString("DEBUGG") == logger::LogLevel::Level::LOG_LV_INFO);
    CHECK(logger::LogLevel::FromString("THIS_IS_A_VERY_LONG_LEVEL_NAME") ==
          logger::LogLevel::Level::LOG_LV_INFO);

    // 级别枚举值本身必须严格递增，过滤逻辑依赖它。
    for(std::size_t index = 1; index < std::size(ALL_LEVELS); ++index)
    {
        CHECK(static_cast<logger::u8>(ALL_LEVELS[index]) >
              static_cast<logger::u8>(ALL_LEVELS[index - 1]));
    }

    return test::Summary("test_log_level");
}
