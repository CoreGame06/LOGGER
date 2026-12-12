add_executable(example_basic basic.cpp)
target_link_libraries(example_basic PRIVATE logger::logger)

add_executable(example_file_and_pattern file_and_pattern.cpp)
target_link_libraries(example_file_and_pattern PRIVATE logger::logger)

add_executable(example_async_usage async_usage.cpp)
target_link_libraries(example_async_usage PRIVATE logger::logger)
