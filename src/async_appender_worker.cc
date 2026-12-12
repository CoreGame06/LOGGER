// 异步 Appender 的消费端（后台单线程）：
// 包含 CPU 绑核、线程环同步/回收、水位线快照批量排空、空间释放通知、flush 完成与休眠主循环。
#include "async_appender.h"

#include <algorithm>   // std::any_of

#include <immintrin.h> // _mm_pause()（x86 自旋退避指令）
#include <pthread.h>   // pthread_self / pthread_setaffinity_np
#include <sched.h>     // cpu_set_t / CPU_ZERO / CPU_SET / CPU_SETSIZE

namespace logger::detail {

namespace {

constexpr std::size_t WORKER_IDLE_SPIN_LIMIT = 256; // 后台空闲休眠前的短自旋次数

} // namespace

// 绑定核
void AsyncAppenderImpl::pinWorkerCpuIfConfigured() const noexcept
{
    if(m_options.worker_cpu_affinity >= 0 && m_options.worker_cpu_affinity < CPU_SETSIZE)
    {
        cpu_set_t cpuset;
        CPU_ZERO(&cpuset);
        CPU_SET(static_cast<std::size_t>(m_options.worker_cpu_affinity), &cpuset);
        (void)pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
    }
}

// 同步ring buffer快照
void AsyncAppenderImpl::syncActiveRings(WorkerContext& ctx)
{
    const u64 current_version = m_ringsVersion.load(std::memory_order_acquire);
    if(current_version == ctx.seen_rings_version)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(m_ringsMutex);
    ctx.active_rings = m_rings;
    ctx.seen_rings_version = m_ringsVersion.load(std::memory_order_relaxed);
}

// 回收 ringbuffer,生产者只声明自己不再使用 Ring后消费者负责真正的资源回收。
void AsyncAppenderImpl::reclaimRetiredRings(WorkerContext& ctx)
{
    const bool has_reclaimable = std::any_of(
        ctx.active_rings.begin(),
        ctx.active_rings.end(),
        [](const std::shared_ptr<RingSlot>& slot) {
            return slot->retired.load(std::memory_order_acquire) && slot->ring.empty();
        });
    if(!has_reclaimable)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(m_ringsMutex);
    std::erase_if(m_rings, [](const std::shared_ptr<RingSlot>& slot) {
        return slot->retired.load(std::memory_order_acquire) && slot->ring.empty();
    });
    ctx.active_rings = m_rings;
}

void AsyncAppenderImpl::notifySpaceAvailable()
{
    // 与生产端对称的全屏障：保证前面 commitRead 更新 m_readPos 对生产端可见，或此处必看到 waiting > 0
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if(m_waitingProducers.load(std::memory_order_relaxed) > 0)
    {
        {
            // 空加解锁一次 m_spaceMutex，确保正准备睡入 wait_for 的生产者不会错过通知
            std::lock_guard<std::mutex> lock(m_spaceMutex);
        }
        m_spaceCv.notify_all();
    }
}

// 从单个 Ring 读取并解析日志
std::size_t AsyncAppenderImpl::drainRingUpTo(SpscRingBuffer& ring,
                                             std::size_t target_write_pos,
                                             std::string& batch_buffer)
{
    std::size_t remaining = target_write_pos - ring.readPosAcquire();
    if(remaining < sizeof(AsyncRecordHeader))
    {
        return 0;
    }

    std::size_t total_consumed = 0;

    // 运行中可以动态调高 target 所以这里要再判断一次
    const u8 target_level = static_cast<u8>(m_target->getLevel());

    while(remaining >= sizeof(AsyncRecordHeader))
    {
        AsyncRecordHeader header{};
        ring.readWrapped(0, &header, sizeof(header));
        const std::size_t frame_size = sizeof(AsyncRecordHeader) + header.payload_len;
        if(frame_size > remaining)
        {
            break;
        }

        if(header.level >= target_level)
        {
            const std::size_t old_size = batch_buffer.size();
            batch_buffer.resize(old_size + header.payload_len);
            ring.readWrapped(sizeof(AsyncRecordHeader),
                             batch_buffer.data() + old_size,
                             header.payload_len);
        }

        ring.commitRead(frame_size);
        remaining -= frame_size;
        total_consumed += frame_size;

        if(batch_buffer.size() >= WORKER_BATCH_BYTES) // 达到写出阈值时写出
        {
            AppenderAccess::WriteBatch(m_target, batch_buffer);
            batch_buffer.clear();
        }
    }

    return total_consumed;
}

// 确定本轮消费范围，组织多个 Ring 的消费
std::size_t AsyncAppenderImpl::drainSnapshot(WorkerContext& ctx)
{
    if(ctx.active_rings.empty())
    {
        return 0;
    }

    // 拍下本轮各环写游标水位线，保证每一轮对于每一个ring都有消费，防止饥饿
    ctx.watermark_targets.clear();
    ctx.watermark_targets.reserve(ctx.active_rings.size());
    for(const auto& slot : ctx.active_rings)
    {
        ctx.watermark_targets.push_back(slot->ring.writePosAcquire());
    }

    std::size_t total_bytes = 0;
    for(std::size_t i = 0; i < ctx.active_rings.size(); ++i)
    {
        total_bytes += drainRingUpTo(ctx.active_rings[i]->ring,
                                     ctx.watermark_targets[i],
                                     ctx.batch_buffer);
    }

    if(!ctx.batch_buffer.empty())
    {
        AppenderAccess::WriteBatch(m_target, ctx.batch_buffer);
        ctx.batch_buffer.clear();
    }

    if(total_bytes > 0)
    {
        notifySpaceAvailable();
    }

    return total_bytes;
}

void AsyncAppenderImpl::completePendingFlush(WorkerContext& ctx)
{
    u64 target_ticket = 0;
    bool need_sync = false;
    {
        // 记录一下本轮flush/sync快照
        std::lock_guard<std::mutex> lock(m_flushMutex);
        target_ticket = m_flushRequestSeq.load(std::memory_order_relaxed);
        need_sync = (m_syncTargetSeq > m_flushCompletedSeq); // sync 高于 flush
    }

    syncActiveRings(ctx);
    (void)drainSnapshot(ctx);

    if(need_sync)
    {
        m_target->sync(); // 内部已包含 flush + fdatasync
    }
    else
    {
        m_target->flush();
    }

    {
        std::lock_guard<std::mutex> lock(m_flushMutex);
        m_flushCompletedSeq = target_ticket;
    }
    m_flushDoneCv.notify_all();
}

void AsyncAppenderImpl::sleepUntilWokenOrTimeout()
{
    std::unique_lock<std::mutex> lock(m_wakeupMutex);
    m_wakeupCv.wait_for(lock, m_options.poll_interval, [this] {
        return m_wakeRequested ||
               m_stopping.load(std::memory_order_acquire) ||
               m_flushRequestSeq.load(std::memory_order_acquire) > m_flushCompletedSeq;
    });
    m_wakeRequested = false;
}

void AsyncAppenderImpl::workerLoop()
{
    pinWorkerCpuIfConfigured();
    WorkerContext ctx;
    std::size_t idle_spins = 0;

    while(true)
    {
        // 先同步快照
        // 消费一次
        syncActiveRings(ctx);
        const std::size_t bytes_written = drainSnapshot(ctx);

        // 1. 响应外部 flush() / sync() (优先级高于继续消费)
        if(m_flushRequestSeq.load(std::memory_order_acquire) > m_flushCompletedSeq)
        {
            completePendingFlush(ctx);
            idle_spins = 0;
            continue;
        }

        // 2. 有数据产出：保持热态继续下一轮消费
        if(bytes_written > 0)
        {
            idle_spins = 0;
            continue;
        }

        // 3. 检查是否终止,停机退出：做最终排空与刷盘
        if(m_stopping.load(std::memory_order_acquire))
        {
            syncActiveRings(ctx);
            (void)drainSnapshot(ctx);
            m_target->flush();
            break;
        }

        // 4. 刚空闲：短自旋等待，避免突发间隔频繁陷入内核休眠
        if(++idle_spins < WORKER_IDLE_SPIN_LIMIT)
        {
            _mm_pause();
            continue;
        }

        // 5. 长期空闲：回收退出线程的空环、刷盘后休眠
        reclaimRetiredRings(ctx);
        m_target->flush();
        sleepUntilWokenOrTimeout();
        idle_spins = 0;
    }
}

} // namespace logger::detail
