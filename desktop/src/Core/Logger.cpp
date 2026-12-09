#include "Core/Logger.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <sstream>

#if defined(_WIN32)
#include <io.h>
#define LUM_ISATTY _isatty
#define LUM_FILENO _fileno
#else
#include <unistd.h>
#define LUM_ISATTY isatty
#define LUM_FILENO fileno
#endif

namespace zephyr::core {

const char* toString(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::Trace: return "TRACE";
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Info: return "INFO";
    case LogLevel::Warn: return "WARN";
    case LogLevel::Error: return "ERROR";
    case LogLevel::Fatal: return "FATAL";
    case LogLevel::Off: return "OFF";
    }
    return "INFO";
}

bool parseLogLevel(std::string_view text, LogLevel& out) noexcept {
    std::string upper;
    upper.reserve(text.size());
    for (char c : text) {
        upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    if (upper == "TRACE") { out = LogLevel::Trace; return true; }
    if (upper == "DEBUG") { out = LogLevel::Debug; return true; }
    if (upper == "INFO") { out = LogLevel::Info; return true; }
    if (upper == "WARN" || upper == "WARNING") { out = LogLevel::Warn; return true; }
    if (upper == "ERROR") { out = LogLevel::Error; return true; }
    if (upper == "FATAL") { out = LogLevel::Fatal; return true; }
    if (upper == "OFF" || upper == "NONE") { out = LogLevel::Off; return true; }
    return false;
}

namespace {

const char* levelColor(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::Trace: return "\033[90m";
    case LogLevel::Debug: return "\033[36m";
    case LogLevel::Info: return "\033[32m";
    case LogLevel::Warn: return "\033[33m";
    case LogLevel::Error: return "\033[31m";
    case LogLevel::Fatal: return "\033[35m";
    case LogLevel::Off: break;
    }
    return "";
}

std::string formatTime(std::chrono::system_clock::time_point tp) {
    const auto since = tp.time_since_epoch();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(since);
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(since - seconds);
    const std::time_t raw = static_cast<std::time_t>(seconds.count());

    std::tm tmValue{};
#if defined(_WIN32)
    localtime_s(&tmValue, &raw);
#else
    localtime_r(&raw, &tmValue);
#endif

    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%H:%M:%S", &tmValue);
    char out[48];
    std::snprintf(out, sizeof(out), "%s.%03d", buffer, static_cast<int>(millis.count()));
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// ConsoleLogSink
// ---------------------------------------------------------------------------

void ConsoleLogSink::write(const LogRecord& record) {
    std::ostringstream line;
    if (useColor_) {
        line << levelColor(record.level);
    }
    line << '[' << formatTime(record.time) << "] ["
         << toString(record.level) << "] ["
         << (record.subsystem.empty() ? "app" : record.subsystem) << "] "
         << record.message;
    if (useColor_) {
        line << "\033[0m";
    }
    line << '\n';

    const std::string text = line.str();
    std::fwrite(text.data(), 1, text.size(), stderr);
}

void ConsoleLogSink::flush() {
    std::fflush(stderr);
}

// ---------------------------------------------------------------------------
// FileLogSink
// ---------------------------------------------------------------------------

FileLogSink::FileLogSink(std::string path, size_t maxBytes, size_t maxFiles)
    : path_(std::move(path)), maxBytes_(maxBytes), maxFiles_(maxFiles) {
    handle_ = static_cast<void*>(std::fopen(path_.c_str(), "ab"));
    if (handle_ != nullptr && std::fseek(static_cast<std::FILE*>(handle_), 0, SEEK_END) == 0) {
        const long size = std::ftell(static_cast<std::FILE*>(handle_));
        written_ = size > 0 ? static_cast<size_t>(size) : 0;
    }
}

FileLogSink::~FileLogSink() {
    std::lock_guard lock(mutex_);
    if (handle_ != nullptr) {
        std::fclose(static_cast<std::FILE*>(handle_));
        handle_ = nullptr;
    }
}

void FileLogSink::write(const LogRecord& record) {
    std::lock_guard lock(mutex_);
    auto* file = static_cast<std::FILE*>(handle_);
    if (file == nullptr) {
        return;
    }
    if (maxBytes_ > 0 && written_ + record.message.size() > maxBytes_ && written_ > 0) {
        rotate();
        file = static_cast<std::FILE*>(handle_);
        if (file == nullptr) {
            return;
        }
    }

    std::ostringstream line;
    line << formatTime(record.time) << " [" << toString(record.level) << "] ["
         << (record.subsystem.empty() ? "app" : record.subsystem) << "] ["
         << record.source << "] " << record.message << '\n';
    const std::string text = line.str();
    if (std::fwrite(text.data(), 1, text.size(), file) != text.size()) {
        return;
    }
    written_ += text.size();
}

void FileLogSink::flush() {
    std::lock_guard lock(mutex_);
    if (handle_ != nullptr) {
        std::fflush(static_cast<std::FILE*>(handle_));
    }
}

void FileLogSink::rotate() {
    auto* file = static_cast<std::FILE*>(handle_);
    if (file != nullptr) {
        std::fclose(file);
        handle_ = nullptr;
    }
    if (maxFiles_ > 1) {
        const std::string oldest = path_ + "." + std::to_string(maxFiles_ - 1);
        std::remove(oldest.c_str());
        for (size_t i = maxFiles_ - 1; i > 0; --i) {
            const std::string from = path_ + "." + std::to_string(i - 1);
            const std::string to = path_ + "." + std::to_string(i);
            std::rename(from.c_str(), to.c_str());
        }
        std::rename(path_.c_str(), (path_ + ".0").c_str());
    } else {
        std::remove(path_.c_str());
    }
    handle_ = static_cast<void*>(std::fopen(path_.c_str(), "wb"));
    written_ = 0;
}

// ---------------------------------------------------------------------------
// CallbackLogSink
// ---------------------------------------------------------------------------

CallbackLogSink::CallbackLogSink(Callback callback, size_t capacity)
    : callback_(std::move(callback)), capacity_(capacity) {}

void CallbackLogSink::write(const LogRecord& record) {
    if (!callback_) {
        return;
    }
    {
        std::lock_guard lock(mutex_);
        pending_.push_back(record);
        while (pending_.size() > capacity_) {
            pending_.pop_front();
        }
    }
    callback_(record);
}

// ---------------------------------------------------------------------------
// Logger
// ---------------------------------------------------------------------------

Logger& Logger::instance() {
    static Logger logger;
    return logger;
}

Logger::Logger() {
    auto console = std::make_shared<ConsoleLogSink>();
    sinks_.push_back(std::move(console));
}

Logger::~Logger() {
    shutdown();
}

void Logger::start() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) {
        return;
    }
    stopRequested_ = false;
    writer_ = std::thread([this] { writerLoop(); });
}

