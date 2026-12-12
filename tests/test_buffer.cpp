// 这些测试直接覆盖 src/ 下的内部缓冲区实现。
#include <cstddef>
#include <ostream>
#include <string>
#include <string_view>

#include "buffer.h"
#include "logger/buffer_config.h"

#include "test_support.h"

namespace {

using MessageBuffer = logger::detail::InlineBuffer<logger::detail::LOG_MESSAGE_INLINE_CAPACITY>;
using MessageStreamBuffer = logger::detail::SmallStreamBuffer<logger::detail::LOG_MESSAGE_INLINE_CAPACITY>;

} // namespace

int main()
{
    // 空缓冲区。
    {
        MessageBuffer buffer;
        CHECK(buffer.size() == 0);
        CHECK(buffer.view().empty());
    }

    // 小消息走栈内联存储。
    {
        MessageBuffer buffer;
        buffer.append("hello");
        buffer.append(' ');
        buffer.append(std::string_view{"world"});
        CHECK_EQ(buffer.view(), std::string_view{"hello world"});
        CHECK_EQ(buffer.size(), std::string_view{"hello world"}.size());
    }

    // 恰好填满内联区。
    {
        MessageBuffer buffer;
        const std::string message(logger::detail::LOG_MESSAGE_INLINE_CAPACITY, 'a');
        buffer.append(message);
        CHECK_EQ(buffer.view(), message);
    }

    // 超过内联区后切换到堆存储，并且已有内容不能丢。
    {
        MessageBuffer buffer;
        buffer.append("prefix:");
        const std::string large(4096, 'x');
        buffer.append(large);
        CHECK_EQ(buffer.size(), 7 + large.size());
        CHECK_EQ(buffer.view().substr(0, 7), std::string_view{"prefix:"});
        CHECK_EQ(buffer.view().substr(7), large);
    }

    // 分多次写入、跨越内联区边界。
    {
        MessageBuffer buffer;
        for(int index = 0; index < 100; ++index)
        {
            buffer.append('a');
        }
        CHECK_EQ(buffer.view(), std::string(100, 'a'));
        buffer.append(std::string(100, 'b'));
        CHECK_EQ(buffer.view(), std::string(100, 'a') + std::string(100, 'b'));
        CHECK_EQ(buffer.view().size(), std::size_t{200});
    }

    // 通过 std::ostream 写入，覆盖 xsputn 与 overflow 两条路径。
    {
        MessageBuffer buffer;
        MessageStreamBuffer stream_buffer(buffer);
        std::ostream stream(&stream_buffer);
        stream << "id=" << 42 << " ratio=" << 3.5;
        CHECK_EQ(buffer.view(), std::string_view{"id=42 ratio=3.5"});
    }

    // 空写入与零长度写入不应改变缓冲区。
    {
        MessageBuffer buffer;
        buffer.append("x");
        buffer.append("", 0);
        buffer.append("");
        CHECK_EQ(buffer.view(), std::string_view{"x"});
    }

    return test::Summary("test_buffer");
}
