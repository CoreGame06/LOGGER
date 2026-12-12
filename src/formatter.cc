#include "formatter.h"

#include <array>
#include <charconv>
#include <ctime>
#include <stdexcept>
#include <unordered_map>

#include <logger/types.h>
#include "detail/assert.h"

namespace logger::detail {

constexpr std::string_view DEFAULT_DATE_FORMAT = "%Y-%m-%d %H:%M:%S";

Formatter::Formatter(std::string_view pattern)
    : m_pattern(pattern)
{
    if(parse() != 0)
    {
        throw std::invalid_argument("invalid logger format pattern");
    }
}

void Formatter::format(const LogRecordView& record, FormattedRecordBuffer& output) const 
{
    for(const auto& item : m_items)
    {
        item->format(record, output);
    }
}

// 这里仍然用栈，避免在堆上分配内存
// 所以我们自己写函数，而不是用 to_string
// 将数字变为字符串
template <typename T> // 模板，对于 int u64都可以使用
void AppendInteger(FormattedRecordBuffer& output, T value) 
{
    std::array<char, 24> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value); // 基本上不会失败，转失败了也没关系
    LOGGER_ASSERT_RETNONE2(result.ec == std::errc(), "trans " << value << " to chars failed.");
    output.append(buffer.data(), static_cast<std::size_t>(result.ptr - buffer.data()));
}

// 固定文本
class LiteralFormatItem final : public Formatter::FormatItem
{
public:
    explicit LiteralFormatItem(std::string value)
        : m_value(std::move(value))
    {}
    void format(const LogRecordView&, FormattedRecordBuffer& output) const  override
    {
        output.append(m_value);
    }

private:
    std::string m_value;
};

class MessageFormatItem final : public Formatter::FormatItem
{
public:
    void format(const LogRecordView& record, FormattedRecordBuffer& output) const  override
    {
        output.append(record.m_message);
    }
};

class LevelFormatItem final : public Formatter::FormatItem
{
public:
    void format(const LogRecordView& record, FormattedRecordBuffer& output) const  override
    {
        output.append(LogLevel::ToString(record.m_level));
    }
};

// 起服到现在过了多久
class ElapsedFormatItem final : public Formatter::FormatItem
{
public:
    void format(const LogRecordView& record, FormattedRecordBuffer& output) const  override
    {
        AppendInteger(output, std::chrono::duration_cast<std::chrono::milliseconds>(record.m_elapsed).count());
    }
};

class LoggerNameFormatItem final : public Formatter::FormatItem
{
public:
    void format(const LogRecordView& record, FormattedRecordBuffer& output) const  override
    {
        output.append(record.m_loggerName);
    }
};

class ThreadIdFormatItem final : public Formatter::FormatItem
{
public:
    void format(const LogRecordView& record, FormattedRecordBuffer& output) const  override
    {
        AppendInteger(output, record.m_threadId);
    }
};

class NewLineFormatItem final : public Formatter::FormatItem
{
public:
    void format(const LogRecordView&, FormattedRecordBuffer& output) const  override
    {
        output.append('\n');
    }
};

