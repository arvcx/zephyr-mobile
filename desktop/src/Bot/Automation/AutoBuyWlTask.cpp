// See AutoBuyWlTask.hpp for the shape and what is unverified.

#include "Bot/Automation/AutoBuyWlTask.hpp"

#include <algorithm>
#include <cctype>
#include <limits>

#include "Core/Logger.hpp"
#include "Game/Players/Player.hpp"

namespace zephyr::bot {

namespace {

/// The world lock's item id (TutorialTask.cpp's kFirstWorldLock).
constexpr uint16_t kWorldLock = 9640;
/// How long a wrenched vending dialog may take before the task gives up on it
/// and says so, rather than waiting forever on a tile that is not a vending
/// machine (a sign, a door and a vending machine are all wrenchable).
constexpr uint64_t kDialogTimeoutMs = 15000;
/// Floor between this task's own sends; every verb is also paced by its own
/// clock, so this only stops a tick storm while a phase is settling.
constexpr uint64_t kSettleMs = 100;

/// The world a warp target names, upper-cased and with any door part dropped.
/// The door part is "WORLD|DOOR" (the pipe survives into `joinWorld`), and
/// FarmingEngine's rotation helper also tolerates ':'; both are stripped
/// here because both reach this task's comparisons.
std::string worldPart(std::string_view name) {
    const size_t pipe = name.find('|');
    const size_t colon = name.find(':');
    const size_t cut = std::min(pipe == std::string_view::npos ? name.size() : pipe,
                                colon == std::string_view::npos ? name.size() : colon);
    std::string world(name.substr(0, cut));
    std::transform(world.begin(), world.end(), world.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
    return world;
}

std::string lowerOf(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return out;
}

} // namespace

bool AutoBuyWlTask::gemsSufficient(bool hasBalance, uint64_t gems, uint64_t threshold) {
    return hasBalance && gems >= threshold;
}

std::string AutoBuyWlTask::findBuyButton(const DialogRequest& dialog) {
    for (const DialogRequest::Button& button : dialog.buttons) {
        if (lowerOf(button.label).find("buy") != std::string::npos) {
            return button.label;
        }
    }
    return {};
}

bool AutoBuyWlTask::findNearestVending(const game::World& world, int32_t px, int32_t py,
                                       int32_t& outX, int32_t& outY) {
    const auto guard = world.readGuard();
    int32_t best = std::numeric_limits<int32_t>::max();
    bool found = false;
    for (int32_t y = 0; y < world.height(); ++y) {
        for (int32_t x = 0; x < world.width(); ++x) {
            const game::Tile* tile = world.tile(x, y);
            if (tile == nullptr || tile->extraKind != game::tileExtra::kVendingMachine) {
                continue;
            }
            const int32_t d = std::abs(x - px) + std::abs(y - py);
            if (d < best) {
                best = d;
                outX = x;
                outY = y;
                found = true;
            }
        }
    }
    return found;
}

core::Status AutoBuyWlTask::start(Bot& bot) {
    const BotConfig& config = bot.config();
    if (!config.autoBuyWl) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "auto-buy-wl needs auto_buy_wl enabled in this bot's settings")
            .with("enabled", "0");
    }
    if (config.autoBuyWlVendingWorld.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "auto-buy-wl needs a vending world in this bot's settings")
            .with("vending_world", "");
    }
    phase_ = Phase::Buy;
    wrenchedAtMs_ = 0;
    nextActionAtMs_ = 0;
    lastNoted_.clear();
    return Status::ok();
}

void AutoBuyWlTask::stop(Bot& bot) {
    static_cast<void>(bot);
    phase_ = Phase::Buy;
}

core::JsonValue AutoBuyWlTask::toJson() const {
    core::JsonValue root = core::JsonValue::object();
    root.set("name", name());
    root.set("phase", phase_ == Phase::WaitDialog  ? "waiting for the vending dialog"
                        : phase_ == Phase::WaitBag ? "waiting for the world lock"
                        : phase_ == Phase::Drop    ? "dropping"
                        : phase_ == Phase::Done    ? "done"
                                                     : "buying");
    return root;
}