void Logger::shutdown() {
    if (!running_.exchange(false)) {
        flush();
        return;
    }
    {
        std::lock_guard lock(queueMutex_);
        stopRequested_ = true;
    }
    queueSignal_.notify_all();
    if (writer_.joinable()) {
        writer_.join();
    }
    flush();
}

void Logger::addSink(std::shared_ptr<LogSink> sink) {
    if (!sink) {
        return;
    }
    std::lock_guard lock(sinksMutex_);
    for (auto& existing : sinks_) {
        if (std::string_view(existing->name()) == sink->name()) {
            existing = std::move(sink);
            return;
        }
    }
    sinks_.push_back(std::move(sink));
}

void Logger::removeSink(const std::string& name) {
    std::lock_guard lock(sinksMutex_);
    sinks_.erase(std::remove_if(sinks_.begin(), sinks_.end(),
                                [&name](const std::shared_ptr<LogSink>& sink) {
                                    return std::string_view(sink->name()) == name;
                                }),
                 sinks_.end());
}




void Logger::submit(const LogRecord& record) {
    LoggerStats current = stats_.load();
    ++current.submitted;

    {
        std::lock_guard lock(queueMutex_);
        if (queue_.size() >= maxQueue_) {
            // Dropping the oldest record keeps the newest context visible and
            // makes the back pressure explicit instead of blocking producers.
            queue_.pop_front();
            ++current.dropped;
        }
        queue_.push_back(record);
    }
    stats_.store(current);
    queueSignal_.notify_one();
}

void Logger::submitUi(const LogRecord& record) {
    std::shared_ptr<LogSink> ui;
    {
        const std::lock_guard lock(sinksMutex_);
        const auto found = std::find_if(sinks_.begin(), sinks_.end(), [](const auto& sink) {
            return std::string_view(sink->name()) == "ui";
        });
        if (found == sinks_.end()) return;
        ui = *found;
    }
    ui->write(record);
}

void Logger::writerLoop() {
    for (;;) {
        std::deque<LogRecord> batch;
        bool stop = false;
        {
            std::unique_lock lock(queueMutex_);
            queueSignal_.wait(lock, [this] { return stopRequested_ || !queue_.empty(); });
            if (queue_.empty() && stopRequested_) {
                return;
            }
            stop = stopRequested_;
            batch.swap(queue_);
        }

        std::vector<std::shared_ptr<LogSink>> sinks;
        {
            std::lock_guard lock(sinksMutex_);
            sinks = sinks_;
        }
        for (const auto& record : batch) {
            for (const auto& sink : sinks) {
                sink->write(record);
            }
        }
        if (stop) {
            // Drain whatever arrived while writing before leaving the loop.
            std::unique_lock lock(queueMutex_);
            if (queue_.empty()) {
                return;
            }
        }
    }
}

void Logger::flush() {
    std::deque<LogRecord> batch;
    {
        std::lock_guard lock(queueMutex_);
        batch.swap(queue_);
    }
    std::vector<std::shared_ptr<LogSink>> sinks;
    {
        std::lock_guard lock(sinksMutex_);
        sinks = sinks_;
    }
    for (const auto& record : batch) {
        for (const auto& sink : sinks) {
            sink->write(record);
        }
    }
    for (const auto& sink : sinks) {
        sink->flush();
    }
}

void Logger::drain() {
    flush();
    for (;;) {
        bool empty = false;
        {
            std::lock_guard lock(queueMutex_);
            empty = queue_.empty();
        }
        if (empty) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

namespace detail {

std::string formatMessageV(const char* fmt, va_list args) {
    if (fmt == nullptr) {
        return {};
    }
    va_list copy;
    va_copy(copy, args);
    const int needed = std::vsnprintf(nullptr, 0, fmt, copy);
    va_end(copy);
    if (needed < 0) {
        return std::string(fmt);
    }
    std::string out(static_cast<size_t>(needed), '\0');
    std::vsnprintf(out.data(), static_cast<size_t>(needed) + 1, fmt, args);
    return out;
}

std::string formatMessage(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    std::string out = formatMessageV(fmt, args);
    va_end(args);
    return out;
}

} // namespace detail

} // namespace zephyr::core
