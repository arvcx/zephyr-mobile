#include "Core/DiscordPresence.hpp"

#include "Core/Json.hpp"
#include "Core/Logger.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace zephyr::core {

namespace {

constexpr const char* kSubsystem = "discord";

#if defined(_WIN32)
constexpr auto kReconnectInterval = std::chrono::seconds(3);
constexpr auto kPollInterval = std::chrono::milliseconds(200);
constexpr auto kFrameTimeout = std::chrono::seconds(5);
constexpr int kPipeCount = 10;
#endif

/// Discord truncates and ignores overlong text, but sending the full string is
/// wasted bytes and makes the payload look wrong in logs.
constexpr size_t kMaxTextLength = 128;

std::string makeNonce() {
    thread_local std::mt19937_64 engine(std::random_device{}());
    static std::atomic<uint64_t> counter{0};
    const uint64_t value = engine() ^ (counter.fetch_add(1) + 1);
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out(16, '0');
    uint64_t remaining = value;
    for (size_t i = 16; i > 0; --i) {
        out[i - 1] = kDigits[remaining & 0xF];
        remaining >>= 4;
    }
    return out;
}

std::string clampText(std::string value) {
    if (value.size() <= kMaxTextLength) {
        return value;
    }
    return value.substr(0, kMaxTextLength);
}

#if defined(_WIN32)

/// A framed connection to one of Discord's local pipes.
///
/// Windows pipes are not message-mode here, so a frame can be split across any
/// number of reads. Every read therefore loops until it has the exact byte count
/// it asked for, and every transfer uses overlapped I/O with a deadline so a
/// wedged Discord client cannot park the worker forever.
class IpcPipe {
public:
    IpcPipe() = default;
    ~IpcPipe() { close(); }
    IpcPipe(const IpcPipe&) = delete;
    IpcPipe& operator=(const IpcPipe&) = delete;

    /// Tries every pipe Discord is known to use. Discord normally publishes
    /// discord-ipc-0; the others are older versions, and probing all ten is what
    /// every client does because nothing advertises which one is live.
    bool open(const std::wstring& prefix, int& nextIndex) {
        close();
        for (int offset = 0; offset < kPipeCount; ++offset) {
            const int index = (nextIndex + offset) % kPipeCount;
            const std::wstring name = prefix + std::to_wstring(index);
            HANDLE handle = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                          OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (handle != INVALID_HANDLE_VALUE) {
                handle_ = handle;
                nextIndex = index;
                return true;
            }
        }
        return false;
    }

    void close() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            ::CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
    }

    [[nodiscard]] bool valid() const { return handle_ != INVALID_HANDLE_VALUE; }

    bool peek(DWORD& available) const {
        return ::PeekNamedPipe(handle_, nullptr, 0, nullptr, &available, nullptr) != FALSE;
    }

    bool writeFrame(uint32_t opcode, const std::string& payload) {
        std::string frame;
        frame.resize(8);
        const auto length = static_cast<uint32_t>(payload.size());
        std::memcpy(frame.data(), &opcode, sizeof(opcode));
        std::memcpy(frame.data() + 4, &length, sizeof(length));
        frame.append(payload);
        return transfer(frame.data(), frame.size(), true,
                        std::chrono::steady_clock::now() + kFrameTimeout);
    }

    /// Reads one frame. `deadline` is an absolute time budget, because two
    /// transfers share one budget and each would otherwise get a full timeout.
    bool readFrame(uint32_t& opcode, std::string& payload,
                   std::chrono::steady_clock::time_point deadline) {
        char header[8] = {};
        if (!transfer(header, sizeof(header), false, deadline)) {
            return false;
        }
        uint32_t receivedOpcode = 0;
        uint32_t length = 0;
        std::memcpy(&receivedOpcode, header, sizeof(receivedOpcode));
        std::memcpy(&length, header + 4, sizeof(length));

        // Discord has never sent a frame anywhere near this size. The check is
        // here so a corrupt or spoofed length cannot make us allocate wildly.
        constexpr uint32_t kMaxFrameBytes = 1024u * 1024u;
        if (length > kMaxFrameBytes) {
            return false;
        }

        payload.assign(length, '\0');
        if (length > 0 && !transfer(payload.data(), payload.size(), false, deadline)) {
            return false;
        }
        opcode = receivedOpcode;
        return true;
    }

private:
    /// One overlapped transfer, looping over short reads and writes.
    bool transfer(void* data, size_t count, bool writing,
                  std::chrono::steady_clock::time_point deadline) {
        auto* bytes = static_cast<char*>(data);
        size_t offset = 0;
        while (offset < count) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return false;
            }
            const auto remainingMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();

