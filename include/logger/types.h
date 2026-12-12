#ifndef LOGGER_INCLUDE_LOGGER_TYPES_H
#define LOGGER_INCLUDE_LOGGER_TYPES_H

#include <cstdint>

namespace logger {

// 固定宽度的整数别名，避免不同平台上 int / long 宽度不一致。
using u8 = std::uint8_t;
using s8 = std::int8_t;
using u16 = std::uint16_t;
using s16 = std::int16_t;
using u32 = std::uint32_t;
using s32 = std::int32_t;
using u64 = std::uint64_t;
using s64 = std::int64_t;

} // namespace logger

#endif // LOGGER_INCLUDE_LOGGER_TYPES_H