// %d{%Y-%m-%d %H:%M:%S}   →   2026-10-15 12:34:56
class DateTimeFormatItem final : public Formatter::FormatItem
{
public:
    // explicit 禁止用这个构造函数把"别的值"隐式地转换成 DateTimeFormatItem 对象
    // 但我们可以传入 string ，这样隐式转换为 string_view
    explicit DateTimeFormatItem(std::string_view format)
        : m_format(format.empty() ? DEFAULT_DATE_FORMAT : format)
    {}
    void format(const LogRecordView& record, FormattedRecordBuffer& output) const override
    {
        // 每条日志都调用 localtime_r，在高频日志场景下开销很可观。
        // 这里按线程缓存"同一秒 + 同一格式"的结果，只有秒数变化时才重新转换。
        // 对慢函数用缓存

        // 线程不共享数据，实现无锁并发
        static thread_local time_t last_second = 0;
        static thread_local std::string cached_format;
        static thread_local std::string cached_date_time;

        const auto duration = record.m_timestamp.time_since_epoch();
        const time_t current_second =
            static_cast<time_t>(std::chrono::duration_cast<std::chrono::seconds>(duration).count());

        if(current_second != last_second || cached_format != m_format)
        {
            std::tm buffer{};
            const std::tm* result = localtime_r(&current_second, &buffer);
            LOGGER_ASSERT_RETNONE2(result != nullptr, "failed to convert log time to local time");
            // 时间格式串由使用者提供，长度不可控；用足够大的栈缓冲区，
            // 并允许 strftime 在极端情况下失败。
            std::array<char, 128> date_time{};
            const std::size_t size = std::strftime(date_time.data(), date_time.size(), m_format.c_str(), &buffer);
            LOGGER_ASSERT_RETNONE2(size != 0, "failed to format log time");

            cached_date_time.assign(date_time.data(), size);
            cached_format = m_format;
            last_second = current_second;
        }

        output.append(cached_date_time);
    }

private:
    std::string m_format;
};

// %u 输出微秒格式
class MicrosecondsFormatItem final : public Formatter::FormatItem
{
public:
    void format(const LogRecordView& record, FormattedRecordBuffer& output) const override
    {
        const auto total_microseconds = std::chrono::duration_cast<std::chrono::microseconds>(record.m_timestamp.time_since_epoch()).count();
        s64 microseconds = total_microseconds % 1'000'000; // 取微秒部分
        if(microseconds < 0)
        {
            microseconds += 1'000'000; // 处理1970年之前的时间
        }

        // 秒内微秒必须补齐成固定六位，否则 12:00:00.1234 这样的时间戳无法解析，也无法按字典序排序。
        std::array<char, MICROSECONDS_WIDTH> digits{};
        auto remaining = static_cast<u32>(microseconds);
        // 手写转换替代标准库，性能更好
        for(std::size_t index = digits.size(); index-- > 0;)
        {
            digits[index] = static_cast<char>('0' + remaining % 10);
            remaining /= 10;
        }
        output.append(digits.data(), digits.size());
    }

private:
    static constexpr std::size_t MICROSECONDS_WIDTH = 6;
};

// 以上两个全程零堆内存分配

class FileNameFormatItem final : public Formatter::FormatItem
{
public:
    void format(const LogRecordView& record, FormattedRecordBuffer& output) const  override
    {
        output.append(record.m_fileName);
    }
};

class LineFormatItem final : public Formatter::FormatItem
{
public:
    void format(const LogRecordView& record, FormattedRecordBuffer& output) const override
    {
        AppendInteger(output, record.m_line);
    }
};

class TabFormatItem final : public Formatter::FormatItem
{
public:
    void format(const LogRecordView&, FormattedRecordBuffer& output) const  override
    {
        output.append('\t');
    }
};

class ThreadNameFormatItem final : public Formatter::FormatItem
{
public:
    void format(const LogRecordView& record, FormattedRecordBuffer& output) const  override
    {
        output.append(record.m_threadName);
    }
};

using FormatItemFactory = std::unique_ptr<Formatter::FormatItem> (*)(std::string_view);
// 用函数指针表达这个函数
/*
    std::unique_ptr<Formatter::FormatItem> func(std::string_view str)
*/

// FormatItemFactory 是一个接收 string_view
// 返回 unique_ptr<Formatter::FormatItem> 的函数指针
// 给"这一类创建函数"提供一个统一的类型，目的是让它们能被统一地存放、传递、调用。

// 给定一个类名，有参数/无参数创建该对象的工厂函数
// 输入一个 FormatItem 子类名，输出一个符合 FormatItemFactory 类型的创建函数
// 创建函数 = 一个"工作内容就是 new 一个对象并返回"的函数
// 第 1 步：输入类名 → 得到一个函数
// 第 2 步：调用那个函数 → 得到指向该类对象的智能指针
template <typename Item>
[[nodiscard]] std::unique_ptr<Formatter::FormatItem> CreateSimpleFormatItem(std::string_view)
{
    return std::make_unique<Item>();
}

