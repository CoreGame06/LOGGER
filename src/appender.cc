#include "appender_impl.h"

#include <cerrno>
#include <cstdio>
#include <iostream>
#include <stdexcept> // invalid_argument
#include <system_error>
#include <utility> //move

#include <logger/types.h>

#include <unistd.h>

namespace logger {

Appender::Appender(std::unique_ptr<Impl> impl) noexcept
    : m_impl(std::move(impl))
{}

void Appender::setLevel(LogLevel::Level level) noexcept
{
    m_impl->setLevel(level);
}

LogLevel::Level Appender::getLevel() const noexcept
{
    return m_impl->getLevel();
}

void Appender::flush()
{
    m_impl->flush();
}

void Appender::sync()
{
    m_impl->sync();
}

void Appender::Impl::append(LogLevel::Level level, std::string_view formatted_record) noexcept
{
    if(static_cast<u8>(level) < static_cast<u8>(getLevel()))
    {
        return;
    }

    // std::mutex::lock()函数，在极端情况下会抛出std::system_error异常, lock_guard的构造函数也不是noexcept的
    // FATAL 通常意味着程序马上就要崩/退出了。
    // 如果还留在内存缓冲里，程序一挂这条关键日志就丢了。所以必须马上刷出去。
    try
    {
        // std::lock_guard<std::mutex> lock(m_mutex);
        // writeUnlocked(formatted_record);
        // if(level == LogLevel::Level::LOG_LV_FATAL)
        // {
        //     flushUnlocked();
        // }
        doAppend(level,formatted_record);
    }
    
    // 函数标了 noexcept。而 std::mutex::lock()
    // 在极端情况下(死锁检测、锁未初始化)会抛 std::system_error（lock_guard 构造也不是 noexcept）。
    // 一旦异常从 noexcept 函数逃出去，程序会直接 std::terminate 崩掉。
    // 所以在函数内部自己把异常吞掉，才是安全的
    catch(...)
    {
        constexpr std::string_view message = "logger: appender operation failed\n";
        std::fwrite(message.data(), 1, message.size(), stderr);
    }
}

void Appender::Impl::doAppend(LogLevel::Level level, std::string_view formatted_record)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    writeUnlocked(formatted_record);
    if(level == LogLevel::Level::LOG_LV_FATAL)
    {
        flushUnlocked();
    }
}

void Appender::Impl::writeBatch(std::string_view first_chunk,std::string_view second_chunk) noexcept
{
    try
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(!first_chunk.empty())
            writeUnlocked(first_chunk);

        if(!second_chunk.empty())
            writeUnlocked(second_chunk);
    }
    catch(...)
    {
        constexpr std::string_view message = "logger: appender batch write failed\n";
        std::fwrite(message.data(), 1, message.size(), stderr);
    }
    
}


void Appender::Impl::setLevel(LogLevel::Level level) noexcept
{
    // 前面的读写不许排到我后面；并"放出"给 acquire 接
    m_level.store(level, std::memory_order_release);
}

LogLevel::Level Appender::Impl::getLevel() const noexcept
{
    // 后面的读写不许排到我前面；且能"接住"release 放出的东西
    return m_level.load(std::memory_order_acquire);
}

// flush接口，把数据从程序的内存刷到操作系统缓冲区
void Appender::Impl::flush()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    flushUnlocked();
}

// sync接口，把数据从操作系统的缓冲区刷到IO缓冲区
void Appender::Impl::sync()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    syncUnlocked();
}

class StdoutAppenderImpl final : public Appender::Impl
{
protected:
    void writeUnlocked(std::string_view formatted_record) noexcept override
    {
        std::cout.write(formatted_record.data(), static_cast<std::streamsize>(formatted_record.size()));
    }

    void flushUnlocked() noexcept override
    {
        std::cout.flush();
    }

    void syncUnlocked() noexcept override
    { // 这个类负责"冲到屏幕"，那"磁盘"这一级对它就不存在
        flushUnlocked();
    }
};