void AutoBuyWlTask::note(Bot& bot, core::LogLevel level, const std::string& message) {
    if (lastNoted_ == message) {
        return;
    }
    lastNoted_ = message;
    bot.log(level, "auto-buy-wl: %s", message.c_str());
}

bool AutoBuyWlTask::ensureWorld(Bot& bot, std::string_view target) {
    if (worldPart(bot.world().name()) == worldPart(target)) {
        return true;
    }
    // warpForAutomation, not warp: warp cancels the automation queue, which
    // is the task calling it.
    const core::Status status = bot.warpForAutomation(target);
    if (pacedOut(status)) {
        return false;
    }
    if (!status.isOk()) {
        note(bot, core::LogLevel::Info,
             "warp to " + std::string(target) + " failed: " + status.error().toString());
        return false;
    }
    return false;  // the warp is out; the world arrives on a later tick
}

TaskState AutoBuyWlTask::update(Bot& bot, uint64_t nowMs) {
    if (nowMs < nextActionAtMs_) {
        return TaskState::Waiting;
    }
    const BotConfig& config = bot.config();

    // The gems gate comes before every warp and before the bag check: an
    // unknown balance and a short balance both mean "do nothing", and
    // nothing includes travelling to the vending world for nothing.
    if (!bot.hasBalance()) {
        note(bot, core::LogLevel::Debug, "waiting for the server to report the gem balance");
        return TaskState::Waiting;
    }
    if (!gemsSufficient(true, bot.gems(), config.autoBuyWlGems)) {
        note(bot, core::LogLevel::Debug,
             "gem balance " + std::to_string(bot.gems()) + " is below the " +
                 std::to_string(config.autoBuyWlGems) + " threshold");
        return TaskState::Waiting;
    }

    const uint32_t lockCount = bot.inventory().countOf(kWorldLock);
    // Already holding the lock (a previous run's purchase, or a lock bought
    // by hand): skip the vending world and go straight to the drop.
    if (phase_ == Phase::Buy && lockCount > 0) {
        phase_ = Phase::Drop;
    }

    switch (phase_) {
    case Phase::Buy: {
        if (!bot.hasWorld()) {
            return TaskState::Waiting;  // the warp is between worlds
        }
        if (!ensureWorld(bot, config.autoBuyWlVendingWorld)) {
            return TaskState::Waiting;
        }
        const game::Player* player = bot.localPlayer();
        if (player == nullptr) {
            return TaskState::Waiting;
        }
        int32_t tx = 0, ty = 0;
        if (!findNearestVending(bot.world().world(), player->x, player->y, tx, ty)) {
            note(bot, core::LogLevel::Debug,
                 "no vending machine in " + bot.world().name());
            nextActionAtMs_ = nowMs + kSettleMs;
            return TaskState::Waiting;
        }
        // Bot::wrench walks adjacent by itself and rides the Tile pacer.
        const core::Status status = bot.wrench(tx, ty);
        if (pacedOut(status)) {
            return TaskState::Waiting;
        }
        if (!status.isOk()) {
            note(bot, core::LogLevel::Debug,
                 "wrenching the vending machine failed: " + status.error().toString());
            nextActionAtMs_ = nowMs + kSettleMs;
            return TaskState::Waiting;
        }
        phase_ = Phase::WaitDialog;
        wrenchedAtMs_ = nowMs;
        nextActionAtMs_ = nowMs + kSettleMs;
        return TaskState::Waiting;
    }
    case Phase::WaitDialog: {
        const DialogRequest dialog = bot.lastDialog();
        if (!dialog.name.empty()) {
            const std::string buyLabel = findBuyButton(dialog);
            if (buyLabel.empty()) {
                // The dialog is not the purchase shape this task knows.
                // Logging it and waiting is the honest answer: answering a
                // button nobody can name would be a guess, and the rejected
                // alternative (Mori's `action|buy`) needs a pack id nobody
                // verified. The task stays queued so a script can read the
                // dialog the server actually sent.
                std::string buttons;
                for (const DialogRequest::Button& button : dialog.buttons) {
                    if (!buttons.empty()) {
                        buttons += ", ";
                    }
                    buttons += button.id + ":" + button.label;
                }
                note(bot, core::LogLevel::Info,
                     "vending dialog '" + dialog.name + "' has no buy button (" +
                         (buttons.empty() ? std::string("no buttons") : buttons) +
                         "); not guessing an answer");
                phase_ = Phase::Done;
                return TaskState::Waiting;
            }
            const core::Status status =
                bot.dialogReturn(dialog.name, "buttonClicked|" + buyLabel + "\n\n");
            if (pacedOut(status)) {
                return TaskState::Waiting;
            }
            if (!status.isOk()) {
                note(bot, core::LogLevel::Debug,
                     "answering the vending dialog failed: " + status.error().toString());
                nextActionAtMs_ = nowMs + kSettleMs;
                return TaskState::Waiting;
            }
            phase_ = Phase::WaitBag;
            nextActionAtMs_ = nowMs + kSettleMs;
            return TaskState::Waiting;
        }
        if (nowMs - wrenchedAtMs_ > kDialogTimeoutMs) {
            note(bot, core::LogLevel::Info,
                 "no vending dialog within 15 s of the wrench; the tile may not be a "
                 "vending machine");
            phase_ = Phase::Done;
        }
        return TaskState::Waiting;
    }
    case Phase::WaitBag: {
        // One purchase at a time: the server confirms the lock in the bag
        // before any further action is sent.
        if (lockCount == 0) {
            return TaskState::Waiting;
        }
        phase_ = Phase::Drop;
        return TaskState::Waiting;
    }
    case Phase::Drop: {
        if (!bot.hasWorld()) {
            return TaskState::Waiting;  // the warp is between worlds
        }
        const std::string& target = config.autoBuyWlDrop;
        if (!target.empty() && !ensureWorld(bot, target)) {
            return TaskState::Waiting;
        }
        const uint32_t count = bot.inventory().countOf(kWorldLock);
        if (count == 0) {
            // The lock left the bag between the buy and the drop (picked up
            // by something else). Going back to the vending world is the
            // honest move, not dropping nothing and reporting success.
            note(bot, core::LogLevel::Info, "the world lock left the bag before the drop");
            phase_ = Phase::Buy;
            nextActionAtMs_ = nowMs + kSettleMs;
            return TaskState::Waiting;
        }
        // Bot::drop is the two-frame flow: `action|drop` opens the server's
        // drop dialog and the bot's own tick answers it. Sending it is the
        // whole of this task's part.
        const core::Status status = bot.drop(kWorldLock, count);
        if (pacedOut(status)) {
            return TaskState::Waiting;
        }
        if (!status.isOk()) {
            note(bot, core::LogLevel::Debug,
                 "dropping the world lock failed: " + status.error().toString());
            nextActionAtMs_ = nowMs + kSettleMs;
            return TaskState::Waiting;
        }
        const std::string where = target.empty() ? bot.world().name() : target;
        note(bot, core::LogLevel::Info,
             "bought and dropped " + std::to_string(count) + " world lock(s) at " + where);
        phase_ = Phase::Done;
        return TaskState::Completed;
    }
    case Phase::Done:
        // A known dead end (unknown dialog shape, no dialog): keep waiting so
        // the queue slot and the dialog stay readable, rather than completing
        // a purchase that did not happen.
        return TaskState::Waiting;
    }
    return TaskState::Waiting;
}

} // namespace zephyr::bot