template <typename Item>
[[nodiscard]] std::unique_ptr<Formatter::FormatItem> CreateConfiguredFormatItem(std::string_view format)
{
    return std::make_unique<Item>(format);
}

[[nodiscard]] const std::unordered_map<char, FormatItemFactory>& GetFormatItemFactories()
{
    static const std::unordered_map<char, FormatItemFactory> FORMAT_ITEM_FACTORIES{
        {'m', &CreateSimpleFormatItem<MessageFormatItem>},          // 日志内容
        {'p', &CreateSimpleFormatItem<LevelFormatItem>},            // LogLevel
        {'r', &CreateSimpleFormatItem<ElapsedFormatItem>},          // 起服已过时间
        {'c', &CreateSimpleFormatItem<LoggerNameFormatItem>},       // 日志器名称
        {'t', &CreateSimpleFormatItem<ThreadIdFormatItem>},         // 线程id
        {'n', &CreateSimpleFormatItem<NewLineFormatItem>},          // 换行
        {'d', &CreateConfiguredFormatItem<DateTimeFormatItem>},     // datetime
        {'u', &CreateSimpleFormatItem<MicrosecondsFormatItem>},     // 毫秒数
        {'f', &CreateSimpleFormatItem<FileNameFormatItem>},         // 文件名
        {'l', &CreateSimpleFormatItem<LineFormatItem>},             // 行号
        {'T', &CreateSimpleFormatItem<TabFormatItem>},              // 制表符
        {'N', &CreateSimpleFormatItem<ThreadNameFormatItem>},       // 大N线程名
    };
    return FORMAT_ITEM_FACTORIES;
}

// 'm' 进来，MessageFormatItem 对象出去；'d' 进来，DateTimeFormatItem 对象出去
// 使用上面那个表
[[nodiscard]] std::unique_ptr<Formatter::FormatItem> CreateFormatItem(char directive, std::string_view format)
{
    const auto& factories = GetFormatItemFactories();
    const auto it = factories.find(directive);
    // 未知指令返回 nullptr，由 parse() 统一报告格式错误。
    if(it == factories.end())
    {
        return nullptr;
    } 
    return it->second(format); // 取出工厂函数并调用
}

void Formatter::addLiteral(std::string& literal)
{
    if(literal.empty())
    {
        return;
    }
    m_items.push_back(std::make_unique<LiteralFormatItem>(std::move(literal)));
    literal.clear();
}

// %d{%Y-%m-%d %H:%M:%S}.%u%Tthread=%t%T[%p]%T%f:%l%T%m%n
int Formatter::parse()
{
    std::string literal;
    for(std::size_t index = 0; index < m_pattern.size(); ++index)
    {
        if(m_pattern[index] != '%')
        {
            literal.push_back(m_pattern[index]);
            continue;
        }
        if(index + 1 >= m_pattern.size())
        {
            return -1; // 以 '%' 结尾，指令不完整
        }
        // 走到这一步说明此时是 %
        const char directive = m_pattern[++index];
        if(directive == '%')
        {   
            // 转义
            literal.push_back('%');
            continue;
        }
        // 这里说明不是 %%，先处理之前积攒的literal 字符
        addLiteral(literal);
        std::string_view item_format;
        // 检查存在{}的情况
        if(index + 1 < m_pattern.size() && m_pattern[index + 1] == '{')
        {
            const std::size_t closing_brace = m_pattern.find('}', index + 2);
            if(closing_brace == std::string::npos || closing_brace == (index + 2))
            {
                return -2; // 花括号未闭合，或 {} 内为空
            }
            item_format = std::string_view(m_pattern).substr(index + 2, closing_brace - index - 2);
            index = closing_brace;
        }
        m_items.push_back(CreateFormatItem(directive, item_format));
    }
    // 处理末尾字符
    addLiteral(literal);
    // 检查有没有 nullptr（未知格式指令会返回 nullptr）
    for(const auto& item : m_items)
    {
        if(item == nullptr)
        {
            return -3;
        }
    }

    return 0;
}

} // namespace logger::detail