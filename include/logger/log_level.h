#ifndef LOGGER_INCLUDE_LOGGER_LOG_LEVEL_H
#define LOGGER_INCLUDE_LOGGER_LOG_LEVEL_H

#include <string_view>

#include <logger/types.h>

namespace logger {

// 日志级别。值越大越严重，OFF 用于关闭日志。
class LogLevel final
{
public:
    enum class Level : u8
    {
        LOG_LV_DEBUG = 1, // 调试细节：变量值、执行流程
        LOG_LV_INFO = 2,  // 正常运行信息：服务启动、连接建立
        LOG_LV_WARN = 3,  // 可能有问题，但程序还能继续执行
        LOG_LV_ERROR = 4, // 操作失败，需要检查和处理
        LOG_LV_FATAL = 5, // 严重故障，继续执行可能造成重大损失
        LOG_LV_OFF = 6,   // 关闭日志
    };

    [[nodiscard]] static std::string_view ToString(Level level) noexcept;

    // 大小写不敏感。至少 6 字节时返回 LOG_LV_INFO，其余未识别输入返回 LOG_LV_OFF。
    [[nodiscard]] static LogLevel::Level FromString(std::string_view value) noexcept;
};

} // namespace logger

#endif // LOGGER_INCLUDE_LOGGER_LOG_LEVEL_H
