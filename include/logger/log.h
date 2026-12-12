#ifndef LOGGER_INCLUDE_LOGGER_LOG_H
#define LOGGER_INCLUDE_LOGGER_LOG_H

#include <cstddef>
#include <ostream>
#include <string_view>

#include <logger/appender.h>
#include <logger/log_level.h>
#include <logger/logger.h>
#include <logger/types.h>

// 使用方式：
//   LOGGER_LOG_INFO(logger) << "player " << id << " joined";
//   LOGGER_INFO << "uses the root logger";
//
// LOGGER_LOG_INFO(logger) 展开成一个 LogLine 临时对象，
// 该对象在整条语句结束时析构，析构时才把日志提交给 Logger。

namespace logger::detail {

// Fast Pimpl
// 传统 Pimpl 在日志库里有一个致命伤：
// 每打印一条日志都要构造一个 LogLine 临时对象，
// 如果用 unique_ptr<Impl>，
// 就意味着每打一条日志都要做一次 new（堆内存分配）和一次 delete。
// 在高频打日志的场景下，堆分配和锁竞争会让性能雪崩。

// 所以这里 在 LogLine 内部
//直接预留一块 1024 字节的裸内存 m_implStorage。
class LogLine final
{
public:
    LogLine(Logger& logger, LogLevel::Level level, u32 line, std::string_view file_name);
    ~LogLine() noexcept;

    LogLine(const LogLine&) = delete;
    LogLine& operator=(const LogLine&) = delete;
    LogLine(LogLine&&) = delete;
    LogLine& operator=(LogLine&&) = delete;

    [[nodiscard]] std::ostream& stream() noexcept;
    // 返回 std::ostream&，让 LOGGER_LOG_INFO(logger) << x 可以继续使用流式接口。

private:
    struct Impl;

    // Impl 直接构造在 LogLine 的栈内存里，避免每条日志一次堆分配。
    static constexpr std::size_t LOG_LINE_IMPL_SIZE = 1024;

    alignas(std::max_align_t) std::byte m_implStorage[LOG_LINE_IMPL_SIZE];

    [[nodiscard]] Impl& getImpl() noexcept;
};

} // namespace logger::detail

#define LOGGER_LOG_LEVEL(logger_ptr, level)                                                        \
    if (auto logger_log_instance = (logger_ptr); !logger_log_instance) {}                          \
    else if (const auto logger_log_level = (level);                                            \
             !logger_log_instance->shouldLog(logger_log_level)) {}                             \
    else ::logger::detail::LogLine(*logger_log_instance, logger_log_level, __LINE__, __FILE__) \
        .stream()

#define LOGGER_LOG_DEBUG(logger_ptr) LOGGER_LOG_LEVEL((logger_ptr), ::logger::LogLevel::Level::LOG_LV_DEBUG)
#define LOGGER_LOG_INFO(logger_ptr) LOGGER_LOG_LEVEL((logger_ptr), ::logger::LogLevel::Level::LOG_LV_INFO)
#define LOGGER_LOG_WARN(logger_ptr) LOGGER_LOG_LEVEL((logger_ptr), ::logger::LogLevel::Level::LOG_LV_WARN)
#define LOGGER_LOG_ERROR(logger_ptr) LOGGER_LOG_LEVEL((logger_ptr), ::logger::LogLevel::Level::LOG_LV_ERROR)
#define LOGGER_LOG_FATAL(logger_ptr) LOGGER_LOG_LEVEL((logger_ptr), ::logger::LogLevel::Level::LOG_LV_FATAL)

#define LOGGER_LOG_ROOT() ::logger::GetRootLogger()
#define LOGGER_LOG_NAME(name) ::logger::GetLogger((name))

// 使用全局 root logger 的便捷写法。
#define LOGGER_DEBUG LOGGER_LOG_DEBUG(::logger::GetRootLogger())
#define LOGGER_INFO LOGGER_LOG_INFO(::logger::GetRootLogger())
#define LOGGER_WARN LOGGER_LOG_WARN(::logger::GetRootLogger())
#define LOGGER_ERROR LOGGER_LOG_ERROR(::logger::GetRootLogger())
#define LOGGER_FATAL LOGGER_LOG_FATAL(::logger::GetRootLogger())

#endif // LOGGER_INCLUDE_LOGGER_LOG_H

// LOGGER_INFO << "你好" << 123;
// LOGGER_LOG_INFO(::logger::GetRootLogger()) << "你好" << 123;