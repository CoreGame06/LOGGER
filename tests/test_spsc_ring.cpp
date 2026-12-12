// SpscRingBuffer 单元测试：
// - 容量 2 的幂对齐边界
// - 满环、防整数溢出、水位线查询与跨环尾回绕读写
// - tryWriteTwo 原子双段写入 + readWrapped 跨环尾帧头解析
// - 双线程 SPSC 高压并发完整性校验（适配 TSan / ASan / UBSan）
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <thread>

#include "spsc_ring_buffer.h"
#include "test_support.h"

namespace {

struct TestFrameHeader
{
    std::uint64_t seq;
    std::uint32_t payload_len;
};

} // namespace

int main()
{
    using logger::detail::SpscRingBuffer;

    // 1. 容量 2 的幂对齐边界
    {
        SpscRingBuffer small_ring(100);
        CHECK_EQ(small_ring.capacity(), SpscRingBuffer::MIN_CAPACITY);
        CHECK(small_ring.empty());

        SpscRingBuffer non_pow2_ring(5000);
        CHECK_EQ(non_pow2_ring.capacity(), std::size_t{8192});
    }

    // 2. 满环、防溢出、水位线与跨环尾回绕读写
    {
        SpscRingBuffer ring(4096);
        const std::string chunk_a(3000, 'A');
        const std::string chunk_b(2000, 'B');

        CHECK(ring.tryWrite(chunk_a));
        CHECK(!ring.empty());
        CHECK_EQ(ring.writePosAcquire(), std::size_t{3000});
        // 剩余 1096B，装不下 2000B
        CHECK(!ring.tryWrite(chunk_b));
        // 极大长度防溢出检查
        CHECK(!ring.ensureWritable(std::numeric_limits<std::size_t>::max()));
        CHECK(!ring.tryWriteTwo(chunk_a.data(), 3000, chunk_b.data(), std::numeric_limits<std::size_t>::max()));

        // 先消费 2500B（readPos=2500, writePos=3000）
        CHECK_EQ(ring.refreshReadable(), std::size_t{3000});
        auto chunks = ring.peekChunks(2500);
        CHECK_EQ(chunks.totalSize(), std::size_t{2500});
        CHECK_EQ(chunks.first, std::string_view(chunk_a.data(), 2500));
        CHECK(chunks.second.empty());
        ring.commitRead(2500);
        CHECK_EQ(ring.readPosAcquire(), std::size_t{2500});

        // 再写 2000B：writePos 从 3000 跨过 4096 到 5000（回绕）
        CHECK(ring.tryWrite(chunk_b));
        CHECK_EQ(ring.writePosAcquire(), std::size_t{5000});
        CHECK_EQ(ring.refreshReadable(), std::size_t{2500});
        chunks = ring.peekChunks(2500);
        CHECK_EQ(chunks.totalSize(), std::size_t{2500});
        CHECK(!chunks.second.empty()); // 验证确实拆成了两段

        std::string combined;
        combined.append(chunks.first);
        combined.append(chunks.second);
        CHECK_EQ(combined, std::string(500, 'A') + chunk_b);

        ring.commitRead(2500);
        CHECK_EQ(ring.readPosAcquire(), std::size_t{5000});
        CHECK(ring.empty());
    }

    // 3. 强制帧头本身跨环尾（4092 -> 4096 -> 0）
    {
        SpscRingBuffer ring(4096);
        const std::string padding(4092, 'X');
        CHECK(ring.tryWrite(padding));
        CHECK_EQ(ring.refreshReadable(), padding.size());
        ring.commitRead(padding.size());

        const std::string payload = "hello_wrapped_frame";
        const TestFrameHeader hdr{42, static_cast<std::uint32_t>(payload.size())};
        CHECK(ring.tryWriteTwo(&hdr, sizeof(hdr), payload.data(), payload.size()));

        CHECK(ring.ensureReadable(sizeof(TestFrameHeader)));
        TestFrameHeader read_hdr{};
        ring.readWrapped(0, &read_hdr, sizeof(read_hdr));
        CHECK_EQ(read_hdr.seq, std::uint64_t{42});
        CHECK_EQ(read_hdr.payload_len, static_cast<std::uint32_t>(payload.size()));

        CHECK(ring.ensureReadable(sizeof(TestFrameHeader) + read_hdr.payload_len));
        std::string read_payload(read_hdr.payload_len, '\0');
        ring.readWrapped(sizeof(TestFrameHeader), read_payload.data(), read_payload.size());
        CHECK_EQ(read_payload, payload);

        ring.commitRead(sizeof(TestFrameHeader) + read_hdr.payload_len);
        CHECK(ring.empty());
    }

    // 4. 双线程 SPSC 高压并发（8KB 小环跑 50 万帧，适配 TSan 验证无锁内存序）
    {
        constexpr std::uint64_t TOTAL_FRAMES = 500'000;
        SpscRingBuffer ring(8192);

        std::thread producer([&]() {
            for(std::uint64_t seq = 0; seq < TOTAL_FRAMES; ++seq)
            {
                const std::string payload = "msg-" + std::to_string(seq);
                const TestFrameHeader hdr{seq, static_cast<std::uint32_t>(payload.size())};
                while(!ring.tryWriteTwo(&hdr, sizeof(hdr), payload.data(), payload.size()))
                {
                    std::this_thread::yield();
                }
            }
        });

        std::uint64_t expected_seq = 0;
        std::string payload_buf;
        while(expected_seq < TOTAL_FRAMES)
        {
            if(!ring.ensureReadable(sizeof(TestFrameHeader)))
            {
                std::this_thread::yield();
                continue;
            }

            TestFrameHeader hdr{};
            ring.readWrapped(0, &hdr, sizeof(hdr));
            const std::size_t frame_size = sizeof(TestFrameHeader) + hdr.payload_len;
            while(!ring.ensureReadable(frame_size))
            {
                std::this_thread::yield();
            }

            payload_buf.resize(hdr.payload_len);
            ring.readWrapped(sizeof(TestFrameHeader), payload_buf.data(), hdr.payload_len);
            ring.commitRead(frame_size);

            if(hdr.seq != expected_seq || payload_buf != ("msg-" + std::to_string(expected_seq)))
            {
                CHECK_EQ(hdr.seq, expected_seq);
                break;
            }
            ++expected_seq;
        }

        producer.join();
        CHECK_EQ(expected_seq, TOTAL_FRAMES);
        CHECK(ring.empty());
    }

    return test::Summary("test_spsc_ring");
}
