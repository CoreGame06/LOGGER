// 异步 Appender 的生产端（业务线程写日志路径）：
// 包含每线程 SPSC 环懒创建/TLS 查找、热路径单次原子入环、超长记录旁路与 Block 背压等待。
#include "async_appender.h"

#include <chrono>      // std::chrono::milliseconds
#include <limits>      // std::numeric_limits

#include <immintrin.h> // _mm_pause()（x86 自旋退避指令）

namespace logger::detail {

namespace {

constexpr int PRODUCER_FULL_SPIN_LIMIT = 256;                 // 生产者满环休眠前的短自旋次数
constexpr std::chrono::milliseconds PRODUCER_WAIT_SLICE{1};   // 生产者等空位兜底超时时间

[[nodiscard]] ThreadRingRegistry& GetThreadRingRegistry()
{
    static thread_local ThreadRingRegistry tl_registry;
    return tl_registry;
}

} // namespace

// AsyncAppender 接收数据的入口，他重新调用 append()，将数据送入异步日志处理流程。
void AsyncAppenderImpl::writeBatch(std::string_view first_chunk, std::string_view second_chunk) noexcept
{
    if(!first_chunk.empty())
    {
        append(LogLevel::Level::LOG_LV_DEBUG, first_chunk);
    }
    if(!second_chunk.empty())
    {
        append(LogLevel::Level::LOG_LV_DEBUG, second_chunk);
    }
}

// 获得对应的ringbuffer
RingSlot& AsyncAppenderImpl::getOrCreateThreadRing()
{
    ThreadRingRegistry& registry = GetThreadRingRegistry();
    if(RingSlot* existing = registry.find(m_instanceId); existing != nullptr)
    {
        return *existing;
    }

    auto slot = std::make_shared<RingSlot>(m_options.ring_buffer_size);
    {
        std::lock_guard<std::mutex> lock(m_ringsMutex);
        m_rings.push_back(slot);
        m_ringsVersion.fetch_add(1, std::memory_order_release);
    }
    registry.add(m_instanceId, slot);
    return *slot;
}

// 尝试写入
bool AsyncAppenderImpl::tryWriteFrame(SpscRingBuffer& ring,
                                      const AsyncRecordHeader& header,
                                      std::string_view payload) noexcept
{
    return ring.tryWriteTwo(&header, sizeof(header), payload.data(), payload.size());
}

// 处理过长日志
void AsyncAppenderImpl::handleOversizedRecord(LogLevel::Level level, std::string_view formatted_record)
{
    if(m_options.overflow_policy == AsyncOverflowPolicy::Drop)
    {
        m_droppedCount.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    // Block 策略：先 flush 确保本线程旧日志已写进 m_target（保序），再由本线程直写超大记录
    flush();
    AppenderAccess::WriteBatch(m_target, formatted_record);
    if(level == LogLevel::Level::LOG_LV_FATAL)
    {
        m_target->flush();
    }
}

// 阻塞写入
void AsyncAppenderImpl::writeFrameBlocking(SpscRingBuffer& ring,
                                           const AsyncRecordHeader& header,
                                           std::string_view payload)
{
    // 阶段 1：短自旋等待后台腾空间，覆盖微秒级毛刺
    for(int spin = 0; spin < PRODUCER_FULL_SPIN_LIMIT; ++spin)
    {
        _mm_pause();
        if(tryWriteFrame(ring, header, payload))
        {
            return;
        }
    }

    // 阶段 2：登记等待并休眠，避免持续自旋烧满 CPU
    m_waitingProducers.fetch_add(1, std::memory_order_relaxed);
    // 全屏障：保证“登记等待者 +1”与后续 tryWriteFrame 读取 m_readPos 之间不发生 Store-Load 重排
    std::atomic_thread_fence(std::memory_order_seq_cst);

    while(!tryWriteFrame(ring, header, payload))
    {
        if(m_stopping.load(std::memory_order_acquire))
        {
            break;
        }
        wakeWorker(); // 放在锁 m_spaceMutex 之外，避免两把锁嵌套
        std::unique_lock<std::mutex> lock(m_spaceMutex);
        if(tryWriteFrame(ring, header, payload)) // 锁内重检：防丢失刚发出的空位通知
        {
            break;
        }
        m_spaceCv.wait_for(lock, PRODUCER_WAIT_SLICE);
    }
    m_waitingProducers.fetch_sub(1, std::memory_order_relaxed);
}

void AsyncAppenderImpl::doAppend(LogLevel::Level level, std::string_view formatted_record)
{
    if(formatted_record.empty() || static_cast<u8>(level) < static_cast<u8>(m_target->getLevel()))
    {
        return;
    }

    SpscRingBuffer& ring = getOrCreateThreadRing().ring;
    const std::size_t frame_size = sizeof(AsyncRecordHeader) + formatted_record.size();

    // 1. 超长单条记录旁路（超过整个 Ring 容量或 u32 长度上限）
    if(formatted_record.size() > std::numeric_limits<u32>::max() || frame_size > ring.capacity())
    {
        handleOversizedRecord(level, formatted_record);
        return;
    }

    // 2. 构造 16B 帧头并单次原子入环
    const AsyncRecordHeader header{
        NowSteadyNanos(),
        static_cast<u32>(formatted_record.size()),
        static_cast<u8>(level),
        {},
    };

    if(!tryWriteFrame(ring, header, formatted_record))
    {
        // 3. 慢路径：环已满，按背压策略丢弃或阻塞等待
        if(m_options.overflow_policy == AsyncOverflowPolicy::Drop)
        {
            m_droppedCount.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        writeFrameBlocking(ring, header, formatted_record);
    }

    if(level == LogLevel::Level::LOG_LV_FATAL)
    {
        flush();
    }
}

} // namespace logger::detail