class FileAppenderImpl final : public Appender::Impl
{
public:
    explicit FileAppenderImpl(const std::string& file_name)
    {
        if(file_name.empty())
        {
            throw std::invalid_argument("logger file name cannot be empty");
        }
        m_file = std::fopen(file_name.c_str(), "ab");
        if(m_file == nullptr)
        {
            throw std::system_error(errno, std::generic_category(), "failed to open logger file: " + file_name);
        }
        (void) std::setvbuf(m_file,nullptr,_IOFBF,64*1024);
        // 64Kib 满后 自动刷入os缓冲区
    }

    ~FileAppenderImpl() override
    {
        if(m_file != nullptr)
        {
            std::fflush(m_file);
            std::fclose(m_file);
        }
    }

private:
    void writeUnlocked(std::string_view formatted_record) noexcept override
    {
        std::fwrite(formatted_record.data(), 1, formatted_record.size(), m_file);
    }

    void flushUnlocked() noexcept override
    {
        std::fflush(m_file);
    }

    void syncUnlocked() noexcept override
    {
        flushUnlocked();
        ::fdatasync(::fileno(m_file));
    }

    std::FILE* m_file = nullptr;
};

AppenderPtr MakeStdoutAppender()
{
    return AppenderPtr(new Appender(std::make_unique<StdoutAppenderImpl>()));
}

AppenderPtr MakeFileAppender(std::string file_name)
{
    return AppenderPtr(new Appender(std::make_unique<FileAppenderImpl>(file_name)));
    // new X 返回一个裸指针 X*
    // std::make_unique<FileAppenderImpl>(file_name)
    // - 它内部帮你做了：new FileAppenderImpl(file_name)（造一个实现对象）；
    // - 然后把这个裸指针包成 unique_ptr 返回。
    // - 返回类型：std::unique_ptr<FileAppenderImpl>（一个临时对象，拥有那个实现对象）。
    //
    // new Appender 返回类型：Appender*裸指针
    // Appender的构造函数用unique
    // AppenderPtr(raw_ptr) 调用 shared_ptr 的构造函数——它接收一个裸指针，
    // 并接管它的所有权（以后 shared_ptr 负责 delete 它）。


    // 这里不可以用 
    //return std::make_shared<Appender>(std::make_unique<FileAppenderImpl>(file_name)
    // 因为 Appender的构造函数时私有的，不可以用make_shared的
}

void detail::AppenderAccess::Append(const AppenderPtr& appender, LogLevel::Level level, std::string_view formatted_record) noexcept
{
    if(appender != nullptr)
    {
        appender->m_impl->append(level, formatted_record);
    }
}

void detail::AppenderAccess::WriteBatch(const AppenderPtr& appender,
    std::string_view first_chunk,std::string_view second_chunk) noexcept
{
    if(appender != nullptr)
    {
        appender->m_impl->writeBatch(first_chunk, second_chunk);
    }
}

std::size_t detail::AppenderAccess::GetDroppedCount(const AppenderPtr& appender) noexcept
{
    return appender == nullptr ? 0 :
    appender->m_impl->getDroppedCount();
}

std::size_t detail::AppenderAccess::GetActiveRingCount(const AppenderPtr& appender) noexcept
{
    return appender == nullptr ? 0 : appender->m_impl->getActiveRingCount();
}

void detail::AppenderAccess::PrewarmCurrentThread(const AppenderPtr& appender)
{
    if(appender != nullptr)
    {
        appender->m_impl->prewarmCurrentThread();
    }
}

std::size_t GetAsyncDroppedCount(const AppenderPtr& appender) noexcept
{
    return detail::AppenderAccess::GetDroppedCount(appender);
}

void PrewarmAsyncAppender(const AppenderPtr& appender)
{
    detail::AppenderAccess::PrewarmCurrentThread(appender);
}

} // namespace logger
