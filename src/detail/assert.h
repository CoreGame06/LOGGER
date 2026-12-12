#ifndef LOGGER_SRC_DETAIL_ASSERT_H
#define LOGGER_SRC_DETAIL_ASSERT_H

// 日志库内部使用的断言宏。
// Debug 构建下打印位置并终止，Release 构建下打印位置并返回。
//
// 这些宏只在库内部使用，不放进公共头文件，避免污染使用者的命名空间。

#include <cassert>
#include <iostream>

#define LOGGER_ASSERT2(x, w)                                                 \
    if (!(x)) [[unlikely]]                                                   \
    {                                                                        \
        std::cerr << __FILE__ << ":" << __LINE__ << " Assert " << #x        \
                  << " failed. [" << w << "].\nStacktrace: to do \n";        \
        assert(x);                                                           \
    }

#define LOGGER_ASSERT_RETNONE2(x, info)       \
    do                                        \
    {                                         \
        if (x) [[likely]] break;              \
        LOGGER_ASSERT2(x, info);              \
        return;                               \
    } while (0)

#endif // LOGGER_SRC_DETAIL_ASSERT_H
