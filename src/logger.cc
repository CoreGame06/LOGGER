#include "logger_impl.h"

#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include <logger/types.h>
#include "detail/assert.h"

#include "appender_impl.h"

namespace logger {

constexpr std::string_view DEFAULT_LOG_PATTERN = "%d{%Y-%m-%d %H:%M:%S}.%u%Tthread=%t%T[%p]%T%f:%l%T%m%n";

Logger::Logger(std::string name)
    : m_impl(std::make_unique<Impl>(std::move(name)))
{}

Logger::~Logger() = default;

bool Logger::shouldLog(LogLevel::Level level) const noexcept
{
    return m_impl->shouldLog(level);
}

void Logger::setLevel(LogLevel::Level level) noexcept
{
    m_impl->setLevel(level);
}

LogLevel::Level Logger::getLevel() const noexcept
{
    return m_impl->getLevel();
}

std::string_view Logger::getName() const noexcept
{
    return m_impl->getName();
}

void Logger::setFormatter(std::string_view pattern)
{
    auto formatter = std::make_shared<const detail::Formatter>(pattern);
    // auto 等价于 std::shared_ptr<const Formatter>
    m_impl->setFormatter(std::move(formatter));
}

std::string Logger::getFormatterPattern() const
{
    const auto formatter = m_impl->getFormatter();
    return formatter == nullptr ? std::string() : formatter->getPattern();
}

void Logger::addAppender(AppenderPtr appender)
{
    m_impl->addAppender(std::move(appender));
}

void Logger::removeAppender(const AppenderPtr& appender)
{
    m_impl->removeAppender(appender);
}

void Logger::clearAppenders()
{
    m_impl->clearAppenders();
}

void Logger::flush()
{
    m_impl->flush();
}

void Logger::sync()
{
    m_impl->sync();
}

Logger::Impl::Impl(std::string name)
    : m_name(std::move(name))
{
    if(m_name.empty())
    {
        throw std::invalid_argument("logger name cannot be empty");
    }
    m_formatter = std::make_shared<const detail::Formatter>(DEFAULT_LOG_PATTERN);
}

// 判断这个级别的日志，到底有没有地方会被写出去？
// 先是级别够不够，再看有没有地方可以写
// shouldLog 是给调用者在"造日志之前"做的廉价预判
// 这里的造日志指的是准备 LogRecordView 里的数据
bool Logger::Impl::shouldLog(LogLevel::Level level) const noexcept
{
    if(static_cast<u8>(level) < static_cast<u8>(getLevel()))
    {
        return false;
    }
    if(m_hasAppenders.load(std::memory_order_acquire))
    {
        return true;
    }
    return m_root != nullptr && m_root->shouldLog(level);
}

void Logger::Impl::submit(const detail::LogRecordView& record) noexcept
{
    if(static_cast<u8>(record.m_level) < static_cast<u8>(getLevel()))
    {
        return;
    }
    std::shared_lock<std::shared_mutex> lock(m_mutex);
    if(m_appenders.empty())
    {
        lock.unlock();
        if(m_root != nullptr)
        {
            m_root->m_impl->submit(record);
        }
        return;
    }
    // InlineBuffer，它遇到长日志的时候，可能会使用堆内存
    // vector开辟堆内存的时候，会有极小概率抛bad_alloc异常，这里不能让异常逃逸出去
    try
    {
        detail::FormattedRecordBuffer formatted_record;
        m_formatter->format(record, formatted_record);
        for(const AppenderPtr& appender : m_appenders)
        {
            detail::AppenderAccess::Append(appender, record.m_level, formatted_record.view());
        }
    }
    // 如果try失败，我们往标准错误里打一条提示
    catch(...) // 捕获任意类型错误
    {
        constexpr std::string_view message = "logger: record formatting failed\n";
        std::fwrite(message.data(), 1, message.size(), stderr);
    }
}

void Logger::Impl::setLevel(LogLevel::Level level) noexcept
{
    m_level.store(level, std::memory_order_release);
}

LogLevel::Level Logger::Impl::getLevel() const noexcept
{
    return m_level.load(std::memory_order_acquire);
}

std::string_view Logger::Impl::getName() const noexcept
{
    return m_name;
}

void Logger::Impl::setFormatter(std::shared_ptr<const detail::Formatter> formatter)
{
    LOGGER_ASSERT_RETNONE2(formatter != nullptr, "logger formatter cannot be null");
    std::unique_lock<std::shared_mutex> lock(m_mutex); // 写操作，独占锁
    m_formatter = std::move(formatter);
}

std::shared_ptr<const detail::Formatter> Logger::Impl::getFormatter() const noexcept
{
    std::shared_lock<std::shared_mutex> lock(m_mutex); // 读操作，共享锁
    return m_formatter;
}

void Logger::Impl::addAppender(AppenderPtr appender)
{
    if(appender == nullptr)
    {
        return;
    }
    std::unique_lock<std::shared_mutex> lock(m_mutex);
    m_appenders.push_back(std::move(appender));
    m_hasAppenders.store(true, std::memory_order_release);
}

void Logger::Impl::removeAppender(const AppenderPtr& appender)
{
    std::unique_lock<std::shared_mutex> lock(m_mutex);
    std::erase(m_appenders, appender);
    m_hasAppenders.store(!m_appenders.empty(), std::memory_order_release);
}

void Logger::Impl::clearAppenders()
{
    std::unique_lock<std::shared_mutex> lock(m_mutex);
    m_appenders.clear();
    m_hasAppenders.store(false, std::memory_order_release);
}

void Logger::Impl::flush()
{
    std::shared_lock<std::shared_mutex> lock(m_mutex);
    if(m_appenders.empty())
    {
        lock.unlock();
        if(m_root != nullptr)
        {
            m_root->flush();
        }
        return;
    }

    for(const AppenderPtr& appender : m_appenders)
    {
        appender->flush();
    }
}

void Logger::Impl::sync()
{
    std::shared_lock<std::shared_mutex> lock(m_mutex);
    if(m_appenders.empty())
    {
        lock.unlock();
        if(m_root != nullptr)
        {
            m_root->sync();
        }
        return;
    }

    for(const AppenderPtr& appender : m_appenders)
    {
        appender->sync();
    }
}

void Logger::Impl::setRoot(const LoggerPtr& root) noexcept
{
    m_root = root;
}

void detail::LoggerAccess::Submit(Logger& logger, const LogRecordView& record) noexcept
{
    logger.m_impl->submit(record);
}

void detail::LoggerAccess::SetRoot(Logger& logger, const LoggerPtr& root) noexcept
{
    logger.m_impl->setRoot(root);
}

// 管理 logger 
// 可以实现一个logger共多个文件使用
// 否则多个文件创建出来的logger即使名字一样，但仍仍是不同的对象

// 便于多线程创建同一个logger
class LoggerManager final
{
public:
    LoggerManager()
        : m_root(std::make_shared<Logger>("root"))
    {
        m_root->addAppender(MakeStdoutAppender());
        m_loggers.emplace("root", m_root);
        // emplace 直接在 m_loggers容器里面构造，省去一次拷贝/构造
        // operator[] 会先默认构造一个空值（LoggerPtr{}），再赋值；多一步默认构造 + 赋值
        // insert(std::make_pair(...))：先创建一个临时 pair，再拷贝/移动进 map → 多一个对象。
    }

