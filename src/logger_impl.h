#ifndef LOGGER_SRC_LOGGER_IMPL_H
#define LOGGER_SRC_LOGGER_IMPL_H

#include <atomic>
#include <memory>
#include <shared_mutex>
#include <string>
#include <vector>

#include <logger/logger.h>

#include "formatter.h"
#include "log_record.h"

// 对于每一个模块，有一个对应的对象
// 对于同一个模块（网络，数据库等等），一个对象供多个线程使用
// 所以才需要 shared_mutex m_mutex
// shared_ptr m_formatter

namespace logger {

class Logger::Impl
{
public:
    explicit Impl(std::string name);
    [[nodiscard]] bool shouldLog(LogLevel::Level level) const noexcept;
    // 成员函数末尾的const承诺的是
    // 调用我，不会修改我所属于的那个对象（this 指向的对象）的成员变量。
    // mutable 除外
    void submit(const detail::LogRecordView& record) noexcept;
    // submit 就是日志的主处理流水线——从 LogRecordView 开始，
    // 经过"过滤 → 找出口 → 格式化 → 分发到各 Appender"，把一条日志真正处理掉。
    void setLevel(LogLevel::Level level) noexcept;
    [[nodiscard]] LogLevel::Level getLevel() const noexcept;
    [[nodiscard]] std::string_view getName() const noexcept;
    void setFormatter(std::shared_ptr<const detail::Formatter> formatter);
    [[nodiscard]] std::shared_ptr<const detail::Formatter> getFormatter() const noexcept;
    void addAppender(AppenderPtr appender);
    void removeAppender(const AppenderPtr& appender);
    void clearAppenders();

    void flush();
    void sync();
    // setRoot 和 submit 只有 Impl 有，logger 没有
    void setRoot(const LoggerPtr& root) noexcept;
private:
    std::string m_name;
    std::atomic<LogLevel::Level> m_level{LogLevel::Level::LOG_LV_DEBUG};
    std::atomic<bool> m_hasAppenders{false};

    mutable std::shared_mutex m_mutex;
    // 日志会被很多线程使用，
    // 日志线程在读配置（有哪些 appender、用哪个 formatter）；
    // 偶尔有线程在改配置（addAppender / removeAppender / setFormatter）。
    // 所以需要加锁，这里读多写少，适合加这个锁
    // 有些读取函数标了 const，这使得它们修改不了成员，而有些情况需要加锁，
    // 所以这里把这个变量设置为 mutable，让const函数可以加锁
    std::shared_ptr<const detail::Formatter> m_formatter;
    std::vector<AppenderPtr> m_appenders;

    LoggerPtr m_root;
};

namespace detail {
/**
 * LoggerAccess本质上是一个内部权限访问的桥梁，
 * 用于在不扩大Logger公共API的情况下，访问其私有实现
 */
class LoggerAccess final
{
public:
    static void Submit(Logger& logger, const LogRecordView& record) noexcept;
    static void SetRoot(Logger& logger, const LoggerPtr& root) noexcept;
};

} // namespace detail
} // namespace logger

#endif // LOGGER_SRC_LOGGER_IMPL_H
