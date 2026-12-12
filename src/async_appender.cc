// 异步 Appender 的生命周期、TLS 注册表、控制路径（flush/sync/唤醒）与对外工厂函数。
// 生产端热路径见 async_appender_producer.cc，后台消费线程见 async_appender_worker.cc。
#include "async_appender.h"

#include <stdexcept> // std::invalid_argument
#include <utility>   // std::move

namespace logger {

namespace detail {

namespace {

[[nodiscard]] u64 NextAsyncInstanceId() noexcept
{
    static std::atomic<u64> counter{1};
    return counter.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

// ============================================================================
// 1. ThreadRingRegistry 实现（生产线程 TLS 路由表）
// ============================================================================

ThreadRingRegistry::~ThreadRingRegistry()
{
    // 业务线程退出时通过 weak_ptr.lock() 安全检查 RingSlot 是否仍存活；
    // 若仍存活则标记 retired，交由后台线程排空残余日志后销毁。
    for(const ThreadRingEntry& entry : m_entries)
    {
        if(auto slot = entry.weak_slot.lock())
        {
            slot->retired.store(true, std::memory_order_release);
        }
    }
}

RingSlot* ThreadRingRegistry::find(u64 instance_id) const noexcept
{
    for(const ThreadRingEntry& entry : m_entries)
    {
        if(entry.instance_id == instance_id)
        {
            return entry.raw_slot;
        }
    }
    return nullptr;
}

void ThreadRingRegistry::add(u64 instance_id, const std::shared_ptr<RingSlot>& slot)
{
    // 顺手清理对应 Appender 已销毁（expired）的旧条目，防止常驻线程 vector 膨胀
    std::erase_if(m_entries, [](const ThreadRingEntry& entry) {
        return entry.weak_slot.expired();
    });
    m_entries.push_back(ThreadRingEntry{instance_id, slot.get(), slot});
}

// ============================================================================
// 2. AsyncAppenderImpl 构造 / 析构与控制路径
// ============================================================================

AsyncAppenderImpl::AsyncAppenderImpl(AppenderPtr target, AsyncAppenderOptions options)
    : m_target(std::move(target))
    , m_options(options)
    , m_instanceId(NextAsyncInstanceId())
{
    if(m_target == nullptr)
    {
        throw std::invalid_argument("async appender target cannot be null");
    }
    m_worker = std::thread(&AsyncAppenderImpl::workerLoop, this);
}

// 结束步骤
// 第 1 步：业务线程结束并 join()
// 第 2 步：（可选）主动调 sync() 落盘
//  第 3 步：触发 ~AsyncAppenderImpl()
// m_stopping 置为 true
// 发停机信号 + 叫醒后台线程
// 等待后台线程收尾（m_worker.join()）
// 后台线程做最终排空 + 刷盘退出
// 释放内存与关闭文件

AsyncAppenderImpl::~AsyncAppenderImpl()
{
    {
        std::lock_guard<std::mutex> lock(m_wakeupMutex);
        m_stopping.store(true, std::memory_order_release);
        m_wakeRequested = true;
    }
    m_wakeupCv.notify_one();
    m_spaceCv.notify_all();
    if(m_worker.joinable())
    {
        m_worker.join();
    }
}

std::size_t AsyncAppenderImpl::getActiveRingCount() noexcept
{
    std::lock_guard<std::mutex> lock(m_ringsMutex);
    return m_rings.size();
}

void AsyncAppenderImpl::wakeWorker()
{
    {
        std::lock_guard<std::mutex> lock(m_wakeupMutex);
        m_wakeRequested = true;
    }
    m_wakeupCv.notify_one();
}

void AsyncAppenderImpl::waitUntilFlushed(bool do_sync)
{
    u64 ticket = 0;
    {
        std::lock_guard<std::mutex> lock(m_flushMutex);
        ticket = m_flushRequestSeq.load(std::memory_order_relaxed) + 1;
        if(do_sync)
        {
            m_syncTargetSeq = ticket; 
        }
        m_flushRequestSeq.store(ticket, std::memory_order_release);
    }

    wakeWorker();

    std::unique_lock<std::mutex> lock(m_flushMutex);
    m_flushDoneCv.wait(lock, [this, ticket] {
        return m_flushCompletedSeq >= ticket;
    });
}

} // namespace detail

// ============================================================================
// 3. 对外工厂函数
// ============================================================================

AppenderPtr MakeAsyncAppender(AppenderPtr target, AsyncAppenderOptions options)
{
    return AppenderPtr(new Appender(std::make_unique<detail::AsyncAppenderImpl>(std::move(target), options)));
}

} // namespace logger
