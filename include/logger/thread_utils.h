#ifndef LOGGER_INCLUDE_LOGGER_THREAD_UTILS_H
#define LOGGER_INCLUDE_LOGGER_THREAD_UTILS_H

#include <string>
#include <string_view>

#include <logger/types.h>

namespace logger {

/**
 * @brief 获取当前线程 ID。
 *
 * 返回 Linux 内核线程 ID（gettid），首次调用后缓存到 thread_local。
 */
[[nodiscard]] u64 GetThreadId() noexcept;

/**
 * @brief 设置当前线程名称，供 %N 格式项输出。
 *
 * Linux 下同时写入内核线程名（最多 15 字节），方便调试器 / htop 识别。
 * 传入空字符串时恢复为系统线程名。
 */
void SetThreadName(std::string name);

/**
 * @brief 获取当前线程名称。
 */
[[nodiscard]] std::string_view GetThreadName() noexcept;

} // namespace logger

#endif // LOGGER_INCLUDE_LOGGER_THREAD_UTILS_H
