# 日志库测试：每个 .cpp 独立编译成一个可执行文件，由 CTest 统一调度。
file(GLOB LOGGER_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/test_*.cpp")
list(SORT LOGGER_TEST_SOURCES)

foreach(TEST_SOURCE IN LISTS LOGGER_TEST_SOURCES)
    get_filename_component(TEST_NAME "${TEST_SOURCE}" NAME_WE)

    add_executable("${TEST_NAME}" "${TEST_SOURCE}")
    target_link_libraries("${TEST_NAME}" PRIVATE logger::logger)
    target_include_directories("${TEST_NAME}" PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${PROJECT_SOURCE_DIR}/src"
    )

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options("${TEST_NAME}" PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME "${TEST_NAME}" COMMAND "${TEST_NAME}")
endforeach()
