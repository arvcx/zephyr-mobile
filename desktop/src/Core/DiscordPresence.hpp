#pragma once

#include <atomic>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace zephyr::core {

struct PresenceButton {
    std::string label;
    std::string url;
    bool operator==(const PresenceButton&) const = default;
};

/// One activity payload, as the user sees it on their Discord profile.
///
/// Deliberately free of any bot or world knowledge. The caller samples state and
/// fills this in, which keeps this in Core without Core having to know that Bot
/// exists — the layering rule is that nothing below a layer may include a
/// header from the layer above it, and Bot is above Core.
struct PresenceActivity {
    std::string details;       ///< second line, next to the app name
    std::string state;         ///< third line
    std::string largeImageKey; ///< must match an asset uploaded on the app
    std::string largeImageText;
    std::array<PresenceButton, 2> buttons;
    int32_t partyCurrent = 0;  ///< shown as "current/max" when partyMax > 0
    int32_t partyMax = 0;
    bool operator==(const PresenceActivity&) const = default;
};

namespace discord {
std::string buildActivityPayload(const PresenceActivity* activity, uint32_t pid, int64_t startedAt,
                                 std::string_view nonce = {});
}

/// Discord Rich Presence, spoken directly to Discord's local IPC pipe.
///
/// Windows only, and entirely self-contained. The protocol is a framed JSON
/// message stream on `\\.\pipe\discord-ipc-N`: a u32 opcode, a u32 length, then
/// that many bytes of JSON. That is four opcodes and a handshake, which is not
/// worth a vendored third-party library — PRD v0.2 §1.2 forbids adding a
/// dependency without approval, and discord-rpc is additionally unmaintained
/// upstream. Talking to the pipe ourselves is about two hundred lines.
///
/// The behaviours that actually matter:
///
///  - **Discord not running is not an error.** Most launches will have no
///    Discord client, so failing loudly would be wrong. The worker retries on an
///    interval and never surfaces an error to the user.
///  - **An empty application id is not an error either.** The id belongs to an
///    application registered at discord.com/developers and there is no default
///    one, so an unset value simply means no presence. There is deliberately no
///    placeholder id compiled in: a placeholder would make the app look wired up
///    while never working.
///  - **Closing the pipe is what clears the presence.** Discord drops the
///    activity when the IPC connection goes away, so a crash cannot leave a ghost
///    presence behind — no shutdown handshake is required.
///  - **The frame thread never blocks.** One worker thread, joined in stop().
class DiscordPresence {
public:
    explicit DiscordPresence(std::wstring pipePrefix = L"\\\\.\\pipe\\discord-ipc-");
    ~DiscordPresence();
    DiscordPresence(const DiscordPresence&) = delete;
    DiscordPresence& operator=(const DiscordPresence&) = delete;

    /// Starts the worker. An empty `appId` disables everything without logging an
    /// error. Safe to call once; a second call while running is ignored.
    ///
    /// The community link is not a parameter: it is part of each activity, because
    /// it is read from config per update and a user can change it at runtime.
    void start(std::string appId);

    /// Joins the worker. Idempotent, and safe to call when never started.
    void stop();

    /// Turn presence on or off at runtime without restarting the worker.
    void setEnabled(bool enabled);
    [[nodiscard]] bool enabled() const;

    /// Safe to call from the frame thread every frame: the payload is only sent
    /// when it differs from the latest queued value or Discord reconnects.
    void setActivity(const PresenceActivity& activity);

    /// True while the IPC pipe is open and the handshake succeeded.
    [[nodiscard]] bool connected() const;

    /// Why the pipe is not up, for the log and for a status line. Empty when
    /// there is nothing wrong. Not an error condition the user has to act on.
    [[nodiscard]] std::string lastError() const;

private:
    void run(std::string appId);

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool running_ = false;
    bool enabled_ = true;
    bool dirty_ = false;
    bool stopRequested_ = false;
    std::optional<PresenceActivity> pending_;
    const std::wstring pipePrefix_;
    std::atomic<bool> connected_{false};
    std::string lastError_;
    std::thread worker_;
};

} // namespace zephyr::core
