#ifndef LOGGER_SRC_UTILS_SYSTEM_UTILS_H
#define LOGGER_SRC_UTILS_SYSTEM_UTILS_H

#include <chrono>

namespace logger::detail {

// 进程启动至今经过的时间，用于 %r 格式项。
[[nodiscard]] std::chrono::steady_clock::duration GetElapsedTime() noexcept;

} // namespace logger::detail

#endif // LOGGER_SRC_UTILS_SYSTEM_UTILS_H
