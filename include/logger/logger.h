#ifndef LOGGER_INCLUDE_LOGGER_LOGGER_H
#define LOGGER_INCLUDE_LOGGER_LOGGER_H

#include <memory>
#include <string>
#include <string_view>

#include <logger/appender.h>
#include <logger/log_level.h>

namespace logger {

namespace detail {
class LoggerAccess;
}

class Logger final
{
public:

//   Logger + Impl（Pimpl 模式）
//   是为了 “对外画好边界”：
//   把复杂的实现、锁、内部数据结构全藏在 `src/` 后面，
//   让用户看到的 `logger.h` 极其干净，
//   且改内部代码时不用让用户的项目全部重新编译。

    class Impl;

    explicit Logger(std::string name = "root");
    ~Logger(); // 析构函数需要知道 Impl 才可以，所以这里不生成

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;
    Logger(Logger&&) = delete;
    Logger& operator=(Logger&&) = delete;

    [[nodiscard]] bool shouldLog(LogLevel::Level level) const noexcept;
    void setLevel(LogLevel::Level level) noexcept;
    [[nodiscard]] LogLevel::Level getLevel() const noexcept;
    [[nodiscard]] std::string_view getName() const noexcept;

    void setFormatter(std::string_view pattern);
    [[nodiscard]] std::string getFormatterPattern() const;

    //Appender 负责把拼好的那一行写到指定地方
    // 一个 Logger 可以有多个 Appender。
    //比如加一个终端 Appender、再加一个文件 Appender，
    //Logger 就能把同一条格式化好的日志发给两者。
    //Logger::Impl 里的 m_appenders 就是这份输出目标列表，
    //addAppender() 会往这个列表里加一项
    void addAppender(AppenderPtr appender);
    void removeAppender(const AppenderPtr& appender);
    void clearAppenders();

    void flush();
    void sync();

private:
    std::unique_ptr<Impl> m_impl;
    friend class detail::LoggerAccess;
};

using LoggerPtr = std::shared_ptr<Logger>;

[[nodiscard]] LoggerPtr GetRootLogger();
[[nodiscard]] LoggerPtr GetLogger(std::string_view name);

} // namespace logger

#endif // LOGGER_INCLUDE_LOGGER_LOGGER_H
