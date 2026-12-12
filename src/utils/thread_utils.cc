#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <logger/thread_utils.h>

namespace logger {

namespace { 
//里面的名字 internal linkage（内部链接）——只在这一个编译单元里可见，
//不会和其它文件的同名符号冲突

[[nodiscard]] std::string GetNativeThreadName() noexcept
{
    try
    {
        std::array<char, 16> native_name{};
        if(pthread_getname_np(pthread_self(), native_name.data(), native_name.size()) != 0)
        {
            return {};
        }
        return std::string(native_name.data());
    }
    catch(...)
    {
        return {};
    }
}

void SetNativeThreadName(std::string_view name) noexcept
{
    // Linux 的线程名最多包含 15 个有效字节，最后一个字节留给 '\0'。
    std::array<char, 16> native_name{};
    const std::size_t name_size = std::min(name.size(), native_name.size() - 1);
    std::memcpy(native_name.data(), name.data(), name_size);
    (void)pthread_setname_np(pthread_self(), native_name.data());
}

constexpr std::string_view DEFAULT_THREAD_NAME = "UNKNOWN";
thread_local std::string t_thread_name = GetNativeThreadName();

} // namespace

u64 GetThreadId() noexcept
{
    // 每个线程只在首次调用时向内核查询 ID。
    static thread_local const u64 THREAD_ID = static_cast<u64>(::syscall(SYS_gettid));
    return THREAD_ID;
}

void SetThreadName(std::string name)
{
    if(name.empty())
    {
        // 空名字表示恢复系统线程名。
        std::string native_name = GetNativeThreadName();
        t_thread_name = native_name.empty() ? std::string(DEFAULT_THREAD_NAME) : std::move(native_name);
        return;
    }
    t_thread_name = std::move(name);
    SetNativeThreadName(t_thread_name);
}

std::string_view GetThreadName() noexcept
{
    return t_thread_name;
}

} // namespace logger
