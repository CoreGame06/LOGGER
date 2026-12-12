#ifndef LOGGER_INCLUDE_LOGGER_APPENDER_H
#define LOGGER_INCLUDE_LOGGER_APPENDER_H

// Appender 负责把一条已经格式化好的日志写出去。
#include <memory>
#include <string>
#include <chrono>
#include <cstddef>
#include <logger/types.h>

#include <logger/log_level.h>

namespace logger {

// 用于访问 Appender 的私有实现，避免把内部实现暴露到公共 API。
namespace detail {
class AppenderAccess;
}

// 异步缓冲区满时的策略
enum class AsyncOverflowPolicy : u8
{
    Block = 0,  // 等待后台线程腾出空间
    Drop = 1,   // 直接丢弃
};

struct AsyncAppenderOptions
{
    std::size_t ring_buffer_size = 2 * 1024 * 1024; // 缓冲区容量 2MiB
    std::chrono::milliseconds poll_interval{2}; // 后台轮询间隔
    AsyncOverflowPolicy overflow_policy = AsyncOverflowPolicy::Block;
    int worker_cpu_affinity = -1; // 后台线程绑定CPU核
};

class Appender final
{
public:
    class Impl;
    ~Appender() = default;

    Appender(const Appender&) = delete;
    Appender& operator=(const Appender&) = delete;
    Appender(Appender&&) = delete;
    Appender& operator=(Appender&&) = delete;

    void setLevel(LogLevel::Level level) noexcept;
    [[nodiscard]] LogLevel::Level getLevel() const noexcept;

    void flush(); // 程序缓冲区 -> 操作系统缓冲区
    void sync();  // 操作系统缓冲区 -> 磁盘

private:
    // 外部不能直接构造 Appender，必须走下面的工厂函数。
    explicit Appender(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> m_impl;
    friend std::shared_ptr<Appender> MakeStdoutAppender();
    friend std::shared_ptr<Appender> MakeFileAppender(std::string file_name);
    friend std::shared_ptr<Appender> MakeAsyncAppender(std::shared_ptr<Appender> target,
                                                       AsyncAppenderOptions options);
    friend class detail::AppenderAccess;
};

using AppenderPtr = std::shared_ptr<Appender>;

[[nodiscard]] AppenderPtr MakeStdoutAppender();
[[nodiscard]] AppenderPtr MakeFileAppender(std::string file_name);

// auto appender = logger::MakeFileAppender("app.log");
// 创建一个往 app.log 写日志的对象

//===============异步部分=================//

[[nodiscard]] AppenderPtr MakeAsyncAppender(AppenderPtr target,
                                            AsyncAppenderOptions options = {});
[[nodiscard]] std::size_t GetAsyncDroppedCount(const AppenderPtr& appender) noexcept;
void PrewarmAsyncAppender(const AppenderPtr& appender);


} // namespace logger

#endif // LOGGER_INCLUDE_LOGGER_APPENDER_H
