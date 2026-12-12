#ifndef LOGGER_SRC_FORMATTER_H
#define LOGGER_SRC_FORMATTER_H

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "buffer.h"  // 内部用""
#include <logger/buffer_config.h> // 暴露的用 <>
#include "log_record.h"

namespace logger::detail {

using FormattedRecordBuffer = InlineBuffer<FORMATTED_RECORD_INLINE_CAPACITY>;
// 日志是高频小数据场景，栈分配远比堆快，且不会频繁触发 malloc。

class Formatter final
{
public:
    class FormatItem
    {
    public:

        // FormatItem 有纯虚函数（= 0），它是抽象类，不能实例化。
        virtual ~FormatItem() = default;  // 编译器自动生成默认析构函数销毁内部成员变量
        // 虚函数的目的，是让基类指针或引用调用函数时，能够根据对象的实际类型，执行对应的派生类实现，从而实现运行时多态
        virtual void format(const LogRecordView& record, FormattedRecordBuffer& output) const = 0;
    };

    explicit Formatter(std::string_view pattern);
    // format 会依次调用 FormatItem 的 format
    void format(const LogRecordView& record, FormattedRecordBuffer& output) const;

    [[nodiscard]] const std::string& getPattern() const noexcept { return m_pattern; }

private:
    int parse(); // 这里用int 定义错误码，实际上可以用 enum class 来定义错误码
    void addLiteral(std::string& literal);

private:
    std::string m_pattern; // Formatter 的用法是：构造一次，然后给成千上万条日志反复用，所以需要存string
    std::vector<std::unique_ptr<FormatItem>> m_items;
    // 每次我们创建一个子类，都会先创建一个基类，然后再是子类的部分
    // 所以我们析构的时候，我们要先析构子类，然后才是基类
    // 我们需要注明基类是一个虚函数virtual ~FormatItem(),这样编译器才知道
    // 先顺着虚函数表（vtable），去找到它真实子类的析构函数，先执行子类的析构，再执行基类的析构
    // 没有注明 virtual的话，编译器会直接析构基类，子类就会悬空，产生未定义行为
};

} // namespace logger::detail

#endif // LOGGER_SRC_FORMATTER_H