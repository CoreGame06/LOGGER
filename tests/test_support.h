#ifndef LOGGER_TESTS_TEST_SUPPORT_H
#define LOGGER_TESTS_TEST_SUPPORT_H

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>

namespace test {

inline int g_failures = 0;
inline int g_checks = 0;

inline void ReportFailure(const char* file, int line, std::string_view message)
{
    ++g_failures;
    std::cerr << file << ':' << line << " CHECK failed: " << message << '\n';
}

inline int Summary(std::string_view suite)
{
    if(g_failures == 0)
    {
        std::cout << "[PASS] " << suite << " (" << g_checks << " checks)\n";
        return 0;
    }
    std::cerr << "[FAIL] " << suite << ": " << g_failures << " / " << g_checks << " checks failed\n";
    return 1;
}

inline std::filesystem::path TempLogPath(std::string_view name)
{
    const auto path = std::filesystem::temp_directory_path() / ("logger_test_" + std::string(name) + ".log");
    std::error_code error;
    std::filesystem::remove(path, error);
    return path;
}

inline std::string ReadFile(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

inline std::size_t CountLines(std::string_view text)
{
    std::size_t lines = 0;
    for(const char character : text)
    {
        if(character == '\n')
        {
            ++lines;
        }
    }
    return lines;
}

} // namespace test

#define CHECK(condition)                                                     \
    do                                                                       \
    {                                                                        \
        ++test::g_checks;                                                    \
        if(!(condition))                                                     \
        {                                                                    \
            test::ReportFailure(__FILE__, __LINE__, #condition);             \
        }                                                                    \
    } while(0)

#define CHECK_EQ(actual, expected)                                           \
    do                                                                       \
    {                                                                        \
        ++test::g_checks;                                                    \
        const auto& check_actual = (actual);                                 \
        const auto& check_expected = (expected);                             \
        if(!(check_actual == check_expected))                                \
        {                                                                    \
            std::ostringstream check_message;                                \
            check_message << #actual << " == " << #expected                  \
                          << " (actual: " << check_actual                   \
                          << ", expected: " << check_expected << ')';       \
            test::ReportFailure(__FILE__, __LINE__, check_message.str());    \
        }                                                                    \
    } while(0)

#endif // LOGGER_TESTS_TEST_SUPPORT_H