            OVERLAPPED overlapped = {};
            overlapped.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (overlapped.hEvent == nullptr) {
                return false;
            }

            DWORD moved = 0;
            const auto slice = static_cast<DWORD>(count - offset);
            const BOOL ok = writing
                                ? ::WriteFile(handle_, bytes + offset, slice, &moved, &overlapped)
                                : ::ReadFile(handle_, bytes + offset, slice, &moved, &overlapped);

            bool good = false;
            if (ok) {
                // Completed inline: for a pipe this means the whole slice moved.
                good = moved > 0;
            } else if (::GetLastError() == ERROR_IO_PENDING) {
                const DWORD wait = static_cast<DWORD>(std::min<int64_t>(remainingMs, 60000));
                if (::WaitForSingleObject(overlapped.hEvent, wait) == WAIT_OBJECT_0) {
                    good = ::GetOverlappedResult(handle_, &overlapped, &moved, FALSE) && moved > 0;
                } else {
                    // The kernel may still reference the frame and OVERLAPPED after a timeout.
                    ::CancelIoEx(handle_, &overlapped);
                    ::GetOverlappedResult(handle_, &overlapped, &moved, TRUE);
                }
            }
            ::CloseHandle(overlapped.hEvent);

            if (!good) {
                return false;
            }
            offset += moved;
        }
        return true;
    }

    HANDLE handle_ = INVALID_HANDLE_VALUE;
};

constexpr uint32_t kOpHandshake = 0;
constexpr uint32_t kOpFrame = 1;
constexpr uint32_t kOpClose = 2;
constexpr uint32_t kOpPing = 3;
constexpr uint32_t kOpPong = 4;

#endif // _WIN32

} // namespace

std::string discord::buildActivityPayload(const PresenceActivity* activity, uint32_t pid,
                                          int64_t startedAt, std::string_view nonce) {
    JsonValue args = JsonValue::object();
    // pid is not cosmetic: Discord ties the presence to the process and clears
    // it when that process exits, which is our crash-safety story.
    args.set("pid", static_cast<int64_t>(pid));
    if (activity == nullptr) {
        args.set("activity", nullptr);
    } else {
        JsonValue presence = JsonValue::object();
        presence.set("type", int64_t{0});
        if (!activity->details.empty()) presence.set("details", clampText(activity->details));
        if (!activity->state.empty()) presence.set("state", clampText(activity->state));
        if (startedAt > 0) {
            auto timestamps = JsonValue::object();
            timestamps.set("start", startedAt);
            presence.set("timestamps", std::move(timestamps));
        }
        if (!activity->largeImageKey.empty()) {
            auto assets = JsonValue::object();
            assets.set("large_image", activity->largeImageKey);
            if (!activity->largeImageText.empty()) {
                assets.set("large_text", clampText(activity->largeImageText));
            }
            presence.set("assets", std::move(assets));
        }
        if (activity->partyCurrent > 0 && activity->partyCurrent <= activity->partyMax) {
            auto party = JsonValue::object();
            party.set("id", "zephyr");
            party.set("size", JsonValue::array({static_cast<int64_t>(activity->partyCurrent),
                                               static_cast<int64_t>(activity->partyMax)}));
            presence.set("party", std::move(party));
        }
        auto buttons = JsonValue::array();
        for (const auto& link : activity->buttons) {
            if (link.label.empty() || link.label.size() > 32 || link.url.size() > 512 ||
                !link.url.starts_with("https://") || link.url.size() <= 8) continue;
            auto button = JsonValue::object();
            button.set("label", link.label);
            button.set("url", link.url);
            buttons.push(std::move(button));
        }
        if (!buttons.asArray().empty()) presence.set("buttons", std::move(buttons));
        args.set("activity", std::move(presence));
    }

    JsonValue root = JsonValue::object();
    root.set("cmd", "SET_ACTIVITY");
    root.set("args", args);
    root.set("nonce", nonce.empty() ? makeNonce() : std::string(nonce));
    return root.dump(0);
}

