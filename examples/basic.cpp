#include <logger/log.h>

#include <iostream>
#include <string>

int main()
{
    // root logger 默认已经带一个 stdout appender。
    logger::GetRootLogger()->setLevel(logger::LogLevel::Level::LOG_LV_INFO);

    LOGGER_INFO << "hello from the root logger";
    LOGGER_INFO << "player " << 10086 << " joined map arena";

    // 命名 logger：默认继承 root（没有自己的 appender 时输出到 root）。
    auto network = logger::GetLogger("network");
    network->setFormatter("%d{%Y-%m-%d %H:%M:%S}.%u%T[%p]%T%c%T%f:%l%T%m%n");

    LOGGER_LOG_INFO(network) << "connection established, fd=" << 7;
    LOGGER_LOG_WARN(network) << "send buffer is almost full";
    LOGGER_LOG_ERROR(network) << "recv failed: errno=" << 11;

    network->flush();
    std::cout << "example finished\n";
    return 0;
}
