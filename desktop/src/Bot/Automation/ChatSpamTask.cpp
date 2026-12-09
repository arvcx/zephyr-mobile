#include "Bot/Automation/ChatSpamTask.hpp"

#include <algorithm>
#include <utility>

#include "Bot/Bot.hpp"
#include "Bot/BotActions.hpp"
#include "Core/Logger.hpp"

namespace zephyr::bot {

namespace {
constexpr const char* kSubsystem = "bot.spam";
/// Backoff when a send fails for a reason that is not the pacer: the bot is not
/// connected yet or the socket refused it. One second, so a bot left unattended
/// between worlds retries cheaply instead of spamming the log.
constexpr uint64_t kRefusedBackoffMs = 1000;
} // namespace

ChatSpamTask::ChatSpamTask(std::vector<std::string> messages, uint32_t intervalMs,
                           bool randomInterval)
    : messages_(std::move(messages)),
      intervalMs_(std::clamp(intervalMs, uint32_t{500}, uint32_t{60000})),
      randomInterval_(randomInterval) {
    // A blank line is a chat message the server will not carry, and it would
    // silently consume a turn in the rotation. Dropped once here rather than
    // checked on every send.
    messages_.erase(std::remove_if(messages_.begin(), messages_.end(),
                                   [](const std::string& line) { return line.empty(); }),
                    messages_.end());
}

core::Status ChatSpamTask::start(Bot& bot) {
    if (messages_.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "the chat spammer has no messages");
    }
    if (std::any_of(messages_.begin(), messages_.end(), [](const std::string& line) {
            return line.size() > 200 || line.find_first_of("\r\n\0", 0, 3) != std::string::npos;
        })) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Each chat line must be a single line of at most 200 characters.");
    }
    if (!bot.hasWorld()) {
        // The same rule as AutoCollectTask: say so rather than sit in the queue
        // reporting success. Chat has nowhere to go without a world.
        return Error(ErrorCode::BOT_NO_WORLD, "the chat spammer needs a world");
    }
    // No message content in the log: a user's chat text is not log material.
    LUM_INFO(kSubsystem, "%s started the chat spammer: %llu line(s), at least %u ms apart",
             bot.name().c_str(), static_cast<unsigned long long>(messages_.size()),
             static_cast<unsigned>(intervalMs_));
    index_.store(0, std::memory_order_relaxed);
    sent_.store(0, std::memory_order_relaxed);
    nextSendAtMs_.store(0, std::memory_order_relaxed);
    return Status::ok();
}

TaskState ChatSpamTask::update(Bot& bot, uint64_t now) {
    if (!bot.hasWorld()) {
        // Between worlds. Waiting rather than failing: a warp cancels automation
        // anyway, so the only way here is a bot that has not joined yet.
        return TaskState::Waiting;
    }
    const uint64_t nextAt = nextSendAtMs_.load(std::memory_order_relaxed);
    if (now < nextAt) {
        return TaskState::Waiting;
    }

    const size_t idx = index_.load(std::memory_order_relaxed);
    const std::string& line = messages_[idx % messages_.size()];
    const core::Status sent = bot.say(line);
    if (!sent.isOk()) {
        if (pacedOut(sent)) {
            // The pacer refused it and nothing was sent. Wait for the Chat clock
            // rather than the configured interval, and keep the same line.
            nextSendAtMs_.store(std::max(now, bot.pacer().readyAt(ActionKind::Chat)), std::memory_order_relaxed);
            return TaskState::Waiting;
        }
        LUM_WARN(kSubsystem, "chat spammer: %s", sent.error().toString().c_str());
        // A transient refusal (not connected yet, socket closed). Back off and
        // keep the same line rather than dropping it from the rotation.
        nextSendAtMs_.store(now + kRefusedBackoffMs, std::memory_order_relaxed);
        return TaskState::Waiting;
    }

    index_.store((idx + 1) % messages_.size(), std::memory_order_relaxed);
    sent_.fetch_add(1, std::memory_order_relaxed);
    const uint32_t extra = randomInterval_
                               ? std::uniform_int_distribution<uint32_t>(0, intervalMs_ / 2)(random_)
                               : 0;
    nextSendAtMs_.store(now + intervalMs_ + extra, std::memory_order_relaxed);
    return TaskState::Waiting;
}

} // namespace zephyr::bot
