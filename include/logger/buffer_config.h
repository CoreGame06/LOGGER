#ifndef LOGGER_INCLUDE_LOGGER_BUFFER_CONFIG_H
#define LOGGER_INCLUDE_LOGGER_BUFFER_CONFIG_H

#include <cstddef>

namespace logger::detail {

// 单条日志内容的栈内联容量，超过后自动切换到堆上。
inline constexpr std::size_t LOG_MESSAGE_INLINE_CAPACITY = 128;

// 一条完整格式化记录（时间 + 线程 + 级别 + 位置 + 消息）的栈内联容量。
inline constexpr std::size_t FORMATTED_RECORD_INLINE_CAPACITY = 256;

} // namespace logger::detail

#endif // LOGGER_INCLUDE_LOGGER_BUFFER_CONFIG_H
