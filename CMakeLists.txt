cmake_minimum_required(VERSION 3.20)

project(logger
    VERSION 1.0.0
    DESCRIPTION "A header-plus-library C++20 asynchronous-friendly logging library"
    LANGUAGES CXX
)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "logger supports Linux only")
endif()

# ---------------------------------------------------------------------------
# 全局构建设置
# ---------------------------------------------------------------------------
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LOGGER_BUILD_TESTS      "Build unit tests"        ON)
option(LOGGER_BUILD_EXAMPLES   "Build examples"          ON)
option(LOGGER_BUILD_BENCHMARKS "Build micro benchmarks"  ON)
option(LOGGER_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

# ---------------------------------------------------------------------------
# 库目标
# ---------------------------------------------------------------------------
set(LOGGER_SOURCES
    src/appender.cc
    src/async_appender.cc
    src/async_appender_producer.cc
    src/async_appender_worker.cc
    src/formatter.cc
    src/log_level.cc
    src/log_line.cc
    src/logger.cc
    src/utils/system_utils.cc
    src/utils/thread_utils.cc
)

set(LOGGER_HEADERS
    include/logger/appender.h
    include/logger/buffer_config.h
    include/logger/log.h
    include/logger/log_level.h
    include/logger/logger.h
    include/logger/thread_utils.h
    include/logger/types.h
)

add_library(logger STATIC ${LOGGER_SOURCES} ${LOGGER_HEADERS})

add_library(logger::logger ALIAS logger)

target_include_directories(logger
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

find_package(Threads REQUIRED)
target_link_libraries(logger PUBLIC Threads::Threads)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(logger PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
        -Wconversion
        -Wno-sign-conversion
    )
    if(LOGGER_WARNINGS_AS_ERRORS)
        target_compile_options(logger PRIVATE -Werror)
    endif()
endif()

# ---------------------------------------------------------------------------
# 子目录
# ---------------------------------------------------------------------------
if(LOGGER_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(LOGGER_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

if(LOGGER_BUILD_BENCHMARKS)
    add_subdirectory(benchmark)
endif()
