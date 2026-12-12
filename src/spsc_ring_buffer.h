#ifndef LOGGER_SRC_SPSC_RING_BUFFER_H
#define LOGGER_SRC_SPSC_RING_BUFFER_H

#include<algorithm>
#include<atomic>
#include<bit>
#include<cstddef>
#include<cstring>
#include<memory>
#include<string_view>


namespace logger::detail{

class alignas(64) SpscRingBuffer final
{
public:
  static constexpr std::size_t MIN_CAPACITY = 4096; // 4KiB
  static constexpr std::size_t MAX_CAPACITY = std::size_t{1}<<30; // 1GiB

  struct ReadChunks final
  {
    std::string_view first;
    std::string_view second;

    [[nodiscard]] std::size_t totalSize() const noexcept
    {
      return first.size() + second.size();
    }
  };

  explicit SpscRingBuffer(std::size_t requested_capacity)
    : m_capacity(roundUpPowerOfTwo(requested_capacity)),
      m_mask(m_capacity-1),
      m_buffer(std::make_unique_for_overwrite<char[]>(m_capacity))
    {
      static_assert(std::atomic<std::size_t>::is_always_lock_free,"SpscRingBuffer requires lock_free std::atomic<std::size_t>");

      //make_unique 后自动覆盖0， 不保证 主动预触碰页面
      for(std::size_t i=0;i<m_capacity;i+=4096)
        m_buffer[i] = 0;
      // 一页写一个，避免污染 cache line
    }

    SpscRingBuffer(const SpscRingBuffer&) = delete;
    SpscRingBuffer& operator=(const SpscRingBuffer&) = delete;
    SpscRingBuffer(SpscRingBuffer&&) = delete;
    SpscRingBuffer& operator=(SpscRingBuffer&&) = delete;

    [[nodiscard]] std::size_t capacity() const noexcept{
      return m_capacity;
    }

