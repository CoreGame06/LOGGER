#ifndef LOGGER_SRC_BUFFER_H
#define LOGGER_SRC_BUFFER_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <streambuf>
#include <string_view>
#include <vector>

namespace logger::detail {

// 自定义一个日志缓冲区，针对高频、小数据量的日志场景，在栈上分配日志缓冲区，遇超长日志，再在堆上分配内存
template <std::size_t INLINE_CAPACITY>
class InlineBuffer  // 一次只装一条日志
{
public:
    // 日志不是一次性写完一条的，是分批次逐步写入的
    void append(const char* data, std::size_t size)
    {
        if(size == 0)
        {
            return;
        }
        // 在栈上存储数据比在堆上存储数据更快
        // 如果日志比较少，则存放在栈上，比较多时，则存放在堆上
        if(m_overflow.empty() && m_size + size <= INLINE_CAPACITY)
        {
            std::memcpy(m_inline.data() + m_size, data, size);
            m_size += size;
            return;
        }
        
        if(m_overflow.empty())
        {
            const std::size_t required_capacity = m_size + size;
            m_overflow.reserve(std::max(INLINE_CAPACITY * 2, required_capacity));
            m_overflow.insert(m_overflow.end(), m_inline.data(), m_inline.data() + m_size);
        }
        m_overflow.insert(m_overflow.end(), data, data + size); // vector自己会扩容
        m_size = m_overflow.size();
    }
    
    void append(std::string_view value)
    {
        append(value.data(), value.size());
        // 形参是 string_view，它还能接住多种字符串类型（靠隐式转换）
        // 使得调用更加方便
        // output.append("hello");           // const char*  → string_view
        // output.append(std::string{"x"});  // std::string  → string_view
        // output.append(sv);                // string_view
    }
    
    void append(char value)
    {
        append(&value, 1);
    }
    
    // 尾部的const:在这个函数内部，不能修改对象的非 mutable 成员变量。

    // noexcept 它向编译器/调用者承诺这个函数不会抛出异常
    // 语义清晰，
    // 便于编译器优化性能
    // 对容器扩容友好，便于vector使用移动构造

    [[nodiscard]] const char* data() const noexcept
    {
        return m_overflow.empty() ? m_inline.data() : m_overflow.data();
    }
    
    [[nodiscard]] std::size_t size() const noexcept
    {
        return m_size;
    }
    
    [[nodiscard]] std::string_view view() const noexcept
    {
        return {data(), size()};
    }

private:
    std::array<char, INLINE_CAPACITY> m_inline{};
    std::vector<char> m_overflow;
    std::size_t m_size = 0;
};

// 继承std::streambuf是为了能够能够继续使用流式输入接口，兼容ostream生态

// buffer.append(...);          // 写起来麻烦
// logger << "玩家" << 10086;   // ← cout 那种写法舒服，能不能也这样？
// 让送进来的东西存入我们的栈口袋

template <std::size_t INLINE_CAPACITY>
class SmallStreamBuffer final : public std::streambuf
{
public:
    explicit SmallStreamBuffer(InlineBuffer<INLINE_CAPACITY>& buffer) noexcept
        : m_buffer(buffer)
    {
    }
    // explicit 声明禁止隐式转换，防止函数调用过程中参数歧义发生错误
    // 你可能不小心把一个 InlineBuffer 传到了某个意外接受 SmallStreamBuffer 的地方，
    // 编译器不报错，但运行时行为不符合预期

protected: // 以下函数只可以子类调用，外部使用者不可以通过定义这个类的对象调用函数
    // 把“给普通使用者调用的接口”和“给继承体系内部扩展的接口”分开。
    std::streamsize xsputn(const char* data, std::streamsize size) override
    {
        if(size <= 0)
        {
            return 0;
        }

        m_buffer.append(data, static_cast<std::size_t>(size));
        return size;
    }

    int_type overflow(int_type character) override
    {
        // overflow，除了可以接受一般字符，还可能会接收流终止符EOF
        // 如果我们遇到了EOF, 把它转成非EOF值向上报告写入成功，实际上不向Buffer里写入任何值。
        if(traits_type::eq_int_type(character, traits_type::eof()))
        {
            return traits_type::not_eof(character);
        }

        m_buffer.append(traits_type::to_char_type(character));
        return character;
    }
    
private:
    InlineBuffer<INLINE_CAPACITY>& m_buffer; // 引用我们传入的，而不是自己构造一个副本
};

} // namespace logger::detail

#endif // LOGGER_SRC_BUFFER_H