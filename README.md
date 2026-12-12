# logger

一个从个人游戏服务器基础库 **PANS** 中抽离、重构并独立测试的 C++20 日志库。

日志库面向 Linux，仅使用 C++ 标准库与 Linux 系统接口。支持流式日志、可配置格式、多 Appender、级别过滤和线程安全的并发写入，并提供 **Per-Thread 无锁 SPSC 异步后端**，构建为静态库。

## 特性

### 前端与基础能力
- **流式接口**：`LOGGER_LOG_INFO(logger) << "order_id=" << id;`
- **低分配开销**：`LogLine` 采用 Fast Pimpl（1 KB 栈内联存储），配合两层 `InlineBuffer`（消息 128 B / 格式化结果 256 B）与 `thread_local` 秒级时间缓存，常规日志路径零堆分配
- **装饰器扩展**：`MakeAsyncAppender()` 透明包装任意同步 Appender（stdout / 文件），业务侧打日志、`flush()`、`sync()` 代码零改动


### 异步后端（Per-Thread SPSC）
- **无锁字节环 `SpscRingBuffer`**：64 B 缓存行隔离读写指针 + 双侧影子游标 + `acquire/release` 内存序，支持跨环尾回绕与帧头/载荷单次原子提交
- **热路径零锁、零 `mfence`、零唤醒**：业务线程通过 TLS 路由表直达独占环；后台单线程忙时连读、空闲短自旋后短周期休眠，仅冷路径（`flush`/`sync`/`Block`/析构/`FATAL`）加锁精确唤醒
- **64 KB 批量合并写**：后台按水位线连续剥离帧头并聚合正文，攒批后一次加锁写出底层文件
- **水位线 `flush()` / `sync()`**：单轮快照有界排空，持续高并发写入下不会饿死
- **背压与生命周期**：支持 `Block`（零丢日志，超长单条保序直写）与 `Drop`（原子丢弃计数）；`shared_ptr + weak_ptr` 对称管理退出线程环回收与 Appender 立即释放

## 核心架构

```text
LOGGER_LOG_INFO(logger) << "order_id=" << id
        │  shouldLog() 原子快速过滤
        ▼
LogLine（栈上 1KB Fast Pimpl：SmallStreamBuffer → InlineBuffer）
        │  语句结束析构提交
        ▼
Logger::Impl::submit() → Formatter（预解析 FormatItem + thread_local 秒级日期缓存）
        │
        ├──▶ 同步：StdoutAppender / FileAppender（64 KB 全缓冲 + fdatasync）
        │
        └──▶ 异步：AsyncAppender（装饰器）
                    │  TLS 路由表（raw_slot + weak_ptr）
                    ▼
             Per-Thread SpscRingBuffer（默认 2 MiB，16 B 帧头 + 载荷）
                    │  后台单线程按 writePos 水位线快照消费
                    ▼
             64 KB batch_buffer 合并写出 → 底层 Target Appender
```

## 快速开始

### 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### 代码示例（同步 / 异步对比）

```cpp
#include <logger/log.h>

int main()
{
    // 1. 同步用法
    auto sync_log = logger::GetLogger("order.sync");
    sync_log->setLevel(logger::LogLevel::Level::LOG_LV_INFO);
    sync_log->addAppender(logger::MakeFileAppender("order_sync.log"));

    LOGGER_LOG_INFO(sync_log) << "order_id=" << 1001 << " price=" << 99.5;
    sync_log->sync();

    // 2. 异步用法：仅在初始化时用 MakeAsyncAppender 包一层，业务打日志写法完全一致
    auto async_log = logger::GetLogger("order.async");
    async_log->setLevel(logger::LogLevel::Level::LOG_LV_INFO);

    logger::AsyncAppenderOptions opts;
    opts.ring_buffer_size = 2 * 1024 * 1024;                   // 每线程 2 MiB 环
    opts.poll_interval = std::chrono::milliseconds(2);         // 后台空闲轮询间隔
    opts.overflow_policy = logger::AsyncOverflowPolicy::Block; // Block 或 Drop

    auto async_appender = logger::MakeAsyncAppender(
        logger::MakeFileAppender("order_async.log"), opts);
    async_log->addAppender(async_appender);

    // （可选）业务线程启动时预热本线程 SPSC 环，避免首条日志触发内存分配与缺页
    logger::PrewarmAsyncAppender(async_appender);

    LOGGER_LOG_INFO(async_log) << "order_id=" << 1001 << " price=" << 99.5;
    async_log->sync(); // 水位线刷盘并 fdatasync
    return 0;
}
```

更多示例见 [`examples/basic.cpp`](examples/basic.cpp)、[`examples/file_and_pattern.cpp`](examples/file_and_pattern.cpp) 与 [`examples/async_usage.cpp`](examples/async_usage.cpp)。

## 性能基准

### 1. 端到端吞吐与异步前端延迟（对标 `spdlog v1.14.1`）

- **环境**：Intel i7-14700HX / Linux x86_64 / GCC 13.3 `-O3`
- **对等口径**：同格式 3 动态字段订单日志；`Block` 零丢日志；生产线程与后台线程严格对等绑核；吞吐含最终 `flush()` 落盘，延迟已扣除 `14 ns` 时钟基底

**端到端吞吐（500,000 条/轮，3 轮取中位数，含 `flush()`）：**

| 线程 | `logger (Sync)` | `spdlog (Sync)` | `logger (Async-SPSC)` | `spdlog (Async)` | Async 提升 |
| :---: | ---: | ---: | ---: | ---: | :---: |
| **1T** | 3.18 M/s (541 MB/s) | 3.45 M/s (586 MB/s) | **3.31 M/s** (566 MB/s) | 2.36 M/s (404 MB/s) | **1.4x** |
| **2T** | 1.35 M/s (229 MB/s) | 1.25 M/s (212 MB/s) | **4.40 M/s** (752 MB/s) | 0.25 M/s (42 MB/s) | **17.6x** |
| **4T** | 1.07 M/s (182 MB/s) | 0.91 M/s (156 MB/s) | **7.82 M/s** (1.34 GB/s) | 0.12 M/s (21 MB/s) | **65.2x** |
| **8T** | 1.15 M/s (197 MB/s) | 0.82 M/s (141 MB/s) | **8.85 M/s** (1.51 GB/s) | 0.13 M/s (22 MB/s) | **68.1x** |

**异步前端突发延迟（`10,000` 条/线程，单位 ns）：**

| 线程 | 引擎 | Mean | P50 | P99 | P99.9 | P99 降低 |
| :---: | :--- | ---: | ---: | ---: | ---: | :---: |
| **1T** | `logger` / `spdlog` | **259** / 416 | **243** / 258 | **379** / 950 | **1,116** / 20,326 | **2.5x** |
| **2T** | `logger` / `spdlog` | **414** / 1,038 | 380 / **296** | **610** / 16,253 | **2,078** / 37,097 | **26.6x** |
| **4T** | `logger` / `spdlog` | **470** / 2,158 | **442** / 676 | **683** / 24,586 | **2,803** / 71,006 | **36.0x** |
| **8T** | `logger` / `spdlog` | **791** / 5,110 | **755** / 1,088 | **1,283** / 43,604 | **5,551** / 100,313 | **34.0x** |

复现方式与 `spdlog` 异步瓶颈源码分析见 [`docs/异步压测结论与复现报告.md`](docs/异步压测结论与复现报告.md)。