    [[nodiscard]] std::size_t writePosAcquire() const noexcept{
      return m_writePos.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::size_t readPosAcquire() const noexcept{
      return m_readPos.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool empty() const noexcept{
      return  readPosAcquire()==writePosAcquire() ; // [[nodiscard]]不影响
      //  直接比较两个 std::atomic 会隐式调用 operator
      //  std::size_t()，默认走的是最重的
      //  memory_order_seq_cst
    }

    // 判断是否可以写入
    [[nodiscard]] bool ensureWritable(std::size_t required) noexcept
    {
      if(required > m_capacity)
        return false;
      
      const std::size_t write_pos = m_writePos.load(std::memory_order_relaxed);
      const std::size_t cached_used = write_pos - m_cachedReadPos;

      if(m_capacity-cached_used<required)
      {
        m_cachedReadPos = m_readPos.load(std::memory_order_acquire);
        const std::size_t actual_used = write_pos-m_cachedReadPos;
        if(m_capacity-actual_used<required)
          return false;
      }
      return true;
    }

    [[nodiscard]] std::size_t writePos() const noexcept
    {
      // 只有生产者自己会修改,relaxed
      return m_writePos.load(std::memory_order_relaxed);
    }

    // 使用 const void* 接收任意类型的数据
    // 转换为 const char* 来进行指针运算
    [[nodiscard]] std::size_t writeWrapped(std::size_t pos, const void* data,std::size_t size) noexcept
    {
      if(size==0) return pos;
    
      const auto* bytes = static_cast<const char*>(data);
      // 真实写入下标
      const std::size_t offset = pos & m_mask;
      const std::size_t first_part = std::min(size,m_capacity-offset);
      std::memcpy(m_buffer.get()+offset,bytes,first_part);

      if(first_part<size)
      {
        std::memcpy(m_buffer.get(),bytes+first_part,size-first_part);
      }
      return pos + size;
    }

    void commitWrite(std::size_t new_pos) noexcept
    {
      m_writePos.store(new_pos,std::memory_order_release);
    }

    [[nodiscard]] bool tryWrite(const void*data,std::size_t size) noexcept
    {
      if(size==0)
        return true;
      if(!ensureWritable(size))
        return false;
      
      const std::size_t next_pos = writeWrapped(writePos(),data,size);
      commitWrite(next_pos);
      return true;
    }

    [[nodiscard]] bool tryWrite(std::string_view record) noexcept
    {
      return tryWrite(record.data(),record.size());
    }

    // 连续写两块原来数据在不连续的内存
    [[nodiscard]] bool tryWriteTwo(const void* first,std::size_t first_size,
                                  const void* second,std::size_t second_size) noexcept
    {
      if(first_size>m_capacity || second_size>m_capacity - first_size) 
        return false;
      const std::size_t total = first_size + second_size;

      if(total == 0) return true;

      if(!ensureWritable(total)) return false;

      std::size_t pos = writePos();

      pos = writeWrapped(pos,first,first_size);
      pos = writeWrapped(pos,second,second_size);

      commitWrite(pos);
      return true;
    }

    // 消费者接口
    // 主动执行一次 m_writePos.load(acquire) 刷新 m_cachedWritePos
    [[nodiscard]] std::size_t refreshReadable() noexcept
    {
      const std::size_t read_pos = m_readPos.load(std::memory_order_relaxed);
      m_cachedWritePos = m_writePos.load(std::memory_order_acquire);
      return m_cachedWritePos - read_pos;
    }

    [[nodiscard]] bool ensureReadable(std::size_t required) noexcept
    {
      const std::size_t read_pos = m_readPos.load(std::memory_order_relaxed);
      if(m_cachedWritePos - read_pos < required)
      {
          m_cachedWritePos = m_writePos.load(std::memory_order_acquire);
          if(m_cachedWritePos - read_pos < required)
              return false;
      }
      return true;
    }

    [[nodiscard]] ReadChunks peekChunks(std::size_t max_bytes) const noexcept
    {
      std::size_t read_pos = m_readPos.load(std::memory_order_relaxed);
      const std::size_t available = std::min(max_bytes,m_cachedWritePos - read_pos);
      if(available==0)
        return {};
      
      const std::size_t offset = read_pos & m_mask;
      const std::size_t first_part = std::min(available, m_capacity - offset);
      const std::string_view chunk1(m_buffer.get() + offset, first_part);
      const std::string_view chunk2 = (first_part < available)
          ? std::string_view(m_buffer.get(), available - first_part)
          : std::string_view{};
      return {chunk1, chunk2};
    }

    // 从环形数组里“跨末尾绕回开头”地拷出 size 字节数据
    void readWrapped(std::size_t offset_from_read,void* dst,std::size_t size) const noexcept
    {
      if(size==0) return;
      auto* out = static_cast<char*>(dst);
      const std::size_t start = (m_readPos.load(std::memory_order_relaxed)+offset_from_read) & m_mask;
      const std::size_t first_part = std::min(size, m_capacity - start);
      std::memcpy(out, m_buffer.get() + start, first_part);
      if(first_part < size)
      {
          std::memcpy(out + first_part, m_buffer.get(), size - first_part);
      }
    }

    // 确保读完再推进游标
    void commitRead(std::size_t bytes) noexcept
    {
      const std::size_t read_pos = m_readPos.load(std::memory_order_relaxed);
      m_readPos.store(read_pos + bytes,std::memory_order_release);
    }
private:

  // 将传入的容量对齐到 2的幂，便于mask取模
  [[nodiscard]] static std::size_t roundUpPowerOfTwo(std::size_t value) noexcept
  {
    if(value <= MIN_CAPACITY) return MIN_CAPACITY;
    if(value >= MAX_CAPACITY) return MAX_CAPACITY;
    return std::bit_ceil(value);
  }

  // Cache Line 0 
  const std::size_t m_capacity;
  const std::size_t m_mask;
  std::unique_ptr<char[]> m_buffer;

  // c line 1 生产者
  alignas(64) std::atomic<std::size_t> m_writePos{0};
  std::size_t m_cachedReadPos = 0; // 判断是否还有空间

  // c line 2 消费者
  alignas(64) std::atomic<std::size_t> m_readPos{0};
  std::size_t m_cachedWritePos = 0;


};

}


#endif // LOGGER_SRC_SPSC_RING_BUFFER_H