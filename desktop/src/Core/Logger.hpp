#pragma once

// Central logging facility.
//
// Subsystems never write to stdio directly; they push records into the logger.
// Records are formatted on the calling thread and dispatched to sinks by a
// dedicated writer thread so logging volume can never stall the UI thread.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace zephyr::core {

enum class LogLevel : uint8_t {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4,
    Fatal = 5,
    Off = 6,
};

const char* toString(LogLevel level) noexcept;
bool parseLogLevel(std::string_view text, LogLevel& out) noexcept;

/// One formatted log record. Trivially copyable payload + owned strings.
struct LogRecord {
    LogLevel level = LogLevel::Info;
    std::string subsystem;
    std::string source;      ///< __func__ of the call site
    std::string message;
    std::string logger;      ///< process wide log file name
    std::chrono::system_clock::time_point time{};

    /// Which bot emitted this, 0 when the record is not from a bot (PRD C-3).
    ///
    /// Carried on the record rather than encoded into `subsystem` because the
    /// Console needs to *group* by it — filter to one bot, and give each bot a
    /// stable colour — and parsing a tag back out of a string is how that breaks
    /// the first time a bot is renamed.
    uint32_t botId = 0;
    std::string botName;

    /// Identity for views that delete individual records (Console per-line
    /// remove). Assigned by the UI sink when it buffers; the logger leaves it 0.
    /// Trivially copyable, so it rides along with every buffered copy.
    uint64_t seq = 0;
};

/// A destination for log records. Implementations must be thread safe.
class LogSink {
public:
    virtual ~LogSink() = default;
    virtual void write(const LogRecord& record) = 0;
    virtual void flush() {}
    virtual const char* name() const = 0;
};

/// Writes to stderr. Always installed unless the caller opts out.
class ConsoleLogSink final : public LogSink {
public:
    void write(const LogRecord& record) override;
    void flush() override;
    const char* name() const override { return "console"; }

    void setUseColor(bool useColor) noexcept { useColor_ = useColor; }

private:
    bool useColor_ = true;
};

/// Appends records to a file, rotating by size.
class FileLogSink final : public LogSink {
public:
    explicit FileLogSink(std::string path, size_t maxBytes = 4u * 1024u * 1024u,
                         size_t maxFiles = 5);
    ~FileLogSink() override;

    void write(const LogRecord& record) override;
    void flush() override;
    const char* name() const override { return "file"; }

    [[nodiscard]] const std::string& path() const noexcept { return path_; }

private:
    void rotate();

    std::string path_;
    size_t maxBytes_;
    size_t maxFiles_;
    size_t written_ = 0;
    void* handle_ = nullptr;
    std::mutex mutex_;
};

/// Forwards records to a callback, used by the console panel in the UI.
class CallbackLogSink final : public LogSink {
public:
    using Callback = std::function<void(const LogRecord&)>;

    explicit CallbackLogSink(Callback callback, size_t capacity = 4096);

    void write(const LogRecord& record) override;
    const char* name() const override { return "ui"; }

private:
    Callback callback_;
    size_t capacity_;
    std::deque<LogRecord> pending_;
    std::mutex mutex_;
};

struct LoggerStats {
    uint64_t submitted = 0;
    uint64_t written = 0;
    uint64_t dropped = 0;
};

class Logger {
public:
    static Logger& instance();

    Logger();
    ~Logger();

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    /// Starts the writer thread. Safe to call more than once.
    void start();
    /// Flushes and stops the writer thread.
    void shutdown();

    void setLevel(LogLevel level) noexcept { level_.store(static_cast<uint8_t>(level)); }
    [[nodiscard]] LogLevel level() const noexcept { return static_cast<LogLevel>(level_.load()); }
    /// `level_` is a *floor*, not a ceiling: `logging.level = info` keeps Info and
    /// everything worse. The old `<=` kept the levels numerically below the floor
    /// instead, so the default (info) enabled Trace/Debug/Info and silently
    /// discarded **every** Warn, Error and Fatal record in the process — a failed
    /// login logged its reason at Warn and nothing anywhere showed it.
    [[nodiscard]] bool isEnabled(LogLevel level) const noexcept {
        return level >= static_cast<LogLevel>(level_.load());
    }

    void addSink(std::shared_ptr<LogSink> sink);
    void removeSink(const std::string& name);
    void submit(const LogRecord& record);
    /// Send a game message only to the in-app Console.
    void submitUi(const LogRecord& record);

    void flush();
    [[nodiscard]] LoggerStats stats() const noexcept { return stats_.load(); }

    /// Blocks until the writer thread has drained the queue (tests, shutdown).
    void drain();

    /// Number of sinks currently installed.
private:
    void writerLoop();

    mutable std::mutex sinksMutex_;
    std::vector<std::shared_ptr<LogSink>> sinks_;

    mutable std::mutex queueMutex_;
    std::deque<LogRecord> queue_;
    size_t maxQueue_ = 16384;

    std::atomic<uint8_t> level_{static_cast<uint8_t>(LogLevel::Info)};
    std::atomic<bool> running_{false};
    std::atomic<LoggerStats> stats_{};
    std::thread writer_;
    std::condition_variable queueSignal_;
    bool stopRequested_ = false;
};

namespace detail {

/// Formats printf style text into a std::string without pulling in <format>.
std::string formatMessage(const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

/// The va_list form of formatMessage, for callers that forward an already
/// started argument list (a logging helper wrapping the same variadic shape).
std::string formatMessageV(const char* fmt, va_list args);

} // namespace detail

} // namespace zephyr::core

// Logging macros. `subsystem` is a compile time literal so the console can group
// records by module.
#define LUM_LOG(lum_subsystem, lum_level, ...)                                                \
    do {                                                                                     \
        ::zephyr::core::Logger& lum_logger = ::zephyr::core::Logger::instance();          \
        if (lum_logger.isEnabled(lum_level)) {                                               \
            ::zephyr::core::LogRecord lum_record{};                                        \
            lum_record.level = (lum_level);                                                  \
            lum_record.subsystem = (lum_subsystem);                                          \
            lum_record.source = __func__;                                                    \
            lum_record.message = ::zephyr::core::detail::formatMessage(__VA_ARGS__);       \
            lum_record.time = std::chrono::system_clock::now();                              \
            lum_logger.submit(lum_record);                                                   \
        }                                                                                    \
    } while (false)

#define LUM_TRACE(lum_subsystem, ...) LUM_LOG(lum_subsystem, ::zephyr::core::LogLevel::Trace, __VA_ARGS__)
#define LUM_DEBUG(lum_subsystem, ...) LUM_LOG(lum_subsystem, ::zephyr::core::LogLevel::Debug, __VA_ARGS__)
#define LUM_INFO(lum_subsystem, ...) LUM_LOG(lum_subsystem, ::zephyr::core::LogLevel::Info, __VA_ARGS__)
#define LUM_WARN(lum_subsystem, ...) LUM_LOG(lum_subsystem, ::zephyr::core::LogLevel::Warn, __VA_ARGS__)
#define LUM_ERROR(lum_subsystem, ...) LUM_LOG(lum_subsystem, ::zephyr::core::LogLevel::Error, __VA_ARGS__)
#define LUM_FATAL(lum_subsystem, ...) LUM_LOG(lum_subsystem, ::zephyr::core::LogLevel::Fatal, __VA_ARGS__)
