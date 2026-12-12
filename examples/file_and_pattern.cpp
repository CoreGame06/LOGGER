// 演示格式串、级别过滤、文件输出与 sync()。
#include <logger/log.h>

#include <filesystem>
#include <iostream>

int main()
{
    const std::filesystem::path log_path = "logger_example.log";
    std::error_code error;
    std::filesystem::remove(log_path, error);

    auto logger = logger::GetLogger("example.file");
    logger->setLevel(logger::LogLevel::Level::LOG_LV_INFO);

    // 格式指令：
    //   %d{...} 日期  %u 微秒  %r 起服毫秒  %t 线程 ID  %N 线程名
    //   %p 级别  %c logger 名  %f 文件名  %l 行号  %m 消息  %n 换行  %T 制表符
    logger->setFormatter("%d{%Y-%m-%d %H:%M:%S}.%u%T[%p]%T%c%T%f:%l%T%m%n");
    logger->addAppender(logger::MakeFileAppender(log_path.string()));

    LOGGER_LOG_DEBUG(logger) << "this debug record is filtered out";
    LOGGER_LOG_INFO(logger) << "service started";
    LOGGER_LOG_INFO(logger) << "listening on 0.0.0.0:" << 9000;
    LOGGER_LOG_ERROR(logger) << "handled a sample error";

    // sync(): 程序缓冲区 -> OS 缓冲区 -> 磁盘。
    logger->sync();

    std::cout << "log written to " << std::filesystem::absolute(log_path) << '\n';
    return 0;
}
