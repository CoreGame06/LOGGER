#include <memory>
#include <new>
#include <ostream>

#include <logger/log.h>
#include "utils/system_utils.h"
#include <logger/thread_utils.h>

#include "buffer.h"
#include <logger/buffer_config.h>
#include "logger_impl.h"
#include "log_record.h"

namespace logger::detail {

struct LogLine::Impl final
{
    Impl(Logger& logger, LogLevel::Level level, u32 line, std::string_view file_name)
        : m_logger(logger)
        , m_level(level)
        , m_line(line)
        , m_fileName(file_name)
        , m_timestamp(std::chrono::system_clock::now())
        , m_elapsed(GetElapsedTime())
        , m_threadId(GetThreadId())
        , m_threadName(GetThreadName())
        , m_streamBuffer(m_inlineBuffer)
        , m_stream(&m_streamBuffer)
    {}

    [[nodiscard]] LogRecordView getRecord() const noexcept
    {
        return {
            m_level,
            m_logger.getName(),
            m_inlineBuffer.view(),
            m_timestamp,
            m_elapsed,
            m_threadId,
            m_threadName,
            m_fileName,
            m_line,
        };
    }

    Logger& m_logger;
    LogLevel::Level m_level;
    u32 m_line = 0;
    std::string_view m_fileName;
    std::chrono::system_clock::time_point m_timestamp;
    std::chrono::steady_clock::duration m_elapsed;
    u64 m_threadId = 0;
    std::string_view m_threadName;
    InlineBuffer<LOG_MESSAGE_INLINE_CAPACITY> m_inlineBuffer;
    SmallStreamBuffer<LOG_MESSAGE_INLINE_CAPACITY> m_streamBuffer;
    std::ostream m_stream;
    // m_stream  ──写──▶  m_streamBuffer  ──append──▶  m_inlineBuffer
    // (格式化)            (搬运/适配)                  (真正存字节)
    //
    // std::ostream 不认识 InlineBuffer，只认识 std::streambuf。
    // streambuf 就是两者之间的翻译器。
    //
    // std::ostream m_stream —— 你用的接口
};

LogLine::LogLine(Logger& logger, LogLevel::Level level, u32 line, std::string_view file_name)
{
    static_assert(sizeof(Impl) <= LOG_LINE_IMPL_SIZE, "LogLine inline implementation storage is too small");
    static_assert(alignof(Impl) <= alignof(std::max_align_t), "LogLine implementation requires excessive alignment");
    // alignof(T) 算的是“这个类型要求地址是几的倍数”
    // 未对齐访问的后果：
    // x86 上可能只是变慢，但 SSE/AVX 的对齐加载指令（如 movaps）会直接崩溃。
    // ARM 等平台上可能触发总线错误（bus error）或性能惩罚。
    // 编译器会假定对象地址满足 alignof，据此做优化，违反假设会产生难以排查的错误。
    std::construct_at(reinterpret_cast<Impl*>(m_implStorage), logger, level, line, file_name);
}

LogLine::Impl& LogLine::getImpl() noexcept
{
    // std::launder(reinterpret_cast<Impl*>(m_implStorage)) 是地址
    // *地址，取这个对象，以引用形式返回
    return *std::launder(reinterpret_cast<Impl*>(m_implStorage));
    // launder 负责让编译器承认“这块字节数组里真的有一个 Impl”。
    // 否则编译器看到的声明仍然是 std::byte[1024]，即使我们之前
    // construct_at(reinterpret_cast<Impl*>(m_implStorage)) 过。
}

LogLine::~LogLine() noexcept
{
    Impl& impl = getImpl();
    LoggerAccess::Submit(impl.m_logger, impl.getRecord());
    std::destroy_at(&impl); // 手动调用 impl 的析构函数

    // 因为 Impl 不是 LogLine 的普通成员。LogLine 里只有：
    // std::byte m_implStorage[1024];   一块字节
    // 编译器眼里，LogLine 只包含一个字节数组。数组里的东西不是它的成员，
    // 所以 LogLine 析构时不会自动调用 Impl 的析构函数。
    // 你是用 construct_at 手动“盖的房子”，就得手动“拆”。
    // delete p            调析构 + 释放内存
    // std::destroy_at(p)  只调析构，内存不动
    // 内存是 LogLine 的，由 LogLine 的析构函数释放
}

std::ostream& LogLine::stream() noexcept
{
    return getImpl().m_stream;
}

} // namespace logger::detail
