#pragma once

// Minimal test harness.
//
// The project has no test framework dependency on purpose: a couple of
// macros keep the suite readable and keep the vendor tree small.

#include <cmath>
#include <concepts>
#include <cstdio>
#include <exception>
#include <functional>
#include <ostream>
#include <sstream>
#include <string>
#include <vector>

namespace zephyr::testing {

struct TestCase {
    std::string suite;
    std::string name;
    std::function<void()> body;
};

class Registry {
public:
    static Registry& instance() {
        static Registry registry;
        return registry;
    }

    void add(TestCase testCase) { cases_.push_back(std::move(testCase)); }
    [[nodiscard]] const std::vector<TestCase>& cases() const { return cases_; }

private:
    std::vector<TestCase> cases_;
};

struct Registrar {
    Registrar(const char* suite, const char* name, std::function<void()> body) {
        Registry::instance().add(TestCase{suite, name, std::move(body)});
    }
};

class Failure : public std::exception {
public:
    explicit Failure(std::string message) : message_(std::move(message)) {}
    [[nodiscard]] const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

/// Engine types (Variant, Error, ...) are not streamable, so fall back to their
/// own toString() before giving up and printing a placeholder.
template <typename T>
concept Streamable = requires(std::ostream& out, const T& value) { out << value; };

template <typename T>
concept SelfDescribing = requires(const T& value) { value.toString(); };

template <typename T>
std::string describe(const T& value) {
    if constexpr (Streamable<T>) {
        std::ostringstream out;
        out << value;
        return out.str();
    } else if constexpr (SelfDescribing<T>) {
        return value.toString();
    } else {
        return "<value>";
    }
}

inline std::string describe(bool value) { return value ? "true" : "false"; }

inline int run(int argc, char** argv) {
    const std::string filter = argc > 1 ? argv[1] : std::string();
    size_t passed = 0;
    std::vector<std::string> failures;

    for (const TestCase& testCase : Registry::instance().cases()) {
        const std::string fullName = testCase.suite + "." + testCase.name;
        if (!filter.empty() && fullName.find(filter) == std::string::npos) {
            continue;
        }
        try {
            testCase.body();
            ++passed;
            std::printf("  ok   %s\n", fullName.c_str());
        } catch (const std::exception& error) {
            failures.push_back(fullName + ": " + error.what());
            std::printf("  FAIL %s: %s\n", fullName.c_str(), error.what());
        } catch (...) {
            failures.push_back(fullName + ": unknown exception");
            std::printf("  FAIL %s: unknown exception\n", fullName.c_str());
        }
    }

    std::printf("\n%zu passed, %zu failed\n", passed, failures.size());
    for (const std::string& failure : failures) {
        std::printf("  - %s\n", failure.c_str());
    }
    return failures.empty() ? 0 : 1;
}

} // namespace zephyr::testing

#define LUM_TEST(suite_name, test_name)                                                         \
    static void suite_name##_##test_name##_body();                                              \
    static const ::zephyr::testing::Registrar suite_name##_##test_name##_registrar(           \
        #suite_name, #test_name, &suite_name##_##test_name##_body);                             \
    static void suite_name##_##test_name##_body()

#define LUM_FAIL(message)                                                                       \
    do {                                                                                        \
        std::ostringstream lum_failure_stream;                                                   \
        lum_failure_stream << __FILE__ << ':' << __LINE__ << ": " << message;                   \
        throw ::zephyr::testing::Failure(lum_failure_stream.str());                           \
    } while (false)

#define LUM_CHECK(condition)                                                                    \
    do {                                                                                        \
        if (!(condition)) {                                                                     \
            LUM_FAIL("expected " #condition);                                                   \
        }                                                                                       \
    } while (false)

// Like LUM_CHECK, but prints `detail` on failure. For assertions over a
// Result<T>, where the reason is in the error rather than in the condition.
#define LUM_CHECK_MSG(condition, detail)                                                        \
    do {                                                                                        \
        if (!(condition)) {                                                                     \
            LUM_FAIL("expected " #condition ": " << (detail));                                  \
        }                                                                                       \
    } while (false)

// The operands are copied, not bound by reference: a macro argument is often a
// subobject reached through a temporary (rules().front().id), and a reference
// would dangle before the comparison runs.
#define LUM_CHECK_EQ(actual, expected)                                                          \
    do {                                                                                        \
        const auto lum_actual = (actual);                                                       \
        const auto lum_expected = (expected);                                                   \
        if (!(lum_actual == lum_expected)) {                                                    \
            LUM_FAIL(#actual " == " #expected " (" << ::zephyr::testing::describe(lum_actual) \
                                                   << " vs "                                    \
                                                   << ::zephyr::testing::describe(lum_expected) \
                                                   << ')');                                     \
        }                                                                                       \
    } while (false)

#define LUM_CHECK_NEAR(actual, expected, tolerance)                                             \
    do {                                                                                        \
        const double lum_actual = static_cast<double>(actual);                                  \
        const double lum_expected = static_cast<double>(expected);                              \
        if (std::fabs(lum_actual - lum_expected) > (tolerance)) {                               \
            LUM_FAIL(#actual " ~= " #expected " (" << lum_actual << " vs " << lum_expected      \
                                                   << ')');                                     \
        }                                                                                       \
    } while (false)

#define LUM_TEST_MAIN()                                                                         \
    int main(int argc, char** argv) { return ::zephyr::testing::run(argc, argv); }
