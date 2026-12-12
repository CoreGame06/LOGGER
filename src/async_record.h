#ifndef LOGGER_SRC_ASYNC_RECORD_H
#define LOGGER_SRC_ASYNC_RECORD_H

#include <chrono>          
#include <logger/types.h>  
namespace logger::detail {


struct AsyncRecordHeader
{
    u64 timestamp_ns = 0;  // 8
    u32 payload_len = 0;   // 4
    u8 level = 0;          // 1
    u8 padding[3]{};   // 保证结构体对齐
};

static_assert(sizeof(AsyncRecordHeader) == 16, "AsyncRecordHeader must be 16 bytes");

[[nodiscard]] inline u64 NowSteadyNanos() noexcept
{
    const auto now =
    std::chrono::steady_clock::now().time_since_epoch();
    return
    static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

} // namespace logger::detail

#endif // LOGGER_SRC_ASYNC_RECORD_H