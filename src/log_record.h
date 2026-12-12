#ifndef LOGGER_SRC_LOG_RECORD_H
#define LOGGER_SRC_LOG_RECORD_H

#include <chrono>
#include <string_view>

#include <logger/log_level.h>
#include <logger/types.h>

namespace logger::detail {

// 这个是一个日志的结构体
// InlineBuffer 是输出的接口
// 日志内容传给 InlineBuffer 输出

struct LogRecordView
{
    LogLevel::Level m_level = LogLevel::Level::LOG_LV_DEBUG;
    std::string_view m_loggerName; // 日志器的名字
    std::string_view m_message; // 日志内容
    std::chrono::system_clock::time_point m_timestamp; // 时间戳
    std::chrono::steady_clock::duration m_elapsed; // 起服已过时间
    u64 m_threadId = 0; // 线程ID
    std::string_view m_threadName; // 线程名
    std::string_view m_fileName; // 文件名
    u32 m_line = 0; // 行号
};

} // namespace logger::detail

#endif // LOGGER_SRC_LOG_RECORD_H