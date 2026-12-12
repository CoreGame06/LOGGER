#ifndef LOGGER_SRC_ASYNC_APPENDER_H
#define LOGGER_SRC_ASYNC_APPENDER_H

#include "appender_impl.h"     
#include "async_record.h"      
#include "spsc_ring_buffer.h"  

#include <atomic>              
#include <condition_variable>  
#include <cstddef>             // std::size_t
#include <memory>              // std::shared_ptr / std::weak_ptr
#include <mutex>               
#include <string>              
#include <string_view>         
#include <thread>              
#include <vector>              

namespace logger::detail {

// ============================================================================
// 1. 每线程环形槽位与 TLS 路由表（shared_ptr + weak_ptr 对称生命周期）
// ============================================================================

// 由 AsyncAppenderImpl 唯一持有 shared_ptr；生产线程 TLS 仅持 weak_ptr，互不拖延释放
struct RingSlot final
{
    explicit RingSlot(std::size_t capacity)
        : ring(capacity)
    {}

    SpscRingBuffer ring;
    std::atomic<bool> retired{false}; // 生产线程退出时置 true，后台排空后回收
};

// 每一个线程持有
struct ThreadRingEntry
{
    u64 instance_id = 0; // 对应的AsyncAppender ID 
    // 通过ID来找对应的 AsyncAppender ,然后写入其持有的ringbuffer
    RingSlot* raw_slot = nullptr;      // 热路径直达指针
    std::weak_ptr<RingSlot> weak_slot; // 弱引用：观察对象是否存活，不增加强引用计数
};

// 当前线程的ring路由表，
//每个 TLS Registry 可以记录多个 AsyncAppender 对应的 RingSlot。
class ThreadRingRegistry final
{
public:
    ~ThreadRingRegistry();

    [[nodiscard]] RingSlot* find(u64 instance_id) const noexcept;
    void add(u64 instance_id, const std::shared_ptr<RingSlot>& slot);

private:
    std::vector<ThreadRingEntry> m_entries;
};

// ============================================================================
// 2. AsyncAppenderImpl 类声明
// ============================================================================

class AsyncAppenderImpl final : public Appender::Impl
{
public:
    static constexpr std::size_t WORKER_BATCH_BYTES = 64 * 1024; // 后台合并写缓冲冲刷阈值（64 KiB）

    AsyncAppenderImpl(AppenderPtr target, AsyncAppenderOptions options);
    ~AsyncAppenderImpl() override;

    void flush() override { waitUntilFlushed(/*do_sync=*/false); }
    void sync() override { waitUntilFlushed(/*do_sync=*/true); }

    [[nodiscard]] std::size_t getDroppedCount() const noexcept override
    {
        return m_droppedCount.load(std::memory_order_relaxed);
    }

    void prewarmCurrentThread() override { (void)getOrCreateThreadRing(); }
    void writeBatch(std::string_view first_chunk, std::string_view second_chunk) noexcept override;

    // 内部测试时查询当前仍存活的线程 Ring 数量
    [[nodiscard]] std::size_t getActiveRingCount() noexcept override;

protected:
    void doAppend(LogLevel::Level level, std::string_view formatted_record) override;

    void writeUnlocked(std::string_view) noexcept override {}
    void flushUnlocked() noexcept override {}
    void syncUnlocked() noexcept override {}

private:
    // 后台线程独占复用的工作上下文
    struct WorkerContext
    {
        std::vector<std::shared_ptr<RingSlot>> active_rings; // WorkerContext 中的线程局部状态
        std::vector<std::size_t> watermark_targets; // 快照，本轮消费各 Ring 的截止位置
        std::string batch_buffer;
        u64 seen_rings_version = 0; // 后台线程已经同步的 Ring 集合版本,WorkerContext 中的线程局部状态

        WorkerContext()
        {
            watermark_targets.reserve(64);
            batch_buffer.reserve(WORKER_BATCH_BYTES);
        }
    };

    // --- 生产端辅助 ---
    [[nodiscard]] RingSlot& getOrCreateThreadRing();
    [[nodiscard]] static bool tryWriteFrame(SpscRingBuffer& ring,
                                            const AsyncRecordHeader& header,
                                            std::string_view payload) noexcept;
    void handleOversizedRecord(LogLevel::Level level, std::string_view formatted_record);
    void writeFrameBlocking(SpscRingBuffer& ring,
                            const AsyncRecordHeader& header,
                            std::string_view payload);

    // --- 控制端辅助 ---
    void wakeWorker();
    void waitUntilFlushed(bool do_sync);

    // --- 后台消费端辅助 ---
    void pinWorkerCpuIfConfigured() const noexcept; // 绑核
    void syncActiveRings(WorkerContext& ctx); // 同步消费者 tls 状态
    void reclaimRetiredRings(WorkerContext& ctx);
    void notifySpaceAvailable();
    std::size_t drainRingUpTo(SpscRingBuffer& ring,
                              std::size_t target_write_pos,
                              std::string& batch_buffer);
    std::size_t drainSnapshot(WorkerContext& ctx);
    void completePendingFlush(WorkerContext& ctx);
    void sleepUntilWokenOrTimeout();
    void workerLoop();

private:
    // 基础只读配置
    AppenderPtr m_target;
    AsyncAppenderOptions m_options;
    const u64 m_instanceId;

    // Ring 池（新线程首次登记或回收退出线程时加锁）
    std::mutex m_ringsMutex;
    std::vector<std::shared_ptr<RingSlot>> m_rings;
    std::atomic<u64> m_ringsVersion{0};

    // 消费者没有工作时可以休眠，有控制请求时将其唤醒
    // | Consumer         | Producer / Control |
    std::mutex m_wakeupMutex; // 约束执行顺序
    std::condition_variable m_wakeupCv; // 通知 
    bool m_wakeRequested = false; // 状态变量保存信息
    std::atomic<bool> m_stopping{false};

    // 消费者释放 Ring 空间后，通知正在等待空间的生产者
    // | Producer         | Consumer|
    std::mutex m_spaceMutex;
    std::condition_variable m_spaceCv;
    std::atomic<u32> m_waitingProducers{0};

    // 调用者发起刷新请求，消费者执行并确认完成。
    // | Flush / Sync 调用者 | Consumer |
    std::mutex m_flushMutex;
    std::condition_variable m_flushDoneCv;
    std::atomic<u64> m_flushRequestSeq{0}; 
    u64 m_syncTargetSeq = 0; //最近一次 Sync 请求的序号 , Sync 序号包含了 flush
    u64 m_flushCompletedSeq = 0; // 后台已经完成的请求序号

    // 统计计数
    std::atomic<std::size_t> m_droppedCount{0};

    // 必须放在最后一个成员：确保上面所有成员初始化完成后再启动后台线程
    std::thread m_worker;
};

} // namespace logger::detail

#endif // LOGGER_SRC_ASYNC_APPENDER_H