    [[nodiscard]] LoggerPtr getRoot() const noexcept
    {
        return m_root;
    }


    // 创建 logger
    [[nodiscard]] LoggerPtr getLogger(std::string_view name)
    {
        if(name.empty())
        {
            return nullptr;
        }

        std::lock_guard<std::mutex> lock(m_mutex);
        const auto iterator = m_loggers.find(std::string(name));
        // std::unordered_map 在 C++20 里不支持直接用 string_view
        // 做异构查找（有序 map 可以），所以这里必须构造临时的 std::string。
        // 这是标准库的限制
        // string_view 不能隐式转成 string（string 的构造函数是 explicit）
        // std::string → std::string_view 是隐式转换。
        // 但反过来不行（string_view → string 必须显式）。
        if(iterator != m_loggers.end())
        {
            return iterator->second;
        }

        auto logger = std::make_shared<Logger>(std::string(name));
        detail::LoggerAccess::SetRoot(*logger, m_root);
        // SetRoot 的签名是 Logger& logger，所以我们要传一个 logger
        // logger 是一个 shared_ptr，所以这里要解引用
        m_loggers.emplace(logger->getName(), logger);
        return logger;
    }

private:
    mutable std::mutex m_mutex;
    std::unordered_map<std::string, LoggerPtr> m_loggers;
    LoggerPtr m_root;
};

LoggerManager& GetLoggerManager()
{
    static LoggerManager mgr;
    return mgr;
}

LoggerPtr GetRootLogger()
{
    return GetLoggerManager().getRoot();
}

LoggerPtr GetLogger(std::string_view name)
{
    return GetLoggerManager().getLogger(name);
}

} // namespace logger
