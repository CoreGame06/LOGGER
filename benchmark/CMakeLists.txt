add_executable(bench_buffer bench_buffer.cpp)

target_link_libraries(bench_buffer PRIVATE logger::logger)

# 基准需要访问 src/ 下的内部 InlineBuffer 实现。
target_include_directories(bench_buffer PRIVATE "${PROJECT_SOURCE_DIR}/src")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(bench_buffer PRIVATE -O2)
endif()

add_executable(bench_throughput bench_throughput.cpp)
target_link_libraries(bench_throughput PRIVATE logger::logger Threads::Threads)

set(LOGGER_SPDLOG_INCLUDE_DIR "")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/spdlog/include/spdlog/spdlog.h")
    set(LOGGER_SPDLOG_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/spdlog/include")
elseif(EXISTS "/usr/include/spdlog/spdlog.h")
    set(LOGGER_SPDLOG_INCLUDE_DIR "/usr/include")
endif()

if(LOGGER_SPDLOG_INCLUDE_DIR)
    message(STATUS "bench_throughput: enabling spdlog comparison (${LOGGER_SPDLOG_INCLUDE_DIR})")
    target_include_directories(bench_throughput SYSTEM PRIVATE "${LOGGER_SPDLOG_INCLUDE_DIR}")
    target_compile_definitions(bench_throughput PRIVATE LOGGER_BENCH_HAS_SPDLOG=1)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(bench_throughput PRIVATE -O3)
endif()