DiscordPresence::DiscordPresence(std::wstring pipePrefix) : pipePrefix_(std::move(pipePrefix)) {}

DiscordPresence::~DiscordPresence() { stop(); }

void DiscordPresence::start(std::string appId) {
    {
        std::lock_guard lock(mutex_);
        if (running_) {
            return;
        }
        if (appId.empty()) {
            // Not an error and not worth a warning: the id belongs to the owner's
            // Discord application, so most builds simply do not have one yet.
            LUM_INFO(kSubsystem, "no discord application id configured; rich presence is off");
            return;
        }
        running_ = true;
        stopRequested_ = false;
        dirty_ = false;
        pending_.reset();
        lastError_.clear();
    }
    worker_ = std::thread(&DiscordPresence::run, this, std::move(appId));
}

void DiscordPresence::stop() {
    {
        std::lock_guard lock(mutex_);
        if (!running_) {
            return;
        }
        stopRequested_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    std::lock_guard lock(mutex_);
    running_ = false;
    connected_.store(false);
}

void DiscordPresence::setEnabled(bool enabled) {
    {
        std::lock_guard lock(mutex_);
        if (enabled_ == enabled) {
            return;
        }
        enabled_ = enabled;
        // Re-sending on the next tick is what makes disabling actually clear the
        // presence: an empty activity tells Discord to stop showing anything.
        dirty_ = true;
    }
    cv_.notify_all();
}

bool DiscordPresence::enabled() const {
    std::lock_guard lock(mutex_);
    return enabled_;
}

void DiscordPresence::setActivity(const PresenceActivity& activity) {
    {
        std::lock_guard lock(mutex_);
        if (!running_ || pending_ == activity) {
            return; // nothing changed, so send nothing
        }
        pending_ = activity;
        if (!enabled_) return;
        dirty_ = true;
    }
    cv_.notify_all();
}

bool DiscordPresence::connected() const { return connected_.load(); }

std::string DiscordPresence::lastError() const {
    std::lock_guard lock(mutex_);
    return lastError_;
}

void DiscordPresence::run(std::string appId) {
#if defined(_WIN32)
    using Clock = std::chrono::steady_clock;
    const auto pid = static_cast<uint32_t>(::GetCurrentProcessId());
    const auto startedAt = static_cast<int64_t>(std::chrono::system_clock::to_time_t(
        std::chrono::system_clock::now()));
    IpcPipe pipe;
    int nextIndex = 0;
    auto nextConnect = Clock::now();
    auto replyDeadline = Clock::time_point::max();
    std::string waitingNonce;

    const auto reportError = [&](const std::string& error) {
        std::lock_guard lock(mutex_);
        if (lastError_ != error && !error.empty() && error != "discord client not found") {
            LUM_DEBUG(kSubsystem, "%s", error.c_str());
        }
        lastError_ = error;
    };
    const auto disconnect = [&](const std::string& error) {
        pipe.close();
        connected_.store(false);
        waitingNonce.clear();
        nextConnect = Clock::now() + kReconnectInterval;
        reportError(error);
    };
    const auto closeReason = [](const std::string& payload) {
        const auto json = JsonValue::parse(payload);
        return json.hasValue() ? json.value().getString("message", "discord closed the IPC pipe")
                               : std::string("discord closed the IPC pipe");
    };

    while (true) {
        {
            std::unique_lock lock(mutex_);
            if (pipe.valid()) {
                cv_.wait_for(lock, kPollInterval, [&] {
                    return stopRequested_ || (waitingNonce.empty() && dirty_);
                });
            } else {
                cv_.wait_until(lock, nextConnect, [&] { return stopRequested_; });
            }
            if (stopRequested_) break;
        }

        if (!pipe.valid()) {
            if (!pipe.open(pipePrefix_, nextIndex)) {
                disconnect("discord client not found");
                continue;
            }

            JsonValue handshake = JsonValue::object();
            handshake.set("v", int64_t{1});
            handshake.set("client_id", appId);
            if (!pipe.writeFrame(kOpHandshake, handshake.dump(0))) {
                nextIndex = (nextIndex + 1) % kPipeCount;
                disconnect("discord handshake write failed");
                continue;
            }

            bool ready = false;
            std::string error = "discord did not send READY";
            const auto deadline = Clock::now() + kFrameTimeout;
            uint32_t opcode = 0;
            std::string payload;
            while (pipe.readFrame(opcode, payload, deadline)) {
                if (opcode == kOpClose) {
                    error = closeReason(payload);
                    break;
                }
                if (opcode == kOpPing) {
                    if (!pipe.writeFrame(kOpPong, payload)) break;
                } else if (opcode == kOpFrame) {
                    const auto parsed = JsonValue::parse(payload);
                    if (parsed.hasValue() && parsed.value().getString("cmd", "") == "DISPATCH" &&
                        parsed.value().getString("evt", "") == "READY") {
                        ready = true;
                        break;
                    }
                }
            }
            if (!ready) {
                nextIndex = (nextIndex + 1) % kPipeCount;
                disconnect(error);
                continue;
            }

            {
                std::lock_guard lock(mutex_);
                dirty_ = enabled_ && pending_.has_value();
                lastError_.clear();
            }
            connected_.store(true);
            LUM_DEBUG(kSubsystem, "discord IPC ready");
        }

        // Discord sends PING and CLOSE independently of SET_ACTIVITY. Keep
        // reading while idle, and only time out reads for an actual frame.
        DWORD available = 0;
        if (!pipe.peek(available)) {
            disconnect("discord IPC disconnected");
            continue;
        }
        if (available != 0) {
            uint32_t opcode = 0;
            std::string payload;
            if (!pipe.readFrame(opcode, payload, Clock::now() + kFrameTimeout)) {
                disconnect("discord IPC frame read failed");
                continue;
            }
            if (opcode == kOpClose) {
                disconnect(closeReason(payload));
                continue;
            }
            if (opcode == kOpPing && !pipe.writeFrame(kOpPong, payload)) {
                disconnect("discord PONG write failed");
                continue;
            }
            if (opcode == kOpFrame && !waitingNonce.empty()) {
                const auto parsed = JsonValue::parse(payload);
                if (parsed.hasValue() && parsed.value().getString("nonce", "") == waitingNonce) {
                    waitingNonce.clear();
                    if (parsed.value().getString("evt", "") == "ERROR") {
                        reportError(parsed.value()["data"].getString("message",
                                                                     "discord rejected the activity"));
                    } else {
                        reportError({});
                        LUM_DEBUG(kSubsystem, "discord activity acknowledged");
                    }
                }
            }
        }
        if (!waitingNonce.empty()) {
            if (Clock::now() >= replyDeadline) disconnect("discord did not acknowledge activity");
            continue;
        }

        std::optional<PresenceActivity> activity;
        bool send = false;
        {
            std::lock_guard lock(mutex_);
            if (stopRequested_) break;
            if (dirty_) {
                send = !enabled_ || pending_.has_value();
                if (enabled_) activity = pending_;
                dirty_ = false;
            }
        }
        if (send) {
            waitingNonce = makeNonce();
            const auto payload = discord::buildActivityPayload(
                activity ? &*activity : nullptr, pid, startedAt, waitingNonce);
            if (!pipe.writeFrame(kOpFrame, payload)) {
                disconnect("discord activity write failed");
                continue;
            }
            replyDeadline = Clock::now() + kFrameTimeout;
        }
    }

    if (pipe.valid()) static_cast<void>(pipe.writeFrame(kOpClose, {}));
    connected_.store(false);
#else
    // Non-Windows builds carry the interface so callers need no #ifdef, but
    // Discord's IPC pipe is a Windows named pipe and has no equivalent here.
    // Wait on the stop flag only: there is nothing to send, so a pending
    // activity must not release this loop (see the comment in the Windows path).
    static_cast<void>(appId);
    std::unique_lock lock(mutex_);
    cv_.wait(lock, [&] { return stopRequested_; });
#endif
}

} // namespace zephyr::core

