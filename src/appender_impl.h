#ifndef LOGGER_SRC_APPENDER_IMPL_H
#define LOGGER_SRC_APPENDER_IMPL_H

#include <atomic>
#include <mutex>
#include <string>
#include <string_view>

#include <logger/appender.h>

namespace logger {

class Appender::Impl
{
public:
    virtual ~Impl() = default;
    void append(LogLevel::Level level, std::string_view formatted_record) noexcept;
    void setLevel(LogLevel::Level level) noexcept;
    [[nodiscard]] LogLevel::Level getLevel() const noexcept;
    virtual void flush();
    virtual void sync();

    virtual void writeBatch(std::string_view first_chunk,
    std::string_view second_chunk = {}) noexcept;

    [[nodiscard]] virtual std::size_t getDroppedCount() const noexcept
    {
        return 0;
    }
    [[nodiscard]] virtual std::size_t getActiveRingCount() noexcept
    {
        return 0;
    }
    virtual void prewarmCurrentThread(){}

protected: // 只允许子类写，不允许外部使用

    virtual void doAppend(LogLevel::Level level,std::string_view formatted_record);
    virtual void writeUnlocked(std::string_view formatted_record) noexcept = 0;
    virtual void flushUnlocked() noexcept = 0;
    virtual void syncUnlocked() noexcept = 0;

    std::mutex m_mutex;

private:
    std::atomic<LogLevel::Level> m_level{LogLevel::Level::LOG_LV_DEBUG};
};

namespace detail {

class AppenderAccess final
{
public:
    static void Append(const AppenderPtr& appender, LogLevel::Level level, 
                        std::string_view formatted_record) noexcept;
    // 属于"类本身"，不属于任何对象
    static void WriteBatch(const AppenderPtr& appender,
                            std::string_view first_chunk,
                            std::string_view second_chunk = {})
                            noexcept;
    [[nodiscard]] static std::size_t GetDroppedCount(const
    AppenderPtr& appender) noexcept;
    [[nodiscard]] static std::size_t GetActiveRingCount(const AppenderPtr& appender) noexcept;
    static void PrewarmCurrentThread(const AppenderPtr& appender);
};

} // namespace detail
} // namespace logger

#endif // LOGGER_SRC_APPENDER_IMPL_H
