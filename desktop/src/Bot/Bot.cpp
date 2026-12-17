#include "Bot/Bot.hpp"
#include "Core/ParseNumber.hpp"

#include "Bot/BotSettingsPreset.hpp"
#include "Bot/ProxyHealth.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <optional>
#include <regex>
#include <string>
#include <utility>

#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Automation/AutoGeigerTask.hpp"
#include "Bot/Automation/ChatSpamTask.hpp"
#include "Bot/Automation/DirtFarmTask.hpp"
#include "Bot/Automation/AutoClearWorldTask.hpp"
#include "Bot/Automation/FleetModule.hpp"
#include "Bot/Automation/Presets.hpp"
#include "Bot/Automation/TutorialTask.hpp"
#include "Bot/BotEvents.hpp"
#include "Bot/FleetState.hpp"
#include "Bot/Farming/FarmingEngine.hpp"
#include "Bot/ProviderToken.hpp"
#include "Bot/TelemetryCollector.hpp"
#include "Core/Logger.hpp"
#include "Core/Storage.hpp"
#include "Game/Items/CookingRecipes.hpp"
#include "Game/Text/ColorCodes.hpp"
#include "Game/Net/GrowtopiaLogin.hpp"
#include "Game/World/WorldScan.hpp"
#include "Protocol/GameUpdatePacket.hpp"
#include "Protocol/Serialization.hpp"

namespace zephyr::bot {

namespace {

constexpr const char* kSubsystem = "bot";

uint64_t nowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

/// Wall-clock milliseconds, for a hold deadline the UI compares against its own
/// clock. Steady clock is right for durations; a hold is shown as "ends at", so
/// it needs the same clock the rest of the interface uses.
uint64_t wallNowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

std::string lower(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

/// The game's world names are uppercase; a lowercase join is not found and the
/// request hangs until timeout. Every warp path goes through `upperWorld`.
std::string upperWorld(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return text;
}

std::string_view trimView(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
        text.remove_suffix(1);
    }
    return text;
}

bool parseNonNegative(std::string_view token, int32_t& out) {
    if (token.empty()) {
        return false;
    }
    for (const char ch : token) {
        if (std::isdigit(static_cast<unsigned char>(ch)) == 0) {
            return false;
        }
    }
    int64_t value = 0;
    const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
    if (result.ec != std::errc() || result.ptr != token.data() + token.size() || value < 0 ||
        value > INT32_MAX) {
        return false;
    }
    out = static_cast<int32_t>(value);
    return true;
}

// OnConsoleMessage and OnTalkBubble carry the same chat with different bodies.
std::optional<std::string_view> chatEnvelopeBody(std::string_view text) {
    if (!text.starts_with("CP:")) return std::nullopt;
    const size_t player = text.find("_PL:", 3);
    if (player == std::string_view::npos) return std::nullopt;
    const size_t object = text.find("_OID:", player + 4);
    int32_t playerValue = 0;
    if (object == std::string_view::npos ||
        !parseNonNegative(text.substr(player + 4, object - player - 4), playerValue)) {
        return std::nullopt;
    }
    const size_t body = text.find('_', object + 5);
    if (body == std::string_view::npos) return std::nullopt;
    return text.substr(body + 1);
}

/// True when a banned-kind server line is about THIS bot, not a global
/// broadcast naming another player. `classifyGameServerRefusal` returns
/// banned for any line containing "banned", so a global "AUTO-BANNED BY
/// SYSTEM" / "Ban mod added" broadcast used to end this bot's session.
/// Own-ban shapes: "you've been banned" (and suspended/disabled
/// equivalents), "this account is banned/suspended/disabled", or the
/// line names this bot. Everything else is a broadcast about someone
/// else and must not touch pendingRefusal_.
bool isOwnBanText(const std::string& strippedText, const std::string& ownName) {
    const std::string text = lower(strippedText);
    for (const char* phrase : {"you've been banned", "you have been banned", "you are banned",
                               "you've been suspended", "you have been suspended",
                               "you are suspended", "you've been disabled",
                               "you have been disabled", "you are disabled"}) {
        if (text.find(phrase) != std::string::npos) {
            return true;
        }
    }
    if (text.find("this account is") != std::string::npos &&
        (text.find("banned") != std::string::npos ||
         text.find("suspended") != std::string::npos ||
         text.find("disabled") != std::string::npos)) {
        return true;
    }
    if (!ownName.empty() && text.find(lower(ownName)) != std::string::npos) {
        return true;
    }
    return false;
}

/// Action identifiers the server understands for tile interactions.
constexpr int32_t kActionPunch = 0;
constexpr int32_t kActionPlace = 1;
constexpr int32_t kActionWalk = 3;

int32_t directionToward(int32_t fromX, int32_t toX) {
    return toX >= fromX ? 0 : 1;
}

/// The damage a fist does in one hit. The 2026-10-18 capture shows 6 on every
/// one of the 51 damage packets, so a block's health divided by this is the
/// number of hits it takes to break it.
constexpr int32_t kFistDamagePerHit = 6;

bool parsePosition(std::string_view text, float& x, float& y) noexcept {
    const size_t bar = text.find('|');
    if (bar == std::string_view::npos) {
        return false;
    }
    try {
        x = std::stof(std::string(text.substr(0, bar)));
        y = std::stof(std::string(text.substr(bar + 1)));
    } catch (...) {
        return false;
    }
    return std::isfinite(x) && std::isfinite(y);
}

} // namespace

void Bot::updateMaladyFromConsole(std::string_view message) {
    const std::string plain = lower(game::colorStripped(message));
    bool ownNotice = plain.starts_with("you ") || plain.starts_with("you've ") ||
                     plain.starts_with("malady:") || plain.starts_with("malady ");
    for (const char* name : kMaladyTargets) {
        const std::string key = lower(name);
        if (plain.starts_with(key + ": recovered!")) {
            const std::lock_guard lock(maladyMutex_);
            if (activeMalady_ == nullptr || activeMalady_ == name) {
                activeMalady_ = nullptr;
                maladyEndsAtMs_ = 0;
                malady_.store(false);
            }
            return;
        }
        if (plain.starts_with(key + ":") &&
            plain.find("(malady: " + key + "!") != std::string::npos &&
            plain.ends_with(" mod added)")) {
            ownNotice = true;
            break;
        }
    }
    if (!ownNotice) {
        return;
    }

    const char* named = nullptr;
    size_t nameEnd = 0;
    for (const char* name : kMaladyTargets) {
        const std::string key = lower(name);
        const size_t position = plain.find(key);
        if (position != std::string::npos) {
            named = name;
            nameEnd = position + key.size();
            break;
        }
    }
    const bool cured = plain.find("cured") != std::string::npos ||
                       plain.find("no longer") != std::string::npos ||
                       plain.find("no active malady") != std::string::npos ||
                       plain.find("recovered") != std::string::npos;
    if (cured) {
        const std::lock_guard lock(maladyMutex_);
        if (named == nullptr || activeMalady_ == nullptr || activeMalady_ == named) {
            activeMalady_ = nullptr;
            maladyEndsAtMs_ = 0;
            malady_.store(false);
        }
        return;
    }
    if (named == nullptr) {
        return;
    }

    static const std::regex duration(
        R"(\b([0-9]{1,4}(?:\.[0-9]{1,3})?)\s*(hours?|hrs?|h|minutes?|mins?|m|seconds?|secs?|s)\b)");
    const std::string suffix = plain.substr(nameEnd, 512);
    std::optional<uint64_t> durationMs;
    for (auto it = std::sregex_iterator(suffix.begin(), suffix.end(), duration);
         it != std::sregex_iterator(); ++it) {
        const std::string amount = (*it)[1].str();
        double value = 0;
        if (core::parseDouble(amount.data(), amount.data() + amount.size(), value).ec != std::errc{}) {
            continue;
        }
        const char unit = (*it)[2].str().front();
        const uint64_t msPerUnit = unit == 'h' ? 3600000 : unit == 'm' ? 60000 : 1000;
        durationMs = durationMs.value_or(0) + static_cast<uint64_t>(value * msPerUnit);
    }

    const std::lock_guard lock(maladyMutex_);
    if (durationMs) {
        maladyEndsAtMs_ = nowMs() + *durationMs;
    } else if (activeMalady_ != named || maladyEndsAtMs_ <= nowMs()) {
        maladyEndsAtMs_ = 0;
    }
    activeMalady_ = named;
}

void Bot::clearMalady() {
    const std::lock_guard lock(maladyMutex_);
    activeMalady_ = nullptr;
    maladyEndsAtMs_ = 0;
    malady_.store(false);
}

Bot::Bot(uint32_t id, BotConfig config, core::EventBus* bus, const game::ItemDatabase* items)
    : id_(id), config_(std::move(config)), bus_(bus), items_(items), connection_(this, id) {
    maxPingMs_.store(config_.maxPingMs);
    name_ = config_.name.empty() ? (config_.username.empty() ? ("bot-" + std::to_string(id))
                                                             : config_.username)
                                 : config_.name;
    config_.name = name_;
    automation_ = std::make_unique<AutomationManager>(this);
    applyConfiguration();

    connection_.setEventBus(bus);
    // Route the connection's own progress into this bot's log, so the four web
    // login steps, the ENet handshake and the redirect show up on the bot's own
    // page and not only in the shared console.
    connection_.setLogSink([this](core::LogLevel level, const std::string& message) {
        log(level, "%s", message.c_str());
    });
    // The client-console stream: the same steps, in the words the real
    // Growtopia client prints them. It goes to the game log (the "World" view),
    // not the diagnostic one, because that is the view that is meant to read like
    // the game's own console.
    connection_.setConsoleSink([this](core::LogLevel, const std::string& message) {
        updateMaladyFromConsole(message);
        logGame(message);
    });
    // The wire view. Off until the detail page asks (see setPacketCapture): the
    // sink is installed once here, the capture flag is what costs anything.
    connection_.setPacketSink(
        [this](bool outgoing, const protocol::GamePacket& packet) { logPacket(outgoing, packet); });
    // One handler, not two. A CallFunction used to be delivered to a second
    // callback that matched a different, invented set of names, so the same
    // packet could be acted on twice or not at all depending on which list it
    // was in. dispatchGameUpdate -> applyCallFunction is the verified path.
    connection_.setGameUpdateHandler([this](const protocol::GameUpdatePacket& update) {
        dispatchGameUpdate(update);
    });
    // The server's own text channel. During the login these same lines are
    // classified inside performLogin; after logon nothing read them, so a ban, a
    // maintenance window, an update requirement or `action|request_token` ended
    // the session with a silent socket close and the bot still looked healthy.
    connection_.setServerTextHandler(
        [this](const std::string& text) { handleServerText(text); });
    connection_.setTrackHandler([this](const std::string& text) { dispatchTrack(text); });
}

Bot::~Bot() {
    // Stop routing the connection's messages into this object before teardown
    // begins: disconnect() logs, and this destructor runs before the log's own
    // members are reached. Clearing the sink first keeps that teardown out of a
    // half-destroyed Bot; the messages still reach the shared logger.
    connection_.setLogSink({});
    connection_.setConsoleSink({});
    connection_.setPacketSink({});
    connection_.setServerTextHandler({});
    connection_.setTrackHandler({});
    stop(DisconnectReason::UserRequest);
}

void ensureClientIdentity(BotConfig& config) {
    if (config.clientRid.empty()) {
        config.clientRid = game::generateRid();
    }
    if (config.clientMac.empty()) {
        config.clientMac = game::randomMac();
    }
    if (config.clientWk.empty()) {
        config.clientWk = game::randomHex(32);
    }
}

void Bot::applyConfiguration() {
    ConnectionSettings settings;
    settings.loginHost = "growtopia1.com";
    settings.gamePort = 1702;
    // The manager owns the full login retry. The connection-level timer only
    // closes an ENet socket, so enabling both can race the next login.
    settings.autoReconnect = false;
    settings.reconnectDelayMs = std::clamp(config_.autoReconnectDelaySeconds, 5u, 300u) * 1000u;
    settings.reconnectMaxDelayMs = config_.reconnectMaxDelayMs;
    // The connection timeout comes from the configuration file: the manager
    // hands it over with the rest of the bot's configuration.
    settings.connectTimeoutMs = config_.connectTimeoutMs;

    // The proxy is copied by value because ConnectionSettings outlives this
    // scope and must not hold a view into a config another thread may edit.
    settings.useSocks5 = config_.hasProxy();
    // Hardcoded ON (2026-12-12): a direct connection always ignores hosts-file
    // overrides, so a leftover entry from a proxy tool cannot hijack the login.
    settings.ignoreHostsFile = !settings.useSocks5;
    if (settings.useSocks5) {
        settings.socks5.host = config_.proxyHost;
        settings.socks5.port = config_.proxyPort;
        settings.socks5.username = config_.proxyUser;
        settings.socks5.password = config_.proxyPassword;
    }
    connection_.applySettings(settings);
    pacer_.setSettings(config_.pacing);
    applyPacketGates(config_.packetLog);
}

void Bot::applyPacketGates(const BotConfig::PacketLogSettings& settings) {
    // The wire gates live in an atomic because the network thread reads them for
    // every frame while the UI thread can be editing the config.
    uint32_t gates = 0;
    gates |= settings.variantList ? kGateVariantList : 0u;
    gates |= settings.genericText ? kGateGenericText : 0u;
    gates |= settings.gameMessage ? kGateGameMessage : 0u;
    gates |= settings.updatePacket ? kGateUpdatePacket : 0u;
    gates |= settings.trackPacket ? kGateTrackPacket : 0u;
    packetGates_.store(gates, std::memory_order_relaxed);
}

void Bot::updateConfig(BotConfig config) {
    bool wasAutoTutorial = false;
    bool nowAutoTutorial = false;
    uint32_t maxPingMs = 0;
    {
        std::lock_guard lock(mutex_);
        wasAutoTutorial = config_.autoTutorial;
        if (!config.name.empty()) {
            name_ = config.name;
        }
        config.name = name_;
        config_ = std::move(config);
        nowAutoTutorial = config_.autoTutorial;
        maxPingMs = config_.maxPingMs;
    }
    maxPingMs_.store(maxPingMs);
    // A config edit can fix a permanent refusal, such as a wrong password.
    // A timed refusal still applies to the bot, including after a proxy change.
    startStopped_.store(false);
    if (!wasAutoTutorial && nowAutoTutorial && automation_ != nullptr &&
        !automation_->hasTaskNamed("auto-tutorial")) {
        // Turning the switch back on is an explicit request to try again; the
        // one-shot latch from a timed-out attempt must not swallow it.
        tutorialQueued_.store(false);
        tutorialNextRetryAtMs_.store(0);
    }
    applyConfiguration();
}

void Bot::clearProxyAssignment() {
    {
        const std::lock_guard lock(mutex_);
        config_.proxyHost.clear();
        config_.proxyPort = 0;
        config_.proxyUser.clear();
        config_.proxyPassword.clear();
        config_.proxyFromPool = false;
    }
    connection_.setDiscoveryFallbacks({});
    applyConfiguration();
    {
        const std::lock_guard lock(holdMutex_);
        if (loginHoldKind_ == "proxy") {
            loginHoldKind_.clear();
            loginHoldReason_.clear();
            loginHoldUntilMs_ = 0;
            startFailures_.store(0);
            startCooldownUntilMs_.store(0);
        }
    }
}

void Bot::setName(std::string value) {
    std::lock_guard lock(mutex_);
    name_ = std::move(value);
    config_.name = name_;
}

int32_t Bot::collectRangeTiles() const noexcept {
    return std::clamp(config_.collectRangeTiles, int32_t{1}, BotConfig::kMaxCollectRangeTiles);
}

void Bot::setPacing(const ActionPacer::Settings& settings) {
    {
        const std::lock_guard lock(mutex_);
        config_.pacing = settings;
    }
    pacer_.setSettings(settings);
}

void Bot::setCollectRangeTiles(int32_t tiles) {
    const std::lock_guard lock(mutex_);
    config_.collectRangeTiles = std::clamp(tiles, int32_t{1}, BotConfig::kMaxCollectRangeTiles);
}

void Bot::setAutoFarmSettings(const BotConfig::AutoFarmSettings& settings) {
    const std::lock_guard lock(mutex_);
    config_.autoFarm = settings;
}

void Bot::setCollectionSwitch(bool BotConfig::AutoFarmSettings::*setting, bool enabled) {
    const std::lock_guard lock(mutex_);
    config_.autoFarm.*setting = enabled;
}

void Bot::applySettingsPreset(const BotSettingsPreset& preset) {
    const std::lock_guard lock(mutex_);
    preset.applyTo(config_);
    if (preset.pacing) pacer_.setSettings(config_.pacing);
}

void Bot::setAutoFishSettings(const BotConfig::AutoFishSettings& settings) {
    const std::lock_guard lock(mutex_);
    config_.autoFish = settings;
}

void Bot::setAutoGeigerSettings(const BotConfig::AutoGeigerSettings& settings) {
    const std::lock_guard lock(mutex_);
    config_.autoGeiger = settings;
}

void Bot::setAutoGhostSettings(const BotConfig::AutoGhostSettings& settings) {
    const std::lock_guard lock(mutex_);
    config_.autoGhost = settings;
}
void Bot::setGhostHuntSnapshot(GhostHuntSnapshot snapshot) {
    const std::lock_guard lock(mutex_);
    ghostHunt_ = std::move(snapshot);
}
GhostHuntSnapshot Bot::ghostHuntSnapshot() const {
    const std::lock_guard lock(mutex_);
    return ghostHunt_;
}

void Bot::setAutoReconnect(bool enabled) {
    {
        const std::lock_guard lock(mutex_);
        config_.autoReconnect = enabled;
    }
    // The connection keeps its own copy because `applyConfiguration()` builds it
    // by value; updating just this field keeps a live session's behaviour in step
    // without re-reading the proxy or the pacer.
    ConnectionSettings settings = connection_.settings();
    settings.autoReconnect = false;
    connection_.applySettings(settings);
}

uint32_t Bot::placeBreakMask() const noexcept {
    return config_.placeBreakMask & BotConfig::kPlaceBreakMaskBits;
}

void Bot::setPlaceBreakMask(uint32_t mask) {
    const std::lock_guard lock(mutex_);
    config_.placeBreakMask = mask & BotConfig::kPlaceBreakMaskBits;
    config_.placeBreakMaskVersion = 1;
}

void Bot::setDigThroughBlocks(bool enabled) {
    const std::lock_guard lock(mutex_);
    config_.digThroughBlocks = enabled;
}

uint16_t Bot::placeBreakItem() const noexcept {
    return config_.placeBreakItem;
}

std::pair<uint32_t, uint32_t> Bot::placeBreakDelays() const {
    const std::lock_guard lock(mutex_);
    return {config_.pnbPunchMs, config_.pnbPlaceMs};
}

void Bot::setPlaceBreakDelays(uint32_t punchMs, uint32_t placeMs) {
    const std::lock_guard lock(mutex_);
    config_.pnbPunchMs = std::clamp(punchMs, 10u, 60000u);
    config_.pnbPlaceMs = std::clamp(placeMs, 10u, 60000u);
}

void Bot::setPlaceBreakItem(uint16_t itemId) {
    const std::lock_guard lock(mutex_);
    config_.placeBreakItem = itemId;
}

void Bot::setChatSpam(const BotConfig::ChatSpamSettings& settings) {
    const std::lock_guard lock(mutex_);
    config_.chatSpam = settings;
    // A zero interval is a spam-on-every-tick, which the Chat pacer would then
    // absorb one refusal at a time. Clamping here keeps the meaning of the field
    // ("at least this much between lines") true wherever it is read.
    config_.chatSpam.intervalMs = std::clamp(settings.intervalMs, uint32_t{500}, uint32_t{60000});
}

void Bot::setRotationWorlds(const std::vector<std::string>& worlds) {
    std::vector<std::string> kept;
    kept.reserve(worlds.size());
    for (const std::string& name : worlds) {
        // A blank line in the text area is not a world. Keeping it would make the
        // rotation ask `warp("")` every other turn, which is refused every time.
        if (name.empty()) {
            continue;
        }
        if (std::find(kept.begin(), kept.end(), name) == kept.end()) {
            kept.push_back(name);
        }
    }
    const std::lock_guard lock(mutex_);
    config_.rotationWorlds = std::move(kept);
}

void Bot::togglePlaceBreakCell(int32_t x, int32_t y) {
    if (x < 0 || x >= BotConfig::kPlaceBreakGrid || y < 0 || y >= BotConfig::kPlaceBreakGrid) {
        return;
    }
    const std::lock_guard lock(mutex_);
    const uint32_t bit = 1u << (y * BotConfig::kPlaceBreakGrid + x);
    // The bot's own tile is the middle of the grid, and nothing can be built
    // there, so the bit is never set.
    if ((bit & BotConfig::kPlaceBreakCentreBit) != 0) {
        return;
    }
    config_.placeBreakMask ^= bit;
    config_.placeBreakMaskVersion = 1;
}

void Bot::setState(BotState state) {
    const BotState previous = state_.exchange(state);
    if (previous == state) {
        return;
    }
    if (previous == BotState::InWorld ||
        (state != BotState::InWorld && state != BotState::Connected)) {
        clearItemDialogs();
    }
    if (previous == BotState::InWorld) {
        const std::lock_guard lock(particleMutex_);
        lastGeigerSignal_.reset();
    }
    publishState(previous, state);
}

void Bot::setActivity(ActivityState activity) {
    const ActivityState previous = activity_.exchange(activity);
    if (previous == activity) {
        return;
    }
    const game::Player* player = players_.local();
    if (bus_ != nullptr) {
        bus_->publish(std::make_shared<BotActivityEvent>(id_, activity, player != nullptr ? player->x : 0,
                                                         player != nullptr ? player->y : 0, 0));
    }
}

void Bot::publishState(BotState from, BotState to) {
    stateEnteredAtMs_.store(nowMs());
    log(core::LogLevel::Debug, "bot %u (%s): %s -> %s", id_, name_.c_str(), toString(from),
        toString(to));
    if (bus_ == nullptr) {
        return;
    }
    bus_->publish(std::make_shared<BotStateChangedEvent>(id_, name_, from, to));
}

void Bot::setLoginHold(std::string kind, std::string reason, uint64_t untilWallMs) {
    const std::lock_guard lock(holdMutex_);
    loginHoldKind_ = std::move(kind);
    loginHoldReason_ = std::move(reason);
    loginHoldUntilMs_ = untilWallMs;
}

void Bot::clearLoginHold() {
    const std::lock_guard lock(holdMutex_);
    loginHoldKind_.clear();
    loginHoldReason_.clear();
    loginHoldUntilMs_ = 0;
}

void Bot::log(core::LogLevel level, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    std::string message = core::detail::formatMessageV(fmt, args);
    va_end(args);

    const std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
    core::Logger& logger = core::Logger::instance();
    // The per-bot view obeys the same floor as the shared log. It used to take
    // every record, so `logging.level: debug` still filled the bot's Logs tab
    // with Trace pushes (`unhandled call function` and friends) that the file
    // never saw -- one setting, two answers.
    if (!logger.isEnabled(level)) {
        return;
    }
    {
        std::lock_guard lock(logMutex_);
        // Halve the buffer when it fills, the console's own policy: a bot that
        // runs for hours must not grow its log without bound, and dropping the
        // oldest half keeps the recent steps that matter.
        if (logRecords_.size() >= kMaxLogRecords) {
            logRecords_.erase(logRecords_.begin(),
                              logRecords_.begin() +
                                  static_cast<std::ptrdiff_t>(logRecords_.size() / 2));
        }
        logRecords_.push_back(BotLogRecord{level, message, now});
        messageLogRevision_.fetch_add(1, std::memory_order_relaxed);
    }

    core::LogRecord record;
    record.level = level;
    record.subsystem = kSubsystem;
    record.source = "bot";
    record.message = std::move(message);
    record.time = now;
    // PRD C-3: the Console tags and colours by bot, so the identity travels on
    // the record rather than being parsed back out of the message.
    record.botId = id_;
    record.botName = name_;
    logger.submit(record);
}

std::vector<BotLogRecord> Bot::logRecords() const {
    std::lock_guard lock(logMutex_);
    return {logRecords_.begin(), logRecords_.end()};
}

void Bot::logGame(const std::string& message) {
    const auto now = std::chrono::system_clock::now();
    {
        std::lock_guard lock(logMutex_);
        if (gameLogRecords_.size() >= kMaxLogRecords) {
            gameLogRecords_.erase(gameLogRecords_.begin(),
                                  gameLogRecords_.begin() +
                                      static_cast<std::ptrdiff_t>(gameLogRecords_.size() / 2));
        }
        gameLogRecords_.push_back(BotLogRecord{core::LogLevel::Info, message, now, true});
        messageLogRevision_.fetch_add(1, std::memory_order_relaxed);
    }
    core::LogRecord record;
    record.subsystem = "game";
    record.message = message;
    record.time = now;
    record.botId = id_;
    record.botName = name_;
    core::Logger::instance().submitUi(record);
}

std::vector<BotLogRecord> Bot::gameLogRecords() const {
    std::lock_guard lock(logMutex_);
    return {gameLogRecords_.begin(), gameLogRecords_.end()};
}

void Bot::logPacket(bool outgoing, const protocol::GamePacket& packet) {
    const uint32_t gates = packetGates_.load(std::memory_order_relaxed);
    const protocol::NetId type = packet.netId();

    // Which gate owns this frame. An unlisted type has no gate and is dropped:
    // every type the protocol defines is one of these six (Protocol/PacketTypes.hpp),
    // so an unknown one is a frame nothing here understands.
    bool enabled = false;
    switch (type) {
    case protocol::netid::ServerHello:
        enabled = (gates & kGateVariantList) != 0;
        break;
    case protocol::netid::Text:
    case protocol::netid::ClientLogRequest:
        enabled = (gates & kGateGenericText) != 0;
        break;
    case protocol::netid::GameMessage:
        enabled = (gates & kGateGameMessage) != 0;
        break;
    case protocol::netid::GameUpdatePacket:
        enabled = (gates & kGateUpdatePacket) != 0;
        break;
    case protocol::netid::Track:
        enabled = (gates & kGateTrackPacket) != 0;
        break;
    default:
        break;
    }
    if (!enabled) {
        return;
    }

    // A game update carries its own 56 byte header, so its own describe() is the
    // informative one -- the frame's would say only "GameUpdatePacket (4, N
    // bytes)". Parsed once, because the argument dump below needs the same parse.
    std::optional<protocol::GameUpdatePacket> update;
    if (type == protocol::netid::GameUpdatePacket) {
        const Result<protocol::GameUpdatePacket> parsed =
            protocol::GameUpdatePacket::fromPacket(packet);
        if (!parsed.hasError()) {
            update = parsed.value();
        }
    }

    // ">>" is a frame this bot sent, "<<" one it received. It is the one thing a
    // reader needs before the fields and cannot infer from them.
    std::string line = outgoing ? ">> " : "<< ";
    line += update.has_value() ? update->describe() : packet.describe();

    if (type == protocol::netid::Text || type == protocol::netid::GameMessage ||
        type == protocol::netid::Track || type == protocol::netid::ClientLogRequest) {
        const std::string text = packet.asText();
        if (!text.empty()) {
            line += "  ";
            line += text;
        }
    }

    // The arguments of a CallFunction, and the fields of a ServerHello, are both
    // a variant list. Dumped numbered, one per line, because a CallFunction's
    // payload is the whole reason to be looking at the wire view at all. The
    // gate is separate from the frame's own: the header is often enough, and the
    // list is the expensive half.
    if ((gates & kGateVariantList) != 0) {
        protocol::VariantList arguments;
        bool haveArguments = false;
        if (type == protocol::netid::ServerHello) {
            const Result<protocol::VariantList> parsed = packet.asVariantList();
            if (!parsed.hasError()) {
                arguments = parsed.value();
                haveArguments = true;
            }
        } else if (update.has_value() &&
                   update->packetType() == protocol::packetType::kCallFunction) {
            // objectData() is already the decoded extra_data, and empty for the
            // types that use that block for something else.
            arguments = update->objectData();
            haveArguments = true;
        }
        if (haveArguments && arguments.size() > 0) {
            for (size_t i = 0; i < arguments.size(); ++i) {
                line += "\n   ";
                line += std::to_string(i);
                line += ": ";
                line += arguments.at(i).toString();
            }
        }
    }

    const std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
    std::lock_guard lock(logMutex_);
    if (packetLogRecords_.size() >= kMaxLogRecords) {
        packetLogRecords_.erase(packetLogRecords_.begin(),
                                packetLogRecords_.begin() +
                                    static_cast<std::ptrdiff_t>(packetLogRecords_.size() / 2));
    }
    // Debug, not Info: this ring never reaches the shared logger, and the level
    // is only what the panel's severity filter reads. A packet is not a fact
    // about the app, it is a trace of the wire.
    packetLogRecords_.push_back(
        BotLogRecord{core::LogLevel::Debug, std::move(line), now});
    packetLogRevision_.fetch_add(1, std::memory_order_relaxed);
}

std::vector<BotLogRecord> Bot::packetRecords() const {
    std::lock_guard lock(logMutex_);
    return {packetLogRecords_.begin(), packetLogRecords_.end()};
}

void Bot::armPacketCapture(std::chrono::milliseconds lease) {
    connection_.armPacketCapture(lease);
}

void Bot::setPacketLog(const BotConfig::PacketLogSettings& settings) {
    {
        std::lock_guard lock(mutex_);
        config_.packetLog = settings;
    }
    applyPacketGates(settings);
}

void Bot::clearLog() {
    std::lock_guard lock(logMutex_);
    logRecords_.clear();
    gameLogRecords_.clear();
    packetLogRecords_.clear();
    messageLogRevision_.fetch_add(1, std::memory_order_relaxed);
    packetLogRevision_.fetch_add(1, std::memory_order_relaxed);
}

core::Status Bot::resolveCredentials(BotCredentials& out) const {
    out.username = config_.username;
    out.password = config_.password;
    out.serverOverride = config_.serverOverride;
    out.rid = config_.clientRid;
    out.mac = config_.clientMac;
    out.wk = config_.clientWk;
    out.protocolOverride = config_.clientProtocol;
    out.platform = config_.clientPlatform;

    // A browser-obtained ltoken takes precedence: the Google flow never sees the
    // password, so when one is stored this bot does not need credentials at all.
    if (!config_.ltokenKey.empty() && secureStorage_ != nullptr) {
        const Result<std::string> storedToken = secureStorage_->load(config_.ltokenKey);
        if (!storedToken.hasError()) {
            out.ltoken = storedToken.value();
        }
    }

    // A stored token can be a bare ltoken, a `token|rid|mac|wk` record, or a
    // keyed provider record. Recognising the provider shape here is what selects
    // the checktoken-first path in BotConnection::connect; a bare token stays a
    // plain ltoken login.
    if (!out.ltoken.empty()) {
        if (looksLikeProviderToken(out.ltoken)) {
            static_cast<void>(parseProviderToken(out.ltoken, out));
        } else {
            // A bare token (the Google flow) must be marked as such. Without
            // this the kind stayed the default `Credentials`, tokenOnly() was
            // false, and the bot fell through to the password check and failed
            // with "bot has no password" even though a token was loaded.
            out.kind = BotCredentials::Kind::Ltoken;
        }
    }

    if (out.tokenOnly()) {
        return Status::ok();
    }

    if (out.password.empty() && secureStorage_ != nullptr) {
        const std::string key = config_.credentialKey.empty()
                                    ? ("bot." + (out.username.empty() ? std::string("default")
                                                                       : out.username))
                                    : config_.credentialKey;
        Result<std::string> stored = secureStorage_->load(key);
        if (!stored.hasError()) {
            out.password = stored.value();
        }
    }
    if (out.username.empty()) {
        return Error(ErrorCode::BOT_CREDENTIALS_MISSING, "bot has no username")
            .with("bot", name_);
    }
    if (out.password.empty()) {
        return Error(ErrorCode::BOT_CREDENTIALS_MISSING, "bot has no password (and none is stored)")
            .with("bot", name_);
    }
    return Status::ok();
}

core::Status Bot::start(std::string_view reconnectWorld, const LoginPreflight& preflight) {
    log(core::LogLevel::Info, "bot %u (%s) start() called", id_, name_.c_str());
    // Refused *before* anything is reset: a login attempt still finishing (its
    // Stop was requested but its worker is inside a web step, up to the 20 s
    // HTTP timeout) owns the flags below. Clearing them or clearing its stop
    // request is what let two logins for one bot run at once -- the second
    // kicked the first with "ALREADY ON?!" while both shared one socket.
    if (loginInFlight_.exchange(true)) {
        log(core::LogLevel::Warn,
            "bot %u (%s): the previous login attempt is still finishing; refusing this Start",
            id_, name_.c_str());
        return Error(ErrorCode::ALREADY_RUNNING,
                     "a login attempt is still finishing; try again in a moment")
            .with("bot", name_);
    }
    struct FlightGuard {
        std::atomic<bool>& flag;
        ~FlightGuard() { flag.store(false); }
    } flightGuard{loginInFlight_};
    // A fresh session: whatever the previous logon did, this one starts from
    // "nothing has answered the logon yet".
    logonHandled_.store(false);
    clearMalady();
    worldRetryCount_ = 0;
    waitingForRedirectedMap_.store(false);
    worldHandshakeFailed_.store(false);
    modSpawnsThisSession_.store(0);
    pendingModDisconnect_.store(false);
    {
        // A fresh session joins nothing on its own: a world the previous session
        // asked for must not be picked up again by this one.
        const std::lock_guard lock(warpMutex_);
        pendingWarpWorld_.clear();
        if (!reconnectWorld.empty() && reconnectWorld.size() <= 32 &&
            std::all_of(reconnectWorld.begin(), reconnectWorld.end(), [](unsigned char c) {
                return c >= 0x20 && c <= 0x7e;
            })) {
            pendingWarpWorld_ = reconnectWorld;
        }
    }
    // A fresh session: the previous one may have been ended by the server, and
    // neither the recorded refusal nor a token request belongs to this login.
    tokenRefreshUsed_.store(false);
    tokenRefreshRequested_.store(false);
    characterState_.store(0);
    characterVelocity_.store(0.0f);
    characterGravity_.store(0.0f);
    characterJumpSpeed_.store(0.0f);
    {
        const std::lock_guard lock(serverTextMutex_);
        pendingRefusal_.reset();
        lastServerLog_.clear();
    }
    // A fresh session is not a tutorial session until the server flags it; the
    // flag arrives right after enter_game, not at connect time.
    ftueActive_.store(false);
    tutorialRefused_.store(false);
    tutorialWarped_.store(false);
    tutorialQueued_.store(false);
    tutorialNextRetryAtMs_.store(0);
    {
        const std::lock_guard lock(tutorialMutex_);
        tutorialCompletions_.clear();
        tutorialProgress_.reset();
        seedDiaryShown_ = false;
        tutorialWelcomePopup_ = false;
    }
    if (state_.load() == BotState::InWorld || connection_.connected()) {
        return Error(ErrorCode::ALREADY_RUNNING, "bot is already running").with("bot", name_);
    }
    if (startStopped_.load()) {
        return Error(ErrorCode::BOT_LOGIN_FAILED,
                     "this bot was refused permanently; fix its credentials or configuration "
                     "before starting it again")
            .with("bot", name_);
    }

    // Cooldown after a failed login. Growtopia soft-limits an account that logs
    // in too often, and the failure it produces ("the server never accepted the
    // login") is easy to hit by hammering Reconnect: each try resets nothing on
    // the server side and the window never closes. Refusing inside the cooldown
    // is what breaks the loop, and it says how long is left rather than looking
    // like another silent failure.
    const uint64_t now = nowMs();
    const uint64_t allowedAt = startCooldownUntilMs_.load();
    if (allowedAt != 0 && now < allowedAt) {
        const uint64_t secondsLeft = (allowedAt - now + 999) / 1000;
        // A press here sends nothing, so it used to log nothing either and the
        // log simply stopped -- which reads as a hung Start button. Say that
        // nothing was sent and how long is left, and put it where the panel
        // already shows a bot's last failure.
        log(core::LogLevel::Warn,
            "bot %u (%s) is cooling down after a refused login: %llu s left, nothing sent", id_,
            name_.c_str(), static_cast<unsigned long long>(secondsLeft));
        {
            std::lock_guard lock(mutex_);
            lastError_ = "wait " + std::to_string(secondsLeft) + "s before trying to log in again";
        }
        // The automatic reconnect loop keys off the state: `finishAutoReconnect`
        // reschedules only when the bot is still offline afterwards. A refusal
        // that left `Created` (set by `reconnect()`) or `Disconnected`/requested
        // behind would read as "the retry worked" and the attempt would be
        // dropped, so the bot never came back after its cooldown expired.
        setState(BotState::Error);
        return Error(ErrorCode::BOT_ACTION_RATE_LIMITED, "login is cooling down")
            .with("retry_after_ms", std::to_string(allowedAt - now))
            .with("bot", name_)
            .with("message", "wait " + std::to_string(secondsLeft) +
                                 "s before trying to log in again");
    }

    BotCredentials credentials;
    core::Status status = resolveCredentials(credentials);
    if (!status.isOk()) {
        {
            std::lock_guard lock(mutex_);
            lastError_ = status.error().toString();
        }
        setState(BotState::Error);
        log(core::LogLevel::Error, "bot %u (%s) has no usable credentials: %s", id_, name_.c_str(),
            status.error().toString().c_str());
        if (bus_ != nullptr) {
            bus_->publish(std::make_shared<BotErrorEvent>(id_, name_, status.error()));
        }
        return status;
    }

    startedAtMs_.store(nowMs());
    setState(BotState::Connecting);

    // Here, and only here: a stop aimed at the previous session must not outlive
    // it, and a stop pressed from this point on must survive into the gate wait
    // (where it is what cancels the attempt) and into performLogin(). Clearing it
    // inside connectOnce instead is what let a queued login proceed after Stop.
    connection_.clearStopRequest();
    if (preflight) {
        status = preflight();
    } else {
        const auto route=configSnapshot();
        if(route.hasProxy()) {
            ProxyEntry proxy;proxy.host=route.proxyHost;proxy.port=route.proxyPort;proxy.user=route.proxyUser;
            const auto checked=checkProxyFast(proxy,route.proxyPassword);
            if(!checked.tcpOk || !checked.udpOk)
                status=Error(ErrorCode::PROXY_UNREACHABLE,"Proxy startup check failed: "+checked.detail);
        }
    }
    if (!status.isOk()) {
        { std::lock_guard lock(mutex_); lastError_ = status.error().toString(); }
        if (status.error().code() != ErrorCode::BOT_DISCONNECTED) setState(BotState::Error);
        return status;
    }
    if (connection_.stopRequested()) return Error(ErrorCode::BOT_DISCONNECTED, "Login stopped during proxy check");
    // One entry per Start, including the reconnect a token refresh does: this is
    // the count the server keeps.
    recordLoginAttempt();
    balanceKnown_.store(false);
    serverInventoryCapacity_.store(0);
    inventory_.clear();
    status = connection_.connect(credentials);
    if (!status.isOk()) {
        {
            std::lock_guard lock(mutex_);
            lastError_ = status.error().toString();
        }
        // A Stop/Disconnect that landed while the login was in flight comes back
        // as BOT_DISCONNECTED. That is the user's decision, not a failure: Bot::stop
        // already set Disconnected, and overwriting it with Error plus a cooldown
        // is what made the UI report "rate limited" for a bot the user had just
        // stopped -- and then refuse the next Start for five seconds.
        if (status.error().code() == ErrorCode::BOT_DISCONNECTED) {
            log(core::LogLevel::Info, "bot %u (%s) login stopped by the user", id_, name_.c_str());
            return status;
        }
        setState(BotState::Error);
        // A failed login starts a cooldown. The server soft-limits an account
        // that retries immediately, and the failure looks identical whether the
        // account is rate limited or the network blipped, so the safe answer is
        // to wait.
        //
        // When the game server named a reason (Mori's logon_fail categories), the
        // wait is that reason's: 2FA 120 s, overload 30 s, too-many-logins 5 s,
        // maintenance 600 s, and an update / wrong password stops the bot
        // outright. Otherwise the wait grows on each consecutive failure up to a
        // cap, which is the generic backoff for an unnamed failure.
        game::LoginCooldown refusal = connection_.refusalCooldown();
        if (refusal.kind.empty() && status.error().code() == ErrorCode::BOT_ACTION_RATE_LIMITED) {
            for (const auto& [key, value] : status.error().context()) {
                if (key != "retry_after_seconds") continue;
                uint32_t seconds = 0;
                const auto parsed = std::from_chars(value.data(), value.data() + value.size(), seconds);
                if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && seconds != 0) {
                    refusal = {"rate_limited", seconds, false, "the web login server asked us to slow down", {}};
                }
                break;
            }
        }
        // The kind shown in the UI. A named game-server refusal carries its own;
        // an unnamed failure is classified from the error text so a dead proxy
        // reads as "proxy" rather than a bare "error".
        std::string holdKind = refusal.kind;
        // The server's own words win over the category label: they carry the
        // unban duration and the reason, neither of which a label can. Falls back
        // to the label's reason when the refusal had no message text.
        std::string holdReason = refusal.detail.empty() ? refusal.reason : refusal.detail;
        if (holdKind.empty()) {
            const std::string text = lower(status.error().toString());
            if (text.find("socks5") != std::string::npos || text.find("proxy") != std::string::npos) {
                holdKind = "proxy";
                holdReason = "the proxy could not carry the login";
            } else if (text.find("server_data") != std::string::npos ||
                       text.find("could not be reached") != std::string::npos ||
                       text.find("network") != std::string::npos) {
                holdKind = "network";
                holdReason = "the login server could not be reached";
            } else {
                holdKind = "rate_limited";
                holdReason = "login failed; backing off";
            }
        }
        if (refusal.stop) {
            startCooldownUntilMs_.store(0);
            startStopped_.store(true);
            setLoginHold(holdKind, holdReason, 0);
            if (holdKind == "banned") setState(BotState::Banned);
            log(core::LogLevel::Error, "bot %u (%s) login refused permanently: %s", id_,
                name_.c_str(), refusal.reason.c_str());
            if (bus_ != nullptr) {
                bus_->publish(std::make_shared<BotErrorEvent>(id_, name_, status.error()));
            }
            return Error(ErrorCode::BOT_LOGIN_FAILED, refusal.reason);
        }
        uint64_t cooldown = 0;
        if (refusal.seconds > 0) {
            cooldown = static_cast<uint64_t>(refusal.seconds) * 1000;
            startFailures_.store(0);  // a named refusal is not a generic streak
            log(core::LogLevel::Warn, "bot %u (%s) login failed (%s); next attempt in %u s", id_,
                name_.c_str(), refusal.reason.c_str(), refusal.seconds);
        } else {
            startFailures_.fetch_add(1);
            const uint64_t shift = std::min<uint64_t>(startFailures_.load() - 1, 5);  // cap 32x
            cooldown = std::min<uint64_t>(kStartCooldownBaseMs << shift, kStartCooldownMaxMs);
            log(core::LogLevel::Warn,
                "bot %u (%s) login failed; next attempt allowed in %llu s: %s", id_, name_.c_str(),
                static_cast<unsigned long long>(cooldown / 1000),
                status.error().toString().c_str());
        }
        startCooldownUntilMs_.store(nowMs() + cooldown);
        setLoginHold(holdKind, holdReason, cooldown == 0 ? 0 : wallNowMs() + cooldown);
        // The reason is logged here rather than only stored in `lastError_`.
        //
        // Without it the log showed "authenticating -> error" and stopped, with
        // no indication of why. Every login failure looks identical from the
        // outside: a wrong password, a refused proxy and a dead endpoint all
        // produce the same two lines, and the one thing needed to act on it is
        // missing. `lastError_` is still set — this is in addition, not instead.
        log(core::LogLevel::Error, "bot %u (%s) failed to start: %s", id_, name_.c_str(),
            status.error().toString().c_str());
        if (bus_ != nullptr) {
            bus_->publish(std::make_shared<BotErrorEvent>(id_, name_, status.error()));
        }
        return status;
    }

    // A login that got through resets the failure streak, so an occasional blip
    // does not leave a long cooldown behind it.
    startFailures_.store(0);
    startCooldownUntilMs_.store(0);
    startStopped_.store(false);
    clearLoginHold();

    // A Stop can land between the logon being accepted and here. Honouring it is
    // what keeps a stopped bot from becoming a live socket with no reactor.
    if (connection_.stopRequested()) {
        return stop(DisconnectReason::UserRequest);
    }

    if (players_.localNetId() == 0) {
        // The local net id arrives with SetLocalPlayerData; until then use a
        // provisional negative id so packets can still be correlated.
        players_.setLocalPlayer(-1);
    }

    setState(BotState::Connected);

    // A refreshed ltoken supersedes the stored one: the server renewed it during
    // connect, so the session token is the live one and the stored one is stale.
    // Persisting it stops the next start from refreshing from an already-rotated
    // token. Only for a bot whose credential *is* an ltoken.
    //
    // A provider record is deliberately excluded. It is a refresh token plus the
    // device identity (rid/mac/wk/platform), and the token checktoken hands back
    // is an ephemeral session credential, not a replacement for it. Writing that
    // session token over the record destroyed the identity: the next start had
    // no rid/mac to refresh with, so the account came back as an unknown device
    // (or the stored refresh token was simply gone). `credentials.ltoken` for a
    // provider bot is `provider.token`, so the inequality below was true on
    // every single provider login.
    if (!config_.ltokenKey.empty() && secureStorage_ != nullptr && !credentials.isProvider()) {
        const std::string liveToken = connection_.session().token;
        if (!liveToken.empty() && liveToken != credentials.ltoken) {
            const core::Status saved = secureStorage_->store(config_.ltokenKey, liveToken);
            if (saved.isOk()) {
                log(core::LogLevel::Debug, "bot %u stored the refreshed ltoken", id_);
            }
        }
    }

    // No automatic world join on login (owner decision, 2026-10-18): a start
    // connects and stays at Connected; entering a world is an explicit warp.
    // The auto-join of config_.world used to live here and in acceptLogon.
    log(core::LogLevel::Info, "bot %u: connected; no world join on login (warp manually)", id_);

    // Do not start the ENet service thread until enter_game (sent inside
    // performLogin) is behind us. ENet host/peer operations are not
    // thread-safe; starting the reactor first races enet_host_service()
    // against enet_peer_send() here.
    connection_.start();
    // A Stop that landed in the instant between the logon being accepted and the
    // reactor starting leaves that reactor refusing to run. Reporting Connected
    // here would be a session with a live socket and nobody servicing it, which is
    // the exact state a user cannot escape short of restarting the app.
    if (connection_.stopRequested()) {
        return stop(DisconnectReason::UserRequest);
    }
    return Status::ok();
}

core::Status Bot::stop(DisconnectReason reason) {
    return stopSession(reason, false);
}

core::Status Bot::stopSession(DisconnectReason reason, bool keepAutomation) {
    stopChatSpam();
    worldHandshakeFailed_.store(false);
    waitingForRedirectedMap_.store(false);
    factoryResumePending_.store(false);
    if (automation_ && !keepAutomation) {
        automation_->cancelAll();
    }
    connection_.disconnect(reason);
    clearItemDialogs();
    {
        const std::lock_guard lock(dialogMutex_);
        lastDialog_.name.clear();
        pendingLockAccessFields_.clear();
        pendingLockAccessUntil_ = 0;
    }
    clearMalady();
    world_.reset("");
    players_.clear();
    // The bag belongs to the session that carried it. Keeping it after a
    // disconnect showed a stale inventory on a bot that is no longer logged in,
    // and the next login's SendInventoryState replaces it anyway.
    serverInventoryCapacity_.store(0);
    inventory_.clear();
    setState(BotState::Disconnected);
    disconnectReason_.store(reason);
    return Status::ok();
}

core::Status Bot::reconnect(bool automatic, const LoginPreflight& preflight) {
    const BotState previous = state_.load();
    const bool resumeFactory = factoryResumePending_.load() ||
        (automation_ && automation_->hasTaskNamed("factory"));
    stopSession(DisconnectReason::UserRequest, automation_ && automation_->reconnectPending());
    if (resumeFactory) factoryResumePending_.store(true);
    // The pacing deadlines belong to the session that just died. Carrying them
    // over would make the first action after a reconnect refused for a delay
    // that has no reason to still apply.
    pacer_.reset(nowMs());
    setState(previous == BotState::Error ? BotState::Created : previous);
    return start(automatic ? configSnapshot().autoReconnectWorld : std::string{}, preflight);
}

bool Bot::suspendAutomationForReconnect() {
    const std::string& resumeWorld = autoBuyPackRun_.phase != AutoBuyPackRun::Phase::Idle
        ? autoBuyPackRun_.origin : world_.name();
    return automation_ && configSnapshot().autoReconnect &&
           automation_->suspendForReconnect(resumeWorld);
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------

core::Status Bot::executeAction(const ActionRequest& request, ActionResult& result) {
    switch (request.type) {
    case ActionType::Move:
    case ActionType::Walk:
        return walkTo(request.x, request.y);
    case ActionType::Punch:
        return punch(request.x, request.y);
    case ActionType::Place:
        return place(request.x, request.y, static_cast<uint16_t>(request.value));
    case ActionType::Collect: {
        // Walking onto a tile collects the item that sits on it.
        core::Status status = walkTo(request.x, request.y);
        if (status.isOk()) {
            result.detail = "collected by walking onto the tile";
        }
        return status;
    }
    case ActionType::Drop:
        return drop(static_cast<uint16_t>(request.value));
    case ActionType::Wear:
        return wear(static_cast<uint16_t>(request.value), 0);
    case ActionType::Say:
        return say(request.text);
    case ActionType::JoinWorld:
        return joinWorld(request.text);
    case ActionType::LeaveWorld:
        return leaveWorld();
    }
    return Error(ErrorCode::NOT_IMPLEMENTED, "unsupported action type");
}

core::Status Bot::gate(ActionKind kind) {
    const uint64_t now = nowMs();
    if (pacer_.allow(kind, now)) {
        return Status::ok();
    }
    const uint64_t wait = pacer_.readyAt(kind) > now ? pacer_.readyAt(kind) - now : 0;
    return Error(ErrorCode::BOT_ACTION_RATE_LIMITED,
                 std::string("action paced: ") + toString(kind) + " is not due yet")
        .with("kind", toString(kind))
        .with("retry_after_ms", std::to_string(wait));
}

core::Status Bot::moveTo(int32_t x, int32_t y) {
    if (!hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "bot has no world loaded");
    }
    // Pacing first, before anything is sent: a refused action must not have
    // half-happened. The same gate is in sendTileAction, say, drop and wear, so
    // every verb the server rate limits goes through exactly one check.
    const core::Status paced = gate(ActionKind::Walk);
    if (!paced.isOk()) {
        return paced;
    }
    const game::Player* player = players_.local();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player");
    }
    const int32_t dx = x - player->x;
    const int32_t dy = y - player->y;
    if (dx == 0 && dy == 0) {
        return Status::ok();
    }

    setActivity(ActivityState::Moving);
    // The retail client's walk target is `tile * 32 + 2` in y, not the bare
    // tile edge: every standing/walking State packet in the 2026-10-18 capture
    // has that offset (f8=(2592.00,738.00) for tile 81,23), and both reference
    // clients walk with `vector_y + 2.0` (Mori core.rs::walk, GTBot-JS
    // client.js::walk). Zephyr sent the edge, and a move the server will not
    // accept looks exactly like a bot that never walks.
    const float dropY = static_cast<float>(y) * 32.0f + 2.0f;
    const protocol::GameUpdatePacket update = protocol::GameUpdatePacket::playerUpdate(
        localPlayerNetId(), static_cast<float>(x) * 32.0f, dropY, dx + dy);
    core::Status status = connection_.sendUpdate(update);
    if (status.isOk()) {
        // The model keeps the same pixel the server was just told, so the next
        // tile action and the next State packet carry the canonical position
        // instead of the 2 px high one.
        static_cast<void>(players_.updatePosition(localPlayerNetId(), static_cast<float>(x) * 32.0f,
                                                  dropY, directionToward(player->x, x), 0,
                                                  game::PlayerState::Walking));
    }
    return status;
}

core::Status Bot::moveManual(float x, float y, int32_t facing, game::PlayerState state) {
    if (!hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "bot has no world loaded");
    }
    const int32_t netId = localPlayerNetId();
    if (netId <= 0) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player");
    }
    const auto packet = protocol::GameUpdatePacket::playerUpdate(netId, x, y, facing == 1 ? -1 : 1);
    const auto status = connection_.sendUpdate(packet);
    if (status.isOk()) {
        static_cast<void>(players_.updatePosition(netId, x, y, facing, 0, state));
    }
    return status;
}

core::Status Bot::walkTo(int32_t x, int32_t y, uint16_t avoidItem) {
    if (!hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "bot has no world loaded");
    }
    const game::Player* player = players_.local();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player");
    }
    if (player->x == x && player->y == y) {
        return Status::ok();
    }

    PathRequest request;
    request.startX = player->x;
    request.startY = player->y;
    request.goalX = x;
    request.goalY = y;
    // The node budget is the pathfinder's safety valve on a huge world, and it
    // comes from the configuration file (bots.pathfinding_max_nodes).
    request.maxNodes = config_.pathfindingMaxNodes;
    if (avoidItem != 0) {
        request.avoidTilesWithItems = true;
        request.itemToAvoid = avoidItem;
    }
    Result<PathResult> path = Pathfinder::find(world_.world(), request);
    if (path.hasError()) {
        return path.error();
    }
    if (path.value().empty()) {
        return Error(ErrorCode::PATHFIND_FAILED, "path to the target is empty");
    }

    // The path includes the start tile; skip it.
    //
    // A paced-out step ends the walk with BOT_ACTION_RATE_LIMITED rather than
    // an error the caller has to interpret. Progress is not lost: the player's
    // position advanced, so the caller's retry recomputes the path from where
    // the bot actually is and only walks what is left.
    const uint64_t epoch = positionEpoch_.load();
    for (size_t i = 1; i < path.value().nodes.size(); ++i) {
        // A precomputed path belongs to the position it was built for. If the
        // server moved the bot mid-walk, every remaining node is for a journey
        // the bot is no longer on (Mori aborts and replans here).
        if (positionEpoch_.load() != epoch) {
            setActivity(ActivityState::Moving);
            return Error(ErrorCode::BOT_PATH_INVALIDATED,
                         "the server moved the bot mid-path; the path was cancelled");
        }
        core::Status status = moveTo(path.value().nodes[i].x, path.value().nodes[i].y);
        if (!status.isOk()) {
            if (status.error().code() == ErrorCode::BOT_ACTION_RATE_LIMITED) {
                setActivity(ActivityState::Moving);
                return status;
            }
            return status;
        }
    }
    setActivity(ActivityState::Idle);
    return Status::ok();
}

core::Status Bot::walkPath(int32_t x, int32_t y) {
    if (!hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "bot has no world loaded");
    }
    const game::Player* start = players_.local();
    if (start == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player");
    }
    if (start->x == x && start->y == y) {
        stopWalk();
        return Status::ok();
    }

    // A walk is a destination, not one step: the target is remembered and
    // pumpWalk sends at most one step per tick. It used to be a synchronous
    // loop, which could only ever send one tile -- the walk pacer's 500 ms is
    // longer than the loop needs to ask for step two, so the second step was
    // refused with BOT_ACTION_RATE_LIMITED and the loop returned the refusal.
    // One click bought exactly one tile, which is why walking meant clicking
    // repeatedly.
    {
        const std::lock_guard lock(walkMutex_);
        walkActive_ = true;
        walkTargetX_ = x;
        walkTargetY_ = y;
        walkWorld_ = world_.name();
        walkDigX_ = -1;
        walkDigY_ = -1;
        walkDigTries_ = 0;
        walkDigBudget_ = 0;
    }
    // Nothing that caches tile lists may keep running: the user just said where
    // the bot should be, and a farm would fight this walk for every step. The
    // same rule warp() follows.
    if (automation_) {
        automation_->cancelAll();
    }
    // The first step goes out now rather than on the next tick.
    return pumpWalk();
}

void Bot::stopWalk() {
    const std::lock_guard lock(walkMutex_);
    walkActive_ = false;
    walkWorld_.clear();
    walkDigX_ = -1;
    walkDigY_ = -1;
    walkDigTries_ = 0;
    walkDigBudget_ = 0;
    setActivity(ActivityState::Idle);
}

bool Bot::walking() const {
    const std::lock_guard lock(walkMutex_);
    return walkActive_;
}

core::Status Bot::pumpWalk() {
    int32_t targetX = 0;
    int32_t targetY = 0;
    {
        const std::lock_guard lock(walkMutex_);
        if (!walkActive_) {
            return Status::ok();
        }
        if (walkWorld_ != world_.name()) {
            // The world was left or replaced while the walk was in flight. Its
            // coordinates mean nothing here, so the destination is dropped
            // rather than walked to in a different world.
            walkActive_ = false;
            walkWorld_.clear();
            setActivity(ActivityState::Idle);
            return Status::ok();
        }
        targetX = walkTargetX_;
        targetY = walkTargetY_;
    }

    const game::Player* player = players_.local();
    if (player == nullptr) {
        stopWalk();
        return Status::ok();
    }
    if (player->x == targetX && player->y == targetY) {
        stopWalk();
        return Status::ok();
    }

    Result<PathResult> path = Pathfinder::findDirectional(world_.world(), player->x, player->y,
                                                          targetX, targetY,
                                                          config_.pathfindingMaxNodes,
                                                          config_.digThroughBlocks);
    if (path.hasError()) {
        stopWalk();
        return path.error();
    }
    if (path.value().nodes.size() < 2) {
        stopWalk();
        return Error(ErrorCode::PATHFIND_FAILED, "path to the target is empty");
    }

    const PathNode& step = path.value().nodes[1];
    // The route crosses a block the fist can clear, so break it instead of
    // stepping. The destination is kept: the tile clears on the server's own
    // tile echo and the next tick re-plans from the live position, so a route
    // through ten dirt tiles is ten punches and ten walks with no state here.
    // Riding `punch` reuses the Tile pacer, the reach check and the fist id.
    core::Status status;
    if (world_.world().canTraverse(player->x, player->y, step.x, step.y)) {
        status = moveTo(step.x, step.y);
    } else {
        if (!config_.digThroughBlocks || !world_.world().isDiggable(step.x, step.y)) {
            stopWalk();
            return Error(ErrorCode::BOT_PATH_INVALIDATED, "the next tile is no longer traversable");
        }
        // A punch is fire and forget, so the tile still standing is the only
        // evidence it will not break. The block's own health bounds how many
        // punches it can need -- every hit deals at least one damage -- so the
        // bound is that health rather than a flat number: four was already one
        // short of Dirt (18 health, 6 a hit) once a hit landed, and far short of
        // Rock (60). Retrying past it would be a punch every pacer interval
        // forever, which is the traffic pattern the pacer exists to prevent.
        //
        // The budget is captured once per block and never recomputed: tileHealth
        // returns the *remaining* health, so deriving the cap from it again on
        // the next tick would shrink the budget faster than the landed punches
        // accumulate and abandon a block that was still going to break.
        int32_t tries = 0;
        int32_t budget = 0;
        {
            const std::lock_guard lock(walkMutex_);
            if (walkDigX_ != step.x || walkDigY_ != step.y) {
                walkDigX_ = step.x;
                walkDigY_ = step.y;
                walkDigTries_ = 0;
                // The budget is the number of **hits** the block needs, not its
                // health: a fist does six damage a hit (the 2026-10-18 capture),
                // so an 18 health block takes three. The health was the budget
                // before, which meant eighteen punches at a block that broke
                // after three -- and, worse, eighteen punches at a block the
                // server refuses to break at all (a tile this bot has no rights
                // to). Repeating a punch on a tile the server ignores is what
                // the anti-cheat reads as an attack, and it is what cost the
                // owner an account.
                const int32_t health = std::max<int32_t>(0, world_.world().tileHealth(step.x, step.y));
                walkDigBudget_ = std::max<int32_t>(4, (health + kFistDamagePerHit - 1) / kFistDamagePerHit);
            }
            tries = walkDigTries_;
            budget = walkDigBudget_;
        }
        if (tries >= budget) {
            stopWalk();
            return Error(ErrorCode::BOT_PATH_INVALIDATED, "the block in the way would not break")
                .with("tile", std::to_string(step.x) + ',' + std::to_string(step.y));
        }
        status = punch(step.x, step.y);
        if (!pacedOut(status)) {
            // A paced refusal sent nothing and lost nothing, so it must not spend
            // a punch the block never received.
            const std::lock_guard lock(walkMutex_);
            ++walkDigTries_;
        }
    }
    if (status.isOk()) {
        setActivity(ActivityState::Moving);
    } else if (!pacedOut(status)) {
        // A paced refusal is a wait: the target is still valid and the next tick
        // retries it. Anything else means this destination cannot be reached, and
        // holding on to it would retry a dead walk forever.
        stopWalk();
    }
    return status;
}

namespace {
// Retail tile wrench action, captured with item 32.
constexpr int32_t kWrenchItemId = 32;
// How far from the player's own tile a target may be, used only until the
// server says otherwise. SetCharacterState (0x14) reports the account's real
// build and punch range, and the client's own default is *smaller* than this
// was, so the old hardcoded four sent punches past the bound the retail client
// polices as LONG_PUNCH_HACK (gtools `docs/02_packet:161`).
constexpr int32_t kDefaultTileReach = 4;
// jump_count and animation_type are each a range biased by 126: gtools
// `proxy/state.py:586` decodes `jump_count - 128 + 2` and `animation_type -
// 128 + 2`, Mori `bot/core.rs` uses `- 126`, and those are the same number.
constexpr int32_t kRangeBias = 126;
// A player's collision box is 20 px inside its 32 px tile, so standing more
// than 12 px into the tile means the box no longer reaches the neighbour on
// that side and a target one tile further is within reach. gtools `in_range`
// (`extension/client/sdk_utils.py:404`) subtracts exactly this, measured on the
// pixel position rather than on tile centres.
constexpr float kStandingEdgePixels = 12.0f;
} // namespace

bool Bot::tileInReach(float worldX, float worldY, int32_t fromX, int32_t fromY, int32_t tileX,
                      int32_t tileY, int32_t reach) {
    int32_t dx = std::abs(tileX - fromX);
    int32_t dy = std::abs(tileY - fromY);
    // The player's own offset inside its tile, in world pixels.
    const float relX = worldX - static_cast<float>(fromX) * 32.0f;
    const float relY = worldY - static_cast<float>(fromY) * 32.0f;
    if (relX > kStandingEdgePixels && tileX > fromX) {
        dx = std::max(0, dx - 1);
    }
    if (relY > kStandingEdgePixels && tileY > fromY) {
        dy = std::max(0, dy - 1);
    }
    return dx <= reach && dy <= reach;
}

bool Bot::inPunchReach(int32_t tileX, int32_t tileY) const {
    const game::Player* player = players_.local();
    if (player == nullptr) return false;
    const int32_t reported = punchRange_.load();
    const int32_t reach = reported > 0 ? reported : kDefaultTileReach;
    return tileInReach(player->worldX, player->worldY, player->x, player->y, tileX, tileY, reach);
}

core::Status Bot::sendTileAction(int32_t fromX, int32_t fromY, int32_t tileX, int32_t tileY,
                                 int32_t itemId, bool punch, bool ovenIngredient) {
    const core::Status paced = gate(ActionKind::Tile);
    if (!paced.isOk()) {
        return paced;
    }
    // The reach the server reported wins over the fallback: it is per account
    // (a build/punch range mod changes it) and the client default is smaller.
    const int32_t reported = punch ? punchRange_.load() : buildRange_.load();
    const int32_t reach = reported > 0 ? reported : kDefaultTileReach;

    const game::Player* player = players_.local();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player");
    }
    // The reach is measured from the player's own tile, and both packets carry
    // the player's world pixel position alongside the absolute target tile,
    // because the server only trusts the pair together.
    if (!tileInReach(player->worldX, player->worldY, fromX, fromY, tileX, tileY, reach)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "target tile is out of reach")
            .with("reach", std::to_string(reach))
            .with("tile", std::to_string(tileX) + "," + std::to_string(tileY));
    }
    const float worldX = player->worldX;
    const float worldY = player->worldY;
    if (ovenIngredient) {
        return connection_.sendUpdate(
            protocol::GameUpdatePacket::tileChangeRequest(worldX, worldY, tileX, tileY, itemId));
    }

    const std::vector<protocol::GameUpdatePacket> packets =
        protocol::GameUpdatePacket::tileAction(worldX, worldY, tileX, tileY, itemId, punch);
    for (const protocol::GameUpdatePacket& packet : packets) {
        const core::Status status = connection_.sendUpdate(packet);
        if (!status.isOk()) {
            return status;
        }
    }
    return core::Status::ok();
}

core::Status Bot::addOvenIngredient(int32_t x, int32_t y, uint16_t item) {
    if (!hasWorld() || state() != BotState::InWorld || items_ == nullptr)
        return Error(ErrorCode::BOT_NO_WORLD, "Join the oven world before cooking.");
    if (!inventory_.has(item)) return Error(ErrorCode::ITEM_NOT_FOUND, "Ingredient is missing.");
    const game::Player* player = localPlayer();
    if (player == nullptr) return Error(ErrorCode::PLAYER_NOT_FOUND, "No local player.");
    {
        const auto& world = world_.world();
        const auto lock = world.readGuard();
        const auto* tile = world.tile(x, y);
        if (tile == nullptr || !game::cooking::isSupportedOven(*tile, *items_))
            return Error(ErrorCode::INVALID_ARGUMENT, "Target is not a supported oven.");
    }
    return sendTileAction(player->x, player->y, x, y, item, false, true);
}

core::Status Bot::sendFishAction(int32_t tileX, int32_t tileY, int32_t baitItemId, bool reel) {
    const core::Status paced = gate(ActionKind::Tile);
    if (!paced.isOk()) {
        return paced;
    }
    const game::Player* player = players_.local();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player");
    }
    const float worldX = player->worldX;
    const float worldY = player->worldY;
    const std::vector<protocol::GameUpdatePacket> packets =
        protocol::GameUpdatePacket::fishAction(worldX, worldY, tileX, tileY, baitItemId, reel);
    for (const protocol::GameUpdatePacket& packet : packets) {
        const core::Status status = connection_.sendUpdate(packet);
        if (!status.isOk()) {
            return status;
        }
    }
    return core::Status::ok();
}

core::Status Bot::punch(int32_t x, int32_t y, bool approach) {
    if (!hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "bot has no world loaded");
    }
    const game::Player* player = players_.local();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player");
    }
    if (approach && !Pathfinder::isAdjacent(world_.world(), player->x, player->y, x, y)) {
        // Walk next to the target first, then punch.
        core::Status status = walkTo(x + (x >= player->x ? -1 : 1), y);
        if (!status.isOk()) {
            return status;
        }
    }

    // walkTo() may update the local player while it is running. Do not reuse
    // the pre-walk tile when constructing the action; the server validates the
    // player pixel position and the player tile together.
    player = players_.local();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player after walking");
    }

    setActivity(ActivityState::Punching);
    const core::Status status = sendTileAction(player->x, player->y, x, y, protocol::actionId::kFistItemId, true);
    setActivity(ActivityState::Idle);
    return status;
}

[[clang::annotate("obf: mba(prob=40)")]]
core::Status Bot::place(int32_t x, int32_t y, uint16_t itemId, bool approach) {
    if (!hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "bot has no world loaded");
    }
    if (itemId == 0) {
        return Error(ErrorCode::INVALID_ARGUMENT, "place requires an item id");
    }
    if (!inventory_.has(itemId)) {
        return Error(ErrorCode::ITEM_NOT_FOUND, "the bot does not carry that item")
            .with("item", std::to_string(itemId));
    }
    const game::Player* player = players_.local();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player");
    }
    if (approach && !Pathfinder::isAdjacent(world_.world(), player->x, player->y, x, y)) {
        core::Status status = walkTo(x + (x >= player->x ? -1 : 1), y);
        if (!status.isOk()) {
            return status;
        }
    }

    // A placement is more sensitive to the server's build-range validation
    // than a punch. Refresh the player after a walk so both tileAction packets
    // contain the actual post-walk position rather than the pre-walk one.
    player = players_.local();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player after walking");
    }

    inventory_.setSelectedItem(itemId);
    setActivity(ActivityState::Placing);
    const core::Status status =
        sendTileAction(player->x, player->y, x, y, static_cast<int32_t>(itemId), false);
    setActivity(ActivityState::Idle);
    return status;
}

core::Status Bot::refreshItemData() {
    const core::Status sent = connection_.requestItemData();
    if (sent.isOk()) {
        log(core::LogLevel::Info, "bot %u: asked the server to resend the item data", id_);
    }
    return sent;
}

core::Status Bot::drop(uint16_t itemId, uint32_t count) {
    return requestItemDialog(false, itemId, count);
}
core::Status Bot::dropFromInventory(uint16_t itemId, uint32_t limit) {
    if(limit<1 || limit>200) return Error(ErrorCode::INVALID_ARGUMENT,"Inventory drop amount must be 1..200.");
    const auto available=inventory_.countOf(itemId);
    if(available==0) return Error(ErrorCode::ITEM_NOT_FOUND,"The selected inventory item is no longer in the bag.");
    return requestItemDialog(false,itemId,std::min(limit,available),false,true);
}

core::Status Bot::dropProtected(uint16_t itemId, uint32_t count) {
    return requestItemDialog(false, itemId, count, true);
}

bool Bot::isProtectedDrop(const game::DroppedItem& drop) const {
    return ownDrops_.contains(world_.name(),drop) ||
        (fleet_ != nullptr && fleet_->isProtectedDrop(world_.name(), drop));
}
bool Bot::automationOwnsCollection() const {
    const auto task=automation_?automation_->currentTaskName():std::string{};
    return worldSetupSupplyFilter_.load() || task=="auto-cook" || task=="auto-fish" ||
        task=="auto-geiger" || task=="auto-ghost" || task=="plant-harvest" ||
        task=="factory" || task=="farm rotation";
}

void Bot::cancelProtectedDrop(uint16_t itemId) {
    const std::lock_guard lock(itemDialogMutex_);
    if (pendingItemDialog_.protectedDrop && pendingItemDialog_.itemId == itemId)
        pendingItemDialog_ = {};
}

core::Status Bot::collectObject(float objectX, float objectY, uint32_t uid) {
    if (uid == 0) {
        return Error(ErrorCode::INVALID_ARGUMENT, "collect requires an object id");
    }
    if (!hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "bot has no world loaded");
    }
    {
        const auto object = world_.world().droppedItem(uid);
        if (object && isProtectedDrop(*object)) {
            return Error(ErrorCode::INVALID_ARGUMENT, "this drop is reserved by automation");
        }
    }
    // Collection rides the tile clock: it is a tile request in the eyes of the
    // server, and sharing a clock with place/punch is what stops a farm from
    // collecting and planting at the same instant.
    const core::Status paced = gate(ActionKind::Tile);
    if (!paced.isOk()) {
        return paced;
    }
    return connection_.sendUpdate(protocol::GameUpdatePacket::objectActivate(objectX, objectY, uid));
}

core::Status Bot::wear(uint16_t itemId, size_t slot) {
    if (slot >= game::kEquipmentSlots) {
        return Error(ErrorCode::INVALID_ARGUMENT, "equipment slot must be 0..6")
            .with("slot", std::to_string(slot));
    }
    if (!inventory_.has(itemId)) {
        return Error(ErrorCode::ITEM_NOT_FOUND, "the bot does not carry that item")
            .with("item", std::to_string(itemId));
    }
    // The gate comes before the local inventory changes. A refused action must
    // never half-happen: equipping first left the bot's own model showing the
    // item worn while nothing had been sent, until the next inventory blob
    // corrected it. Same order as collectObject, which gates first.
    const core::Status paced = gate(ActionKind::Inventory);
    if (!paced.isOk()) {
        return paced;
    }
    const core::Status equipStatus = inventory_.equip(slot, itemId);
    if (!equipStatus.isOk()) {
        return equipStatus;
    }
    // Wearing is a packet, not a text action. Growtopia has no `action|equip`
    // verb: the client sends an ItemActivateRequest carrying just the item id,
    // and the server works out the slot itself (GrowNest src/bot/core.rs::wear).
    // Sending invented text here is what the old code did and the server drops
    // it on the floor.
    return connection_.sendUpdate(protocol::GameUpdatePacket::itemActivate(itemId));
}

core::Status Bot::unwear(uint16_t itemId) {
    if (itemId == 0) {
        return Error(ErrorCode::INVALID_ARGUMENT, "unwear requires an item id");
    }
    // The same ItemActivateRequest the wear path sends; the server toggles the
    // slot off (Mori core.rs::unwear).
    const core::Status paced = gate(ActionKind::Inventory);
    if (!paced.isOk()) {
        return paced;
    }
    return connection_.sendUpdate(protocol::GameUpdatePacket::itemActivate(itemId));
}

core::Status Bot::trash(uint16_t itemId, uint32_t count) {
    return requestItemDialog(true, itemId, count);
}

core::Status Bot::wrench(int32_t x, int32_t y, bool approach) {
    if (!hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "bot has no world loaded");
    }
    const game::Player* player = players_.local();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player");
    }
    if (approach && !Pathfinder::isAdjacent(world_.world(), player->x, player->y, x, y)) {
        const core::Status status = walkTo(x + (x >= player->x ? -1 : 1), y);
        if (!status.isOk()) {
            return status;
        }
    }
    player = players_.local();
    if (player == nullptr) return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player");
    // A wrench is the wrench item placed with the punch flag unset
    // (Mori core.rs::wrench / wrench_at). sendTileAction owns the pacer.
    return sendTileAction(player->x, player->y, x, y, kWrenchItemId, false);
}

core::Status Bot::wrenchPlayer(uint32_t netId) {
    if (netId == 0) {
        return Error(ErrorCode::INVALID_ARGUMENT, "wrenchPlayer requires a net id");
    }
    const core::Status paced = gate(ActionKind::Tile);
    if (!paced.isOk()) {
        return paced;
    }
    return connection_.sendText(protocol::netid::Text,
                                "action|wrench\n|netid|" + std::to_string(netId) + "\n");
}

core::Status Bot::respawn() {
    if (!hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "bot has no world loaded");
    }
    const core::Status paced = gate(ActionKind::Tile);
    if (!paced.isOk()) {
        return paced;
    }
    return connection_.sendText(protocol::netid::Text, "action|respawn\n");
}

std::vector<std::string> Bot::consumeTutorialCompletions() {
    const std::lock_guard lock(tutorialMutex_);
    return std::move(tutorialCompletions_);
}

std::optional<TutorialProgress> Bot::consumeTutorialProgress() {
    const std::lock_guard lock(tutorialMutex_);
    return std::exchange(tutorialProgress_, std::nullopt);
}

bool Bot::consumeSeedDiaryShown() {
    const std::lock_guard lock(tutorialMutex_);
    const bool shown = seedDiaryShown_;
    seedDiaryShown_ = false;
    return shown;
}

bool Bot::consumeTutorialWelcomePopup() {
    const std::lock_guard lock(tutorialMutex_);
    return std::exchange(tutorialWelcomePopup_, false);
}

core::Status Bot::sendTutorialVerb(std::string_view verb) {
    if (verb.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "sendTutorialVerb requires a verb");
    }
    const core::Status paced = gate(ActionKind::Tile);
    if (!paced.isOk()) {
        return paced;
    }
    // Keep the capture's text bytes, including a newline only when present.
    return connection_.sendText(protocol::netid::Text, std::string(verb));
}

void Bot::noteTutorialStalled(uint64_t nowMs) {
    tutorialQueued_.store(false);
    tutorialNextRetryAtMs_.store(nowMs + kTutorialRetryDelayMs);
}

Bot::ChatMoveCommand Bot::parseChatMoveCommand(std::string_view message) {
    ChatMoveCommand command;
    const std::string_view text = trimView(message);
    if (text.size() < 2 || text.front() != '!') {
        return command;
    }
    // Verb is the first whitespace-delimited token, case-insensitive.
    size_t verbEnd = 0;
    while (verbEnd < text.size() && std::isspace(static_cast<unsigned char>(text[verbEnd])) == 0) {
        ++verbEnd;
    }
    const std::string verb = lower(std::string(text.substr(0, verbEnd)));
    const bool isMove = verb == "!moveto";
    const bool isWalk = verb == "!walkto";
    if (!isMove && !isWalk) {
        return command;
    }
    // Remainder tokens: split on comma and/or whitespace.
    std::vector<int32_t> numbers;
    std::string_view rest = trimView(text.substr(verbEnd));
    while (!rest.empty()) {
        size_t end = 0;
        while (end < rest.size() &&
               std::isspace(static_cast<unsigned char>(rest[end])) == 0 && rest[end] != ',') {
            ++end;
        }
        int32_t value = 0;
        if (!parseNonNegative(rest.substr(0, end), value)) {
            return ChatMoveCommand{};
        }
        numbers.push_back(value);
        rest = trimView(rest.substr(end));
        if (!rest.empty() && rest.front() == ',') {
            rest = trimView(rest.substr(1));
            if (rest.empty()) {
                return ChatMoveCommand{}; // trailing comma = missing coord
            }
        }
    }
    if (isMove) {
        if (numbers.size() == 2) {
            command.kind = ChatMoveCommand::Kind::Move;
            command.x = numbers[0];
            command.y = numbers[1];
        } else if (numbers.size() == 3) {
            command.kind = ChatMoveCommand::Kind::IndexedMove;
            command.index = numbers[0];
            command.x = numbers[1];
            command.y = numbers[2];
        }
        return command;
    }
    // walkto: no args or coords-without-index is a claim; indexed is a move.
    if (numbers.empty()) {
        command.kind = ChatMoveCommand::Kind::Claim;
    } else if (numbers.size() == 2) {
        command.kind = ChatMoveCommand::Kind::Claim;
        command.x = numbers[0];
        command.y = numbers[1];
    } else if (numbers.size() == 3) {
        command.kind = ChatMoveCommand::Kind::IndexedMove;
        command.index = numbers[0];
        command.x = numbers[1];
        command.y = numbers[2];
    }
    return command;
}

bool Bot::chatMoveOwnerMatches(std::string_view speaker, std::string_view owner) {
    const std::string_view a = trimView(speaker);
    const std::string_view b = trimView(owner);
    if (a.empty() || b.empty()) {
        return false;
    }
    return lower(std::string(a)) == lower(std::string(b));
}

void Bot::applyChatMoveCommand() {
    std::optional<PendingChatMove> pending;
    {
        const std::lock_guard lock(chatMoveMutex_);
        pending = std::move(pendingChatMove_);
        pendingChatMove_.reset();
    }
    if (!pending.has_value()) {
        return;
    }
    const ChatMoveCommand& command = pending->command;
    const std::string& speaker = pending->speaker;
    switch (command.kind) {
    case ChatMoveCommand::Kind::Move:
        log(core::LogLevel::Info, "bot %u: chat move from %s to %d,%d", id_, speaker.c_str(),
            command.x, command.y);
        static_cast<void>(walkPath(command.x, command.y));
        break;
    case ChatMoveCommand::Kind::Claim:
        log(core::LogLevel::Info, "bot %u: chat claim from %s", id_, speaker.c_str());
        static_cast<void>(say(std::to_string(id_)));
        break;
    case ChatMoveCommand::Kind::IndexedMove:
        if (command.index == static_cast<int32_t>(id_)) {
            log(core::LogLevel::Info, "bot %u: chat move from %s to %d,%d", id_, speaker.c_str(),
                command.x, command.y);
            static_cast<void>(walkPath(command.x, command.y));
        } else {
            log(core::LogLevel::Debug, "bot %u: chat move for bot %d ignored (from %s)", id_,
                command.index, speaker.c_str());
        }
        break;
    case ChatMoveCommand::Kind::None:
        break;
    }
}

std::string Bot::dialogReturnText(std::string_view name, std::string_view fields) {
    std::string body = "action|dialog_return\ndialog_name|";
    body += name;
    body.push_back('\n');
    body += fields;
    // Every action travels as one newline-delimited frame, and a caller's field
    // lines usually end without a trailing newline; without this the next line
    // opens with a verb glued to the last value.
    if (body.back() != '\n') {
        body.push_back('\n');
    }
    return body;
}

core::Status Bot::dialogReturn(std::string_view name, std::string_view fields) {
    if (name.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "dialog_return needs a dialog name");
    }
    // A name travels inside a newline-delimited text frame, so a `\n` in it does
    // not arrive as a name -- it arrives as a second action line, which is how a
    // script would gain arbitrary verbs. Refused, not trimmed.
    for (const char c : name) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F || c == '|') {
            return Error(ErrorCode::INVALID_ARGUMENT,
                         "a dialog name must be printable ASCII without '|'");
        }
    }
    // Dialogs are opened by tile and inventory verbs, so the answer rides the
    // tile clock; the field lines are the caller's, and every dialog in the game
    // differs in exactly those (Mori core.rs drop/trash/acceptlock).
    const core::Status paced = gate(ActionKind::Tile);
    if (!paced.isOk()) {
        return paced;
    }
    return connection_.sendText(protocol::netid::GameMessage, dialogReturnText(name, fields));
}

core::Status Bot::replyToWrenchDialog(uint64_t sequence, std::string_view fields, ActionKind pacing) {
    const std::lock_guard lock(dialogMutex_);
    const auto& name = lastDialog_.name;
    if (!hasWorld() || sequence != lastDialog_.sequence || name.empty() ||
        name.find_first_of("|\r\n") != std::string::npos) {
        return Error(ErrorCode::INVALID_ARGUMENT, "The server dialog is no longer active");
    }
    const auto paced = gate(pacing);
    if (!paced.isOk()) return paced;
    return connection_.sendText(protocol::netid::Text, dialogReturnText(name, fields));
}

std::string Bot::activeMalady() const {
    const std::lock_guard lock(maladyMutex_);
    if (activeMalady_ == nullptr || (maladyEndsAtMs_ != 0 && maladyEndsAtMs_ <= nowMs())) {
        return {};
    }
    return activeMalady_;
}

DialogRequest Bot::lastDialog() const {
    const std::lock_guard lock(dialogMutex_);
    return lastDialog_;
}

Bot::ServerActivity Bot::serverActivitySince(uint64_t sequence) const {
    const std::lock_guard lock(dialogMutex_);
    ServerActivity out;
    out.sequence = serverActivitySequence_;
    out.gap = !serverActivity_.empty() && sequence < serverActivity_.front().first - 1;
    for (const auto& message : serverActivity_) if (message.first > sequence) out.messages.push_back(message);
    return out;
}

Bot::WrenchDenial Bot::lastWrenchDenial() const {
    const std::lock_guard lock(dialogMutex_);
    return lastWrenchDenial_;
}

void Bot::recordWrenchDenial(const std::string& text) {
    const std::string plain = lower(game::colorStripped(text));
    const auto has = [&](std::string_view phrase) { return plain.find(phrase) != std::string::npos; };
    const bool rejectsWrench = has("wrench") &&
        (has("can't") || has("cannot") || has("can not") || has("not allowed") ||
         has("don't have") || has("do not have") || has("no access") || has("denied") ||
         has("locked") || has("only the owner"));
    const bool rejectsAccess = has("you don't have access") || has("you do not have access") ||
        has("you don't have permission") || has("you do not have permission") ||
        has("this block is locked") || has("this tile is locked") || has("this area is locked") ||
        has("you don't have any access") || has("you do not have any access");
    if (!rejectsWrench && !rejectsAccess) return;

    const std::lock_guard lock(dialogMutex_);
    ++lastWrenchDenial_.sequence;
    lastWrenchDenial_.text = text;
}

Bot::ParticleHit Bot::lastParticle() const {
    const std::lock_guard lock(particleMutex_);
    return lastParticle_;
}

std::optional<GeigerSignal> Bot::lastGeigerSignal() const {
    const std::lock_guard lock(particleMutex_);
    return state() == BotState::InWorld ? lastGeigerSignal_ : std::nullopt;
}

std::string Bot::growId() const {
    const std::lock_guard lock(identityMutex_);
    return growId_;
}

std::string Bot::itemDialogFields(uint16_t itemId, uint32_t count) {
    // Mori core.rs::drop_item and ::trash_item, byte for byte: the item id keeps
    // its trailing bar and the count does not.
    return "itemID|" + std::to_string(itemId) + "|\ncount|" + std::to_string(count);
}

core::Status Bot::requestItemDialog(bool trash, uint16_t itemId, uint32_t count, bool protectedDrop, bool ownDrop) {
    if (itemId == 0 || itemId == game::kEmptySlot) {
        return Error(ErrorCode::INVALID_ARGUMENT, "item id is out of range");
    }
    const uint32_t inBag = inventory_.countOf(itemId);
    if (inBag == 0) {
        return Error(ErrorCode::ITEM_NOT_FOUND, "the bot does not carry that item")
            .with("item", std::to_string(itemId));
    }
    if (count > inBag) {
        return Error(ErrorCode::INVALID_ARGUMENT, "requested amount exceeds the current bag count")
            .with("available", std::to_string(inBag));
    }
    if (!trash && (state() != BotState::InWorld || !hasWorld() || localPlayer() == nullptr)) {
        return Error(ErrorCode::BOT_NO_WORLD, "join a world before dropping items");
    }
    uint64_t sequence = 0;
    {
        const std::lock_guard lock(itemDialogMutex_);
        const uint64_t now = nowMs();
        const auto current = state();
        if (current != BotState::InWorld && !(trash && current == BotState::Connected)) {
            return Error(ErrorCode::BOT_INVALID_STATE, "the session is not ready for item actions");
        }
        if (pendingItemDialog_.expiresAt > now) {
            return Error(ErrorCode::ALREADY_RUNNING, "another item action is awaiting confirmation");
        }
        const auto paced = gate(ActionKind::Inventory);
        if (!paced.isOk()) return paced;
        sequence = ++itemDialogSequence_;
        pendingItemDialog_ = {trash ? "trash_item" : "drop_item", itemId,
                              count == 0 ? inBag : count, now + 10000, sequence, false, protectedDrop, ownDrop};
    }
    // Mori sends both stages as outer Text (2), including the request that
    // opens the server's quantity dialog.
    const auto sent = connection_.sendText(protocol::netid::Text,
        std::string(trash ? "action|trash" : "action|drop") +
        "\n|itemID|" + std::to_string(itemId) + "\n");
    if (!sent.isOk()) {
        const std::lock_guard lock(itemDialogMutex_);
        if (pendingItemDialog_.sequence == sequence) pendingItemDialog_ = {};
    }
    return sent;
}

void Bot::clearItemDialogs() {
    const std::lock_guard lock(itemDialogMutex_);
    pendingItemDialog_ = {};
    pendingDismissAnswer_.clear();
}

void Bot::applyItemDialogAnswer(bool allowDismiss) {
    std::string answer;
    uint64_t ownDropToken = 0;
    ItemDialogRequest item;
    {
        const std::lock_guard lock(itemDialogMutex_);
        if (pendingItemDialog_.itemId != 0 && pendingItemDialog_.expiresAt <= nowMs()) {
            pendingItemDialog_ = {};
        }
        if (!pendingItemDialog_.ready && (!allowDismiss || pendingDismissAnswer_.empty())) return;
        if (!gate(pendingItemDialog_.ready ? ActionKind::Dialog : ActionKind::Inventory).isOk()) return;
        if (pendingItemDialog_.ready) {
            item = pendingItemDialog_;
            pendingItemDialog_.ready = false;
        } else {
            answer.swap(pendingDismissAnswer_);
        }
    }
    if (item.itemId != 0) {
        const auto current = state();
        if (inventory_.countOf(item.itemId) >= item.count &&
            (current == BotState::InWorld ||
             (current == BotState::Connected && item.name == "trash_item"))) {
            answer = dialogReturnText(item.name, itemDialogFields(item.itemId, item.count));
            if (item.protectedDrop && fleet_ != nullptr) {
                if (const auto* local = localPlayer(); local != nullptr) {
                    const auto before = world_.world().droppedItems();
                    fleet_->expectProtectedDrop(world_.name(), item.itemId, local->x, local->y, before);
                }
            }
            if (item.ownDrop) {
                if (const auto* local=localPlayer()) {
                    const auto before=world_.world().droppedItems();
                    ownDropToken=ownDrops_.expect(world_.name(),item.itemId,local->x,local->y,before,item.count);
                }
            }
        } else {
            log(core::LogLevel::Warn, "bot %u: item confirmation cancelled; bag or session changed", id_);
        }
    }
    const bool isItem = item.itemId != 0;
    const auto sent = answer.empty() ? core::Status::ok() : connection_.sendText(
        isItem ? protocol::netid::Text : protocol::netid::GameMessage, answer);
    if (!sent.isOk() && ownDropToken!=0) ownDrops_.cancel(ownDropToken);
    if (isItem) {
        const std::lock_guard lock(itemDialogMutex_);
        if (pendingItemDialog_.sequence == item.sequence) pendingItemDialog_ = {};
    }
    if (!sent.isOk()) {
        log(core::LogLevel::Warn, "bot %u: could not answer the dialog: %s", id_,
            sent.error().toString().c_str());
    }
}

void Bot::noteLockAccessOffer(std::string_view text) {
    const std::string plain = lower(game::colorStripped(text));
    // Area locks can offer access without ever using the word "access".
    const bool lockInvite = plain.find("wants to add you to ") != std::string::npos &&
                            plain.find(" lock") != std::string::npos &&
                            plain.find("wrench yourself to accept") != std::string::npos;
    if (lockInvite || (plain.find("access") != std::string::npos &&
        (plain.find("wrench yourself") != std::string::npos ||
         plain.find("give you access") != std::string::npos ||
         plain.find("offered you access") != std::string::npos ||
         plain.find("accept access") != std::string::npos ||
         plain.find("accept the access") != std::string::npos))) {
        lockAccessNotice_.store(true);
    }
}

void Bot::applyLockAccessAnswer() {
    bool enabled;
    {
        const std::lock_guard lock(mutex_);
        enabled = config_.autoAcceptLockAccess;
    }
    std::unique_lock lock(dialogMutex_);
    const uint64_t now = nowMs();
    if (!enabled || state() != BotState::InWorld) {
        pendingLockAccessFields_.clear();
        pendingLockAccessUntil_ = 0;
        lockAccessProbed_ = false;
        lockAccessNotice_.store(false);
        return;
    }
    if (pendingLockAccessUntil_ <= now) {
        pendingLockAccessFields_.clear();
        pendingLockAccessUntil_ = 0;
        const int32_t local = localPlayerNetId();
        const bool offer = local > 0 && lockAccessNotice_.exchange(false);
        if (local > 0 && (!lockAccessProbed_ || offer)) {
            lockAccessProbed_ = true;
            lock.unlock();
            const auto sent = wrenchPlayer(static_cast<uint32_t>(local));
            if (pacedOut(sent)) lockAccessNotice_.store(true);
        }
        return;
    }
    lockAccessProbed_ = true;
    const bool confirm = lastDialog_.name == "acceptaccess" && pendingLockAccessFields_.empty();
    if (!confirm && (lastDialog_.name != "popup" || pendingLockAccessFields_.empty())) return;
    if (!gate(ActionKind::Tile).isOk()) return;

    const auto sent = connection_.sendText(protocol::netid::Text,
        dialogReturnText(lastDialog_.name, pendingLockAccessFields_));
    pendingLockAccessFields_.clear();
    pendingLockAccessUntil_ = 0;
    if (!sent.isOk()) {
        log(core::LogLevel::Warn, "bot %u: failed to send lock access reply: %s", id_,
            sent.error().toString().c_str());
    } else if (confirm) {
        log(core::LogLevel::Info, "bot %u: sent lock access acceptance", id_);
    }
}

void Bot::recordDialog(const protocol::PipeMap& payload) {
    DialogRequest dialog;
    dialog.name = protocol::pipeValue(payload, "dialog_name");
    if (!dialog.name.empty() && dialog.name.back() == '|') {
        dialog.name.pop_back();
    }
    // A dialog line is `key|cell|cell|...|`, so every element below is one cell
    // list. The trailing empty cell is the trailing bar, not content.
    const auto cells = [](std::string_view value) {
        std::vector<std::string> out;
        size_t start = 0;
        while (start <= value.size()) {
            const size_t bar = value.find('|', start);
            const size_t end = bar == std::string_view::npos ? value.size() : bar;
            out.emplace_back(value.substr(start, end - start));
            if (bar == std::string_view::npos) {
                break;
            }
            start = bar + 1;
        }
        while (!out.empty() && out.back().empty()) {
            out.pop_back();
        }
        return out;
    };
    using Row = DialogRequest::Row;
    const auto appendText = [&](std::string_view line, uint16_t icon = 0, bool large = false) {
        if (line.empty()) return;
        if (!dialog.displayText.empty()) dialog.displayText.push_back('\n');
        dialog.displayText.append(line);
        dialog.rows.push_back({Row::Kind::Text, std::string(line), 0, icon, large});
    };
    bool hasHeading = false;
    for (const auto& [key, value] : payload) {
        if (key == "set_default_color" || key == "\xEF\xBB\xBFset_default_color") {
            if (value.size() >= 2 && value[0] == '`') dialog.defaultColor = value[1];
            continue;
        }
        if (key == "add_spacer") {
            dialog.rows.push_back({Row::Kind::Spacer, {}, 0, 0, value.starts_with("big")});
            continue;
        }
        if (key == "add_quick_exit") {
            dialog.quickExit = true;
            continue;
        }
        if (key == "add_text" || key == "add_smalltext" || key == "add_textbox" ||
            key == "add_smalltext_forced" || key == "add_smalltext_forced_alpha") {
            appendText(std::string_view(value).substr(0, value.find('|')), 0,
                       key == "add_text" || key == "add_textbox");
            continue;
        }
        // `add_text_input|<callback>|<placeholder>|<default>|<maxLength>|`, and
        // the password/multiline forms share the cell order (gtools 06_dialog).
        if (key == "add_player_picker") {
            const auto parts = cells(value);
            if (parts.size() >= 2 && !parts[0].empty()) {
                DialogRequest::Field field;
                field.callback = parts[0];
                field.placeholder = parts[1];
                field.playerPicker = true;
                dialog.rows.push_back({Row::Kind::Input, {}, dialog.inputs.size()});
                dialog.inputs.push_back(std::move(field));
            }
            continue;
        }
        if (key == "add_text_input" || key == "add_text_input_password" ||
            key == "add_text_box_input") {
            const std::vector<std::string> parts = cells(value);
            if (parts.empty() || parts[0].empty()) {
                continue;
            }
            DialogRequest::Field field;
            field.callback = parts[0];
            field.password = key == "add_text_input_password";
            if (parts.size() > 1) {
                field.placeholder = parts[1];
            }
            if (parts.size() > 2) {
                field.value = parts[2];
            }
            int32_t length = 0;
            if (parts.size() > 3 && parseNonNegative(parts[3], length)) {
                field.maxLength = static_cast<uint16_t>(std::min(length, 65535));
            }
            dialog.rows.push_back({Row::Kind::Input, {}, dialog.inputs.size()});
            dialog.inputs.push_back(std::move(field));
            continue;
        }
        // `add_checkbox|<callback>|<text>|<checked>|<useLabel>|`.
        if (key == "add_checkbox") {
            const std::vector<std::string> parts = cells(value);
            if (parts.size() >= 3 && !parts[0].empty()) {
                const bool checked = parts[2] != "0";
                dialog.rows.push_back({Row::Kind::Checkbox, {}, dialog.checkboxes.size()});
                dialog.checkboxes.push_back({parts[0], parts[1], checked});
                if (checked) dialog.checked.push_back(parts[0]);
            }
            continue;
        }
        // Crime deck selector: callback, label, flags, item id, amount, checked.
        if (key == "add_checkicon") {
            const auto parts = cells(value);
            if (parts.size() >= 6 && !parts[0].empty()) {
                int32_t itemId = 0;
                static_cast<void>(parseNonNegative(parts[3], itemId));
                const bool checked = parts[5] == "1";
                dialog.rows.push_back({Row::Kind::Checkbox, {}, dialog.checkboxes.size(),
                                       static_cast<uint16_t>(std::clamp(itemId, 0, 65535))});
                dialog.checkboxes.push_back({parts[0], parts[1], checked});
                if (checked) dialog.checked.push_back(parts[0]);
            }
            continue;
        }
        // `embed_data|<key>|<value>|`, one pair per line.
        if (key == "embed_data") {
            const std::vector<std::string> parts = cells(value);
            if (parts.size() >= 2) {
                dialog.embedded.emplace_back(parts[0], parts[1]);
            }
            continue;
        }
        // `add_label_with_icon|<text>|<position>|<icon>|<flags>|` -- the item is
        // cell 2, and it is the only reliable "what is this dialog about" the
        // icon-label form carries (auto_empty reads it the same way).
        if (key == "add_label" || key == "add_popup_name") {
            const auto parts = cells(value);
            const size_t index = key == "add_label" ? 1 : 0;
            if (parts.size() > index) {
                if (key == "add_popup_name") {
                    if (dialog.title.empty()) dialog.title = parts[index];
                } else if (!hasHeading && parts[0] == "big") {
                    dialog.title = parts[index];
                    hasHeading = true;
                } else {
                    appendText(parts[index], 0, parts[0] == "big");
                }
            }
            continue;
        }
        if (key == "add_label_with_icon" || key == "add_label_with_ele_icon") {
            const std::vector<std::string> parts = cells(value);
            const bool hasSize = !parts.empty() && (parts[0] == "big" || parts[0] == "small");
            const size_t titleIndex = hasSize ? 1 : 0;
            const size_t iconIndex = titleIndex + 2;
            if (parts.size() <= titleIndex) continue;
            uint16_t rowIcon = 0;
            for (const size_t index : {iconIndex, iconIndex - 1}) {
                if (parts.size() <= index) continue;
                uint32_t icon = 0;
                const char* begin = parts[index].data();
                const char* end = begin + parts[index].size();
                const auto parsed = std::from_chars(begin, end, icon);
                if (parsed.ec == std::errc{} && parsed.ptr == end && icon > 0 && icon <= 0xFFFF) {
                    rowIcon = static_cast<uint16_t>(icon);
                    break;
                }
            }
            if (!hasHeading && (!hasSize || parts.front() == "big")) {
                dialog.title = parts[titleIndex];
                dialog.iconItemId = rowIcon;
                hasHeading = true;
            } else {
                appendText(parts[titleIndex], rowIcon, hasSize && parts.front() == "big");
            }
            continue;
        }
        // `end_dialog|<name>|<cancel>|<confirm>|`.
        if (key == "end_dialog") {
            const std::vector<std::string> parts = cells(value);
            if (!parts.empty() && dialog.name.empty()) {
                dialog.name = parts[0];
            }
            if (parts.size() > 1) dialog.cancelLabel = parts[1];
            if (parts.size() > 2 && !parts[2].empty()) {
                DialogRequest::Button button;
                button.label = parts[2];
                button.footer = true;
                dialog.buttons.push_back(std::move(button));
            }
            continue;
        }
        if (key != "button" && key != "add_button" && key != "add_small_font_button" &&
            key != "add_button_with_icon") {
            continue;
        }
        // `button|<id>|<label>|<handler>|`
        const size_t bar = value.find('|');
        if (bar == std::string::npos || bar == 0) {
            continue;
        }
        DialogRequest::Button button;
        button.id = value.substr(0, bar);
        button.legacy = key == "button";
        const size_t labelEnd = value.find('|', bar + 1);
        button.label = value.substr(
            bar + 1, labelEnd == std::string::npos ? std::string::npos : labelEnd - bar - 1);
        uint16_t icon = 0;
        if (key == "add_button_with_icon") {
            const auto parts = cells(value);
            int32_t item = 0;
            if (parts.size() > 3 && parseNonNegative(parts[3], item) && item <= 65535) {
                icon = static_cast<uint16_t>(item);
            }
        }
        dialog.rows.push_back({Row::Kind::Button, {}, dialog.buttons.size(), icon,
                               key != "add_small_font_button"});
        dialog.buttons.push_back(std::move(button));
    }

    dialog.text = game::colorStripped(dialog.displayText);

    // The label is the point: a reply has to name the button (`acceptlock`), and
    // "1" alone is the same id on every dialog in the game. One line per dialog
    // is rare enough to log at Info, unlike a per-frame push.
    std::string labels;
    for (const DialogRequest::Button& button : dialog.buttons) {
        if (!labels.empty()) {
            labels += ", ";
        }
        labels += button.id + ":" + button.label;
    }
    log(core::LogLevel::Info, "bot %u: dialog '%s' buttons[%s]", id_, dialog.name.c_str(),
        labels.c_str());

    const bool popup = dialog.name == "popup";
    const bool confirm = dialog.name == "acceptaccess";
    const bool autoAccept = (popup || confirm) && dialog.inputs.empty() && dialog.checkboxes.empty() &&
        state() == BotState::InWorld && configSnapshot().autoAcceptLockAccess;
    std::string lockFields;
    if (autoAccept && popup &&
        std::any_of(dialog.buttons.begin(), dialog.buttons.end(), [](const auto& button) {
            return (button.legacy ? button.label : button.id) == "acceptlock";
        })) {
        int32_t netId = localPlayerNetId();
        for (const auto& [key, value] : dialog.embedded) {
            if ((key == "netID" || key == "netid") && !parseNonNegative(value, netId)) {
                netId = 0;
                break;
            }
        }
        if (netId > 0) {
            lockFields = "netID|" + std::to_string(netId) + "|\nbuttonClicked|acceptlock";
        }
    }
    {
        const std::lock_guard lock(dialogMutex_);
        pendingLockAccessUntil_ = (autoAccept && confirm) || !lockFields.empty()
                                      ? nowMs() + 10000 : 0;
        pendingLockAccessFields_ = std::move(lockFields);
        dialog.sequence = lastDialog_.sequence + 1;
        lastDialog_ = dialog;
    }
    if (bus_ != nullptr) {
        bus_->publish(std::make_shared<BotDialogEvent>(id_, dialog.name, dialog.text, labels));
    }

    // Queue answers to drop/trash confirmations opened by this bot.
    // A dismiss-only dialog (one OK button, no input, no checkbox) is not a
    // question: it is the Gazette and its kin, which the retail client closes
    // with the OK button. Answering it is what a person does with one click,
    // and leaving it open is the thing that reads as a third-party client
    // (an account that never dismisses its own Gazette). Scoped to exactly
    // that shape: anything with an input, a checkbox, or a named choice is a
    // question and stays for a script. Published like the item-dialog answer
    // and sent from tick, never from this reactor thread.
    {
        const std::lock_guard lock(itemDialogMutex_);
        if (dialog.name == "drop_item" || dialog.name == "trash_item") {
            if (pendingItemDialog_.name == dialog.name && pendingItemDialog_.expiresAt > nowMs()) {
                const auto itemMatches = [&](const auto& field) {
                    const auto& [key, value] = field;
                    if (key != "itemID" && key != "itemid" && key != "item_id") return true;
                    int32_t id = 0;
                    return parseNonNegative(value, id) && id == pendingItemDialog_.itemId;
                };
                if (std::ranges::all_of(dialog.embedded, itemMatches)) {
                    pendingItemDialog_.ready = true;
                }
            }
        } else if (dialog.buttons.size() == 1 && dialog.inputs.empty() && dialog.checkboxes.empty()) {
            std::string label = dialog.buttons.front().label;
            for (char& c : label) {
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
            if (label == "OK" && !dialog.name.empty()) {
                // The PVP license popup (renew_pvp_license) is a real question:
                // "Get Card Battle License, :Continue" — do NOT auto-dismiss it,
                // or the bot answers OK to a decision it was not asked about.
                if (dialog.name.find("pvp") != std::string::npos ||
                    dialog.name.find("PVP") != std::string::npos) {
                    log(core::LogLevel::Info,
                        "bot %u: dialog '%s' skipped auto-dismiss (PVP license)",
                        id_, dialog.name.c_str());
                } else {
                    pendingDismissAnswer_ =
                        dialogReturnText(dialog.name, "buttonClicked|OK\n");
                    log(core::LogLevel::Info,
                        "bot %u: auto-dismissed dialog '%s' (OK)", id_, dialog.name.c_str());
                }
            }
        }
    }
}

core::Status Bot::buy(std::string_view item) {
    if (item.empty() || item.size() > 64) {
        return Error(ErrorCode::INVALID_ARGUMENT, "buy needs a store item id");
    }
    const core::Status paced = gate(ActionKind::Inventory);
    if (!paced.isOk()) {
        return paced;
    }
    return connection_.sendText(protocol::netid::Text,
                                "action|buy\nitem|" + std::string(item) + "\n");
}

core::Status Bot::activateTile(int32_t x, int32_t y) {
    if (!hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "bot has no world loaded");
    }
    const game::Player* player = players_.local();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player");
    }
    const core::Status paced = gate(ActionKind::Tile);
    if (!paced.isOk()) {
        return paced;
    }
    return connection_.sendUpdate(
        protocol::GameUpdatePacket::tileActivate(player->worldX, player->worldY, x, y));
}

void Bot::applyAutoPortal() {
    bool enabled;
    {
        const std::lock_guard lock(mutex_);
        enabled = config_.autoEnterPortal;
    }
    const auto* player = enabled && state() == BotState::InWorld ? localPlayer() : nullptr;
    if (player == nullptr) {
        autoPortalItem_ = 0;
        return;
    }
    const uint64_t generation = portalWorldGeneration_.load();
    const int32_t x = player->x;
    const int32_t y = player->y;
    uint16_t portal = 0;
    {
        const auto& map = world_.world();
        const auto guard = map.readGuard();
        const auto* tile = map.tile(x, y);
        // The main door exits the world and is frequently the spawn tile.
        constexpr uint16_t kMainDoor = 6;
        if (tile != nullptr && tile->foreground != 0 && tile->foreground != kMainDoor) {
            const auto* item = items_ != nullptr ? items_->find(tile->foreground) : nullptr;
            if (tile->isDoor() || (item != nullptr && (item->actionType == game::itemType::kPortal ||
                                                       item->actionType == game::itemType::kDoor))) {
                portal = tile->foreground;
            }
        }
    }
    if (portal == 0) {
        autoPortalItem_ = 0;
        return;
    }
    if (portal == autoPortalItem_ && generation == autoPortalGeneration_ &&
        x == autoPortalX_ && y == autoPortalY_) {
        return;
    }
    if (state() != BotState::InWorld || generation != portalWorldGeneration_.load()) return;

    const auto status = activateTile(x, y);
    if (pacedOut(status)) return;
    autoPortalGeneration_ = generation;
    autoPortalX_ = x;
    autoPortalY_ = y;
    autoPortalItem_ = portal;
    if (status.isOk()) {
        stopWalk();
    }
}

core::Status Bot::setDirection(bool facingLeft) {
    const game::Player* player = players_.local();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player");
    }
    // A State packet that only changes the facing flag, with no movement
    // (Mori core.rs::set_direction).
    protocol::GameUpdatePacket packet =
        protocol::GameUpdatePacket::playerUpdate(static_cast<int32_t>(localPlayerNetId()),
                                                 player->worldX, player->worldY, -1);
    uint32_t flags = protocol::updateFlags::kSync;
    if (facingLeft) {
        flags |= protocol::updateFlags::kFacingLeft;
    }
    packet.setFlags(flags);
    return connection_.sendUpdate(packet);
}

core::Status Bot::startChatSpam() {
    auto settings = configSnapshot().chatSpam;
    auto task = std::make_unique<ChatSpamTask>(std::move(settings.messages), settings.intervalMs,
                                              settings.randomInterval);
    const std::lock_guard lock(chatSpamMutex_);
    if (chatSpam_ != nullptr) return Status::ok();
    const auto status = task->start(*this);
    if (status.isOk()) chatSpam_ = std::move(task);
    return status;
}

void Bot::stopChatSpam() {
    const std::lock_guard lock(chatSpamMutex_);
    chatSpam_.reset();
}

std::optional<uint64_t> Bot::chatSpamSentCount() const {
    const std::lock_guard lock(chatSpamMutex_);
    if (chatSpam_ == nullptr) return std::nullopt;
    return chatSpam_->sentCount();
}

core::Status Bot::say(std::string_view message) {
    if (message.empty() || message.size() > 200 || message.find_first_of("\r\n") != std::string_view::npos) {
        return Error(ErrorCode::INVALID_ARGUMENT, "chat message must be a single line of 1..200 characters");
    }
    const core::Status paced = gate(ActionKind::Chat);
    if (!paced.isOk()) {
        return paced;
    }
    // Chat is a **text action**, not a game packet: `action|input` then
    // `|text|<line>`, byte for byte what both working references send (Mori
    // `src/bot/core.rs:2785`, GTBot-JS `src/index.js:171`, which agree exactly).
    //
    // This used to be wrapped in a `CallFunction OnConsoleMessage` — the
    // *client's own* console line. The server has no handler for that, so a bot
    // could call `say` forever and nothing would appear in chat. The packet
    // builder still exists under its honest name, `consoleMessage`.
    return connection_.sendText(protocol::netid::Text,
                               "action|input\n|text|" + std::string(message) + "\n");
}

core::Status Bot::joinWorld(std::string_view worldName) {
    if (worldName.empty() || worldName.size() > 32) {
        return Error(ErrorCode::INVALID_ARGUMENT, "world name must be 1..32 characters");
    }
    log(core::LogLevel::Info, "bot %u: sending join_request for world '%.*s'", id_,
        static_cast<int>(worldName.size()), worldName.data());
    const bool leavingWorld = state() != BotState::EnteringWorld && hasWorld();
    core::Status status = connection_.joinWorld(worldName, leavingWorld);
    if (!status.isOk()) {
        log(core::LogLevel::Error, "bot %u: join_request failed: %s", id_,
            status.error().toString().c_str());
        return status;
    }
    log(core::LogLevel::Info, "bot %u: join_request sent successfully", id_);
    setState(BotState::EnteringWorld);
    return status;
}

core::Status Bot::leaveWorld() {
    const core::Status status =
        connection_.sendText(protocol::netid::GameMessage, "action|quit_to_exit\n");
    if (!status.isOk()) {
        return status;
    }
    if (automation_ && automation_->reconnectPending()) automation_->cancelAll();
    stopWalk();
    if (bus_ != nullptr) {
        bus_->publish(std::make_shared<BotWorldEvent>(core::EventType::WorldLeft, id_, world_.name(),
                                                      world_.width(), world_.height()));
    }
    world_.reset("");
    players_.clear();
    {
        // A deliberate leave clears the destination too, or the world-select
        // menu would answer it and put the bot straight back.
        const std::lock_guard lock(warpMutex_);
        pendingWarpWorld_.clear();
    }
    waitingForRedirectedMap_.store(false);
    setState(BotState::Connected);
    return status;
}

core::Status Bot::canWarp(std::string_view worldName) const {
    // --- validation ---------------------------------------------------------
    // The length check is joinWorld's; the character check is added here
    // because a world name travels inside a newline-delimited pipe packet
    // ("action|join_request\nWORLD\n"). A name containing \n does not arrive as
    // a world, it arrives as a second action line, and the caller has just
    // gained the ability to send arbitrary verbs. That is an injection, not a
    // validation nit, and it is cheap to refuse.
    if (worldName.empty() || worldName.size() > 32) {
        return Error(ErrorCode::INVALID_ARGUMENT, "world name must be 1..32 characters");
    }
    for (const char character : worldName) {
        const auto byte = static_cast<unsigned char>(character);
        // Printable ASCII only: the game's world names are uppercase letters,
        // digits and a handful of punctuation, and nothing else is legitimate.
        if (byte < 0x20 || byte > 0x7E) {
            return Error(ErrorCode::INVALID_ARGUMENT,
                         "world name may only contain printable ASCII")
                .with("world", std::string(worldName));
        }
    }

    // --- state --------------------------------------------------------------
    // isOnline() is exactly the set of states a world transition can be asked
    // for from: a session exists, so a join_request has something to answer it.
    const BotState state = this->state();
    if (!isOnline(state) || state == BotState::ChangingSubserver ||
        (state == BotState::EnteringWorld && waitingForRedirectedMap_.load())) {
        return Error(ErrorCode::BOT_INVALID_STATE,
                     std::string("cannot warp from state ") + toString(state))
            .with("state", toString(state))
            .with("world", std::string(worldName));
    }

    // --- no-op --------------------------------------------------------------
    // Already there. The server would do a full world load and answer with the
    // world we are standing in, which costs seconds and resets the local player
    // to the spawn point for nothing.
    if (!world_.name().empty() && world_.name() == worldName) {
        return Error(ErrorCode::BOT_ALREADY_IN_WORLD,
                     std::string("already in '") + std::string(worldName) + "'")
            .with("world", std::string(worldName));
    }

    // --- pacing, peeked ------------------------------------------------------
    // readyAt() is the same deadline allow() would consult, read without
    // consuming the slot. That is what makes this safe to call from draw(): a
    // probe that took the slot would throttle the bot just by looking at it.
    const uint64_t now = nowMs();
    const uint64_t readyAt = pacer_.readyAt(ActionKind::Warp);
    if (now < readyAt) {
        return Error(ErrorCode::BOT_ACTION_RATE_LIMITED,
                     "action paced: warp is not due yet")
            .with("kind", "warp")
            .with("retry_after_ms", std::to_string(readyAt - now));
    }
    return Status::ok();
}

core::Status Bot::warp(std::string_view worldName, bool remember) {
    return warpImpl(worldName, remember, true);
}

core::Status Bot::warpForAutomation(std::string_view worldName) {
    return warpImpl(worldName, false, false);
}

void Bot::stopRetryingAutomationWarp(std::string_view worldName) {
    const std::lock_guard lock(warpMutex_);
    if (pendingWarpWorld_ == worldName) pendingWarpWorld_.clear();
}

core::Status Bot::warpImpl(std::string_view worldName, bool remember, bool cancelAutomation) {
    // Every refusal happens here, before anything is sent, so a refused warp
    // never half-happens.
    const core::Status allowed = canWarp(worldName);
    if (!allowed.isOk()) {
        return allowed;
    }
    // Consume the slot. canWarp only peeked at it.
    const core::Status paced = gate(ActionKind::Warp);
    if (!paced.isOk()) {
        return paced;
    }

    // --- cancel what the old world made stale --------------------------------
    // Every automation task caches tile lists and player positions from the
    // world it started in. Leaving them running means the task farms tile
    // coordinates in a world that no longer exists, which is worse than not
    // running at all: it looks like a working bot doing nothing.
    if (cancelAutomation && automation_ != nullptr) {
        automation_->cancelAll();
    }

    // --- go -----------------------------------------------------------------
    // Recorded before the send so an unanswered join is retried against the world
    // the user asked for, and so the world-select menu that follows a login can
    // answer it. Nothing else joins a world any more.
    //
    // Uppercase: a world name arriving lowercase is not found by the server and
    // the join request hangs until timeout. The user's log shows 'ZEPHYRGEIGe'
    // never entered; the fix is to normalise at the single entry point so no
    // caller has to remember.
    {
        std::lock_guard lock(warpMutex_);
        pendingWarpWorld_.clear();
        pendingWarpWorld_ = upperWorld(std::string(worldName));
        worldRetryCount_ = 0;
        redirectedJoinRetried_ = false;
        // Replacing a pending warp can leave the state at EnteringWorld.
        stateEnteredAtMs_.store(nowMs());
    }
    const core::Status joined = joinWorld(pendingWarpWorld_);
    if (!joined.isOk()) {
        const std::lock_guard lock(warpMutex_);
        pendingWarpWorld_.clear();
        return joined;
    }
    if (remember) {
        // Only on success. Writing the config before the request went out would
        // persist a world the bot never reached if the send failed.
        config_.world = std::string(worldName);
    }
    return Status::ok();
}

std::vector<std::string> Bot::warpSuggestions() const {
    std::vector<std::string> worlds;
    const auto add = [&worlds](std::string_view name) {
        if (name.empty() || name.size() > 32) {
            return;
        }
        if (std::find(worlds.begin(), worlds.end(), name) == worlds.end()) {
            worlds.emplace_back(name);
        }
    };
    // The current world first: it is the most likely thing a user wants to
    // return to, and combo boxes are usually opened to go back.
    add(world_.name());
    add(config_.world);
    for (const char* name : {"FARM", "BLAZE", "PENJORY"}) {
        add(name);
    }
    return worlds;
}

Bot::WorldMenu Bot::worldMenu() const {
    const std::lock_guard lock(warpMutex_);
    WorldMenu menu = worldMenu_;
    for (const auto& name : recentWorlds_) {
        std::erase(menu.recent, name);
    }
    menu.recent.insert(menu.recent.begin(), recentWorlds_.begin(), recentWorlds_.end());
    return menu;
}

core::Status Bot::loadWorldData(std::span<const uint8_t> data) {
    stopChatSpam();
    clearItemDialogs();
    {
        const std::lock_guard lock(particleMutex_);
        lastGeigerSignal_.reset();
    }
    {
        const std::lock_guard lock(dialogMutex_);
        pendingLockAccessFields_.clear();
        pendingLockAccessUntil_ = 0;
        lockAccessProbed_ = false;
        lockAccessNotice_.store(false);
    }
    // A new world replaces the old one outright: joining another world must not
    // leave the previous tiles visible.
    world_.setItems(items_);
    core::Status status = world_.parse(data, bus_, id_);
    if (!status.isOk()) {
        log(core::LogLevel::Error, "bot %u world load failed (%zu bytes): %s", id_, data.size(),
            status.error().toString().c_str());
        world_.reset(config_.world);
        return status;
    }
    {
        const std::lock_guard lock(dialogMutex_);
        lastDialog_.name.clear();
    }
    // A new world has a different population; old players must not survive a warp.
    // The local player comes back with its own OnSpawn.
    players_.clear();
    portalWorldGeneration_.fetch_add(1);
    log(core::LogLevel::Info, "bot %u entered world '%s' (%dx%d)", id_, world_.name().c_str(),
        world_.world().width(), world_.world().height());
    {
        // The destination was reached, so nothing is pending any more: a later
        // world-select menu must not rejoin the world the user already left.
        const std::lock_guard lock(warpMutex_);
        pendingWarpWorld_.clear();
        const std::string name = world_.name();
        if (!name.empty()) {
            std::erase(recentWorlds_, name);
            recentWorlds_.insert(recentWorlds_.begin(), name);
            if (recentWorlds_.size() > 12) recentWorlds_.pop_back();
        }
    }
    // Walkability needs to know who we are before it can open a lock's tiles.
    // The spawn packet usually carries it already; if the world arrived first,
    // the OnSpawn handler sets it there.
    if (const game::Player* self = players_.local(); self != nullptr && self->userId > 0) {
        world_.world().setAccessUid(static_cast<uint32_t>(self->userId));
    }
    // The client prints "World <NAME> entered. There are N other people here, M
    // online." at this point. The population and the online count are not on the
    // wire here -- players arrive afterwards as OnSpawn, and the online total is
    // not in any packet Zephyr decodes -- so the sentence stops where the facts
    // do. A count made up now would be wrong on every busy world.
    logGame("World " + world_.name() + " entered.");
    worldRetryCount_ = 0;
    waitingForRedirectedMap_.store(false);
    setState(BotState::InWorld);
    return status;
}

void Bot::handleTileUpdate(int32_t x, int32_t y, const game::Tile& tile) {
    world_.applyTileUpdate(x, y, tile);
    if (bus_ != nullptr) {
        // One event for the world view the UI redraws from, one for the tile
        // itself: a script watching a single coordinate should not have to
        // diff world snapshots to notice a block was placed.
        bus_->publish(std::make_shared<BotWorldEvent>(core::EventType::WorldUpdated, id_, world_.name(),
                                                      world_.width(), world_.height()));
        bus_->publish(std::make_shared<BotTileEvent>(id_, x, y, tile.foreground, tile.background));
    }
}

// ---------------------------------------------------------------------------
// Packet handling
// ---------------------------------------------------------------------------

void Bot::dispatchTrack(std::string_view text) {
    const auto fields = protocol::parsePipeMap(text);
    const int32_t level = protocol::pipeInt(fields, "Level", -1);
    if (level > 0) {
        level_.store(static_cast<uint32_t>(level));
        levelKnown_.store(true);
    }

    const std::string balanceField = protocol::pipeValue(fields, "Gems_balance");
    const std::string_view balance = trimView(balanceField);
    if (!balance.empty()) {
        uint64_t gems = 0;
        const auto [end, error] = std::from_chars(balance.data(), balance.data() + balance.size(), gems);
        if (error == std::errc{} && end == balance.data() + balance.size()) {
            gems_.store(gems);
            balanceKnown_.store(true);
        }
    }
}

void Bot::dispatchPacket(const protocol::GameUpdatePacket& update) {
    dispatchGameUpdate(update);
}

void Bot::applyInventoryState(std::span<const uint8_t> data) {
    // SendInventoryState (packet type 0x09) does not carry a variant list. Its
    // extra_data is a small binary blob:
    //
    //   u8   unknown, always 0
    //   u32  backpack size
    //   u16  item count
    //   per item: u16 id, u8 amount, u8 flag
    //
    // The old code parsed this as a variant list of pipe maps with `invType` and
    // `itemId` keys, which is what some other engine sends. Nothing in this
    // block is negotiated, so a wrong guess here means the bot never learns what
    // it is carrying and every farming action is refused.
    protocol::ByteReader reader(data);
    if (reader.remaining() < 7) {
        log(core::LogLevel::Warn, "bot %u inventory state is too short (%zu bytes)", id_,
            reader.remaining());
        return;
    }
    static_cast<void>(reader.readU8());
    const uint32_t size = reader.readU32();
    const uint16_t itemCount = reader.readU16();
    if (size == 0 || reader.remaining() < static_cast<size_t>(itemCount) * 4) {
        log(core::LogLevel::Warn, "bot %u invalid inventory state (%u items, %u slots)", id_,
            static_cast<unsigned>(itemCount), static_cast<unsigned>(size));
        return;
    }

    // The wire sends pairs, not slots: there is no slot number anywhere in the
    // blob. The game fills the hotbar first and then the backpack, so that is
    // the order they are laid out in here, which is also the only order the
    // farming code can rely on when it picks a free slot.
    inventory_.clear();
    size_t slot = 0;
    for (uint16_t i = 0; i < itemCount; ++i) {
        const uint16_t itemId = reader.readU16();
        const uint8_t amount = reader.readU8();
        static_cast<void>(reader.readU8());   // flag, unused
        if (itemId == 0) {
            continue;   // 0 is the empty sentinel, not an item
        }
        if (slot >= game::kTotalSlots) {
            log(core::LogLevel::Warn, "bot %u inventory has more items than slots (%u)", id_,
                itemCount);
            break;
        }
        static_cast<void>(inventory_.setItem(slot, itemId));
        inventory_.applyUpdate(slot, itemId, amount);
        ++slot;
    }
    serverInventoryCapacity_.store(size);

    // Info, not Debug: "did the bag ever arrive" is the one fact a user reporting
    // an empty Inventory tab needs, and at the default level a Debug line leaves
    // the question unanswerable. The server sends this once per login, so the
    // line is rare.
    log(core::LogLevel::Info, "bot %u inventory: %u item(s), server reports %u slots", id_,
        static_cast<unsigned>(itemCount), static_cast<unsigned>(size));
    if (bus_ != nullptr) {
        core::BotEvent event(core::EventType::InventoryChanged, id_, name_);
        event.detail = std::to_string(inventory_.usedSlots()) + '/' +
                       std::to_string(game::kTotalSlots);
        bus_->publish(std::make_shared<core::BotEvent>(std::move(event)));
    }
}

void Bot::applyModifyItemInventory(const protocol::GameUpdatePacket& update) {
    // ModifyItemInventory is a plain GameUpdatePacket, not the SendInventoryState
    // blob: `value` is the item id, `jump_count` is the amount *removed* and
    // `animation_type` is the amount *added* (gtools proxy/state.py:
    // `to_add = -jump_count if jump_count != 0 else animation_type`). Mori adds
    // `jump_count` on the add branch, which is zero by construction -- that is a
    // bug in that reference, not the shape of the packet. The old code added a
    // hard-coded one, so a pickup of a stack of five counted as one.
    const uint16_t itemId = static_cast<uint16_t>(update.value() & 0xFFFF);
    if (itemId == 0) {
        return;
    }

    const uint8_t removed = update.jumpCount();
    if (removed != 0) {
        static_cast<void>(inventory_.remove(itemId, removed));
    } else {
        addInventoryItem(itemId, update.animationType());
    }

    if (bus_ != nullptr) {
        core::BotEvent event(core::EventType::InventoryChanged, id_, name_);
        event.detail = std::to_string(inventory_.usedSlots()) + '/' +
                       std::to_string(game::kTotalSlots);
        bus_->publish(std::make_shared<core::BotEvent>(std::move(event)));
    }
}

void Bot::dispatchGameUpdate(const protocol::GameUpdatePacket& update) {
    // Until the world arrives, name every packet's type: a login that reaches
    // "connected" but never "in world" is otherwise indistinguishable from one
    // where SendMapData never came or came malformed, because the packets after
    // login are only counted, not identified, by the transport.
    if (state_.load() != BotState::InWorld) {
        // While a join is outstanding this is the answer-or-silence question:
        // every frame the server sends after a join_request is named at INFO so
        // a 30 s timeout can be told apart from a frame the handler ignored.
        const bool entering = state_.load() == BotState::EnteringWorld;
        log(entering ? core::LogLevel::Info : core::LogLevel::Debug,
            "bot %u packet type %u (%s, %zu bytes) while not in world", id_,
            static_cast<unsigned>(update.packetType()),
            protocol::packetType::name(update.packetType()), update.extraData().size());
    }
    switch (update.packetType()) {
    case protocol::packetType::kMapData:
        static_cast<void>(loadWorldData(update.extraData()));
        break;
    case protocol::packetType::kState: {
        // Player movement, local or remote, in world pixels.
        const int32_t actor = update.innerNetId();
        // The same conversion PlayerManager stores, so the bounds check and the
        // "did this packet change tiles" test cannot disagree with the model.
        const int32_t tileX = game::playerTileX(update.vectorX());
        const int32_t tileY = game::playerTileY(update.vectorY());
        // A tile outside the map is not a place anyone can stand, and storing one
        // disables the page: the character draws off canvas and every click says
        // "path start is outside the world". Dropped here, before the write,
        // because updatePosition has no way to refuse it afterwards.
        if (hasWorld() &&
            (tileX < 0 || tileY < 0 || tileX >= world_.width() || tileY >= world_.height())) {
            log(core::LogLevel::Debug, "bot %u: ignoring State position %d,%d, outside %dx%d", id_,
                tileX, tileY, world_.width(), world_.height());
            return;
        }
        const int32_t movingFrame = static_cast<int32_t>(update.value());
        const auto* previous = players_.find(actor);
        const bool changedTiles = previous != nullptr &&
                                  (previous->x != tileX || previous->y != tileY);
        const bool movedHorizontally = previous != nullptr &&
                                       std::abs(update.vectorX() - previous->worldX) > 0.5f;
        const bool movedVertically = previous != nullptr &&
                                     std::abs(update.vectorY() - previous->worldY) > 0.5f;
        const auto state = movedVertically ? game::PlayerState::Jumping
                           : movedHorizontally || movingFrame != 0 ? game::PlayerState::Walking
                                                                  : game::PlayerState::Idle;
        const int32_t direction = (update.flags() & protocol::updateFlags::kFacingLeft) != 0 ? 1 : 0;
        if (!players_.updatePosition(actor, update.vectorX(), update.vectorY(), direction,
                                     movingFrame, state)) {
            return;
        }
        if (actor == localPlayerNetId()) {
            setActivity(state == game::PlayerState::Idle ? ActivityState::Idle
                                                        : ActivityState::Moving);
            if (changedTiles) {
                onLocalTileCorrected(tileX, tileY);
            }
        }
        if (bus_ != nullptr) {
            bus_->publish(std::make_shared<BotPlayerEvent>(core::EventType::PlayerUpdated, id_,
                                                           actor, std::string()));
        }
        break;
    }
    case protocol::packetType::kCallFunction:
        applyCallFunction(update);
        break;
    case protocol::packetType::kSendInventoryState:
        applyInventoryState(update.extraData());
        break;
    case protocol::packetType::kModifyItemInventory:
        applyModifyItemInventory(update);
        break;
    case protocol::packetType::kTileUpdate:
        applyTileUpdatePayload(update);
        break;
    case protocol::packetType::kTileUpdateMultiple:
        applyTileUpdatesMultiple(update);
        break;
    case protocol::packetType::kItemChangeObject:
        applyItemChangeObject(update);
        break;
    case protocol::packetType::kNpc:
        applyNpcPacket(update);
        break;
    case protocol::packetType::kSendParticleEffect:
    case protocol::packetType::kSendParticleEffectV2: {
        const uint64_t receivedAt = nowMs();
        if (auto signal = decodeGeigerSignal(update, receivedAt)) {
            const auto* player = localPlayer();
            // The proximity gate used to discard every red/yellow reading: a
            // geiger particle is drawn at the prize's tile, which is 15-30
            // tiles away for red and 6-16 for yellow. The task waits for the
            // signal to arrive at the probe it chose; gating on "near the
            // player" meant the signal was stored but immediately treated as
            // stale and thrown away (quietProbes_ >= 3 => "No Geiger readings").
            // The decode is already strict (packet type, animation 114,
            // vectorY2=114, color 0-3, finite coordinates) — that is enough to
            // identify a geiger particle. No proximity check needed.
            if (player != nullptr) {
                const std::lock_guard lock(particleMutex_);
                if (state() != BotState::InWorld) break;
                const auto& previous = lastGeigerSignal_;
                if (signal->area == GeigerArea::Green && previous &&
                    (previous->area == GeigerArea::Green || previous->area == GeigerArea::RapidGreen) &&
                    previous->x == signal->x && previous->y == signal->y &&
                    receivedAt - previous->atMs <= 2500) {
                    signal->area = GeigerArea::RapidGreen;
                }
                lastGeigerSignal_ = *signal;
            }
            break;
        }
        // The particle's own pixel position, in the same two fields a State
        // packet uses. A fishing bite is this effect landing on the bobber's
        // tile; nothing else on the wire says a fish took the hook.
        if (!(update.vectorX() >= 0 && update.vectorX() <= 65535 * 32.0f &&
              update.vectorY() >= 0 && update.vectorY() <= 65535 * 32.0f)) break;
        ParticleHit hit;
        hit.x = static_cast<int32_t>(std::floor(update.vectorX() / 32.0f));
        hit.y = static_cast<int32_t>(std::floor(update.vectorY() / 32.0f));
        hit.atMs = receivedAt;
        const std::lock_guard lock(particleMutex_);
        lastParticle_ = hit;
        break;
    }
    case protocol::packetType::kPingRequest:
        answerPingRequest(update);
        break;
    case protocol::packetType::kTileChangeRequest:
        // The server's echo of a tile action. Live capture 2026-10-18: this is
        // the *only* packet the retail server sends when a tile changes -- the
        // 5/6 tile-update types never appear, and 8/12 arrive with no extra
        // data. Without this the bot's world view never sees a placed block.
        applyTileChangeEcho(update);
        break;
    case protocol::packetType::kTileApplyDamage:
        // Damage updates progress. The server confirms removal separately with
        // a fist TileChangeRequest or a full tile update.
        if (hasWorld() && update.value() > 0 && update.value() <= 1000) {
            world_.world().applyTileDamage(update.intX(), update.intY(),
                                           static_cast<int32_t>(update.value()), false);
        }
        // A private server puts a whole tile record in the extra data instead;
        // on retail that field is empty and this is a no-op.
        applyTileUpdatePayload(update);
        break;
    case protocol::packetType::kTileTreeState:
        if (!update.extraData().empty()) {
            applyTileUpdatePayload(update);
        } else if (hasWorld() && update.value() == 0) {
            // The 2026-10-30 harvest capture sends an empty tree state in place of a fist echo.
            static_cast<void>(world_.world().applyTileBreak(update.intX(), update.intY(),
                                                           /*treeOnly=*/true));
        }
        break;
    case protocol::packetType::kSetCharacterState: {
        // Not a position: `value` is mod state and jump_count/animation_type are
        // range/mod lengths (reading them as tiles put a live bot at 128,128 in a
        // 100x60 world, drew no character and refused every click). Positions
        // come from State (0x00) and OnSetPos only. What these two bytes *do*
        // carry is the account's own build and punch reach, which is the only
        // thing the server ever says about it, so the reach check reads them here.
        const int32_t buildRange = static_cast<int32_t>(update.jumpCount()) - kRangeBias;
        const int32_t punchRange = static_cast<int32_t>(update.animationType()) - kRangeBias;
        characterState_.store(static_cast<int32_t>(update.value()));
        // Server vector_y2 is movement speed and vector_x2 is gravity in the
        // captured character-state packet; the reply echoes them in reverse.
        characterVelocity_.store(update.vectorY2());
        characterGravity_.store(update.vectorX2());
        characterJumpSpeed_.store(update.vectorY());
        if (buildRange > 0) {
            buildRange_.store(buildRange);
        }
        if (punchRange > 0) {
            punchRange_.store(punchRange);
        }
        break;
    }
    default:
        break;
    }
}

void Bot::answerPingRequest(const protocol::GameUpdatePacket& update) {
    // The server stamps each request with its own elapsed millisecond counter.
    // Answering with ours makes the difference a latency estimate, which is
    // how the game itself derives ping.
    const uint32_t stamp = connection_.elapsedMs();
    if (stamp == 0) {
        return;
    }
    // The capture reports reach (64 px before character state arrives), not
    // the player's position. Moving must never change the ping reply's reach.
    const int32_t build = buildRange_.load();
    const int32_t punch = punchRange_.load();
    protocol::GameUpdatePacket reply = protocol::GameUpdatePacket::pingReply(
        update.value(), stamp,
        static_cast<float>(build > 0 ? build : 2) * 32.0f,
        static_cast<float>(punch > 0 ? punch : 2) * 32.0f);
    if (hasWorld()) {
        // Both captured retail world sessions carry jump_count 1. Before a
        // world, including after SetCharacterState, the reply carries zero.
        reply.setJumpCount(1);
        reply.setInnerNetId(characterState_.load());
        reply.setVectorX2(characterVelocity_.load());
        reply.setVectorY2(characterGravity_.load());
    }
    static_cast<void>(connection_.sendUpdate(reply));

    // ENet RTT is the real ack round trip (Mori parity: host.peer_rtt). The
    // old stamp-minus-challenge compared two different epochs (our session
    // elapsed starts after logon, the server's at ENet accept), so delta was a
    // constant negative and the guard rejected every sample forever. 0 means
    // no ack yet = not measured. This runs on the reactor/pump thread, the
    // same thread as EnetSocket::service(), so reading peer->roundTripTime
    // here is safe; do not read it from Bot::tick/UI.
    const uint32_t rtt = connection_.peerRttMs();
    if (rtt > 0) {
        connection_.recordPingSample(rtt);
    }
}

void Bot::applyCallFunction(const protocol::GameUpdatePacket& update) {
    const std::string function = update.functionName();
    const protocol::PipeMap payload = update.functionPayload();

    if (function == protocol::callFunction::kOnSendToServer) {
        // A world join can be answered with a redirect to the sub-server that
        // hosts the world: the retail client, captured in GTProxy, is redirected
        // exactly this way when it joins GM1AL. GTBot-JS and SylphieJS follow it
        // from a generic OnSendToServer handler that works during login and
        // in-game alike; performLogin only covers the login phase, so before this
        // the bot dropped the redirect and the session went silent until the
        // EnteringWorld timeout fired.
        log(core::LogLevel::Info, "bot %u: server redirected the session, following", id_);
        world_.reset("");
        players_.clear();
        waitingForRedirectedMap_.store(state() == BotState::EnteringWorld ||
                                       waitingForRedirectedMap_.load());
        stateEnteredAtMs_.store(nowMs());
        setState(BotState::ChangingSubserver);
        const core::Status followed = connection_.followRedirect(update.objectData());
        if (!followed.isOk()) {
            log(core::LogLevel::Error, "bot %u: redirect failed: %s", id_,
                followed.error().toString().c_str());
            worldHandshakeFailed_.store(true);
            return;
        }
        return;
    }

    if (function == protocol::callFunction::kOnSpawn) {
        const int32_t netId = protocol::pipeInt(payload, "netID");
        // The server marks the player this client controls by putting a `type`
        // key in the spawn payload (Mori core.rs::OnSpawn treats the presence of
        // `type` as "this is us"). Requiring the literal value "local" missed
        // it, so the local player was never registered, `players_.local()`
        // stayed null, and every walk/punch failed with PLAYER_NOT_FOUND.
        const bool isLocal = [&payload] {
            for (const auto& [key, value] : payload) {
                (void)value;
                if (key == "type") {
                    return true;
                }
            }
            return false;
        }();
        if (netId == 0) {
            return;
        }
        if (isLocal) {
            players_.setLocalPlayer(netId);
            log(core::LogLevel::Debug, "bot %u local player spawn netID=%d userID=%d name='%s'", id_,
                netId, protocol::pipeInt(payload, "userID"),
                protocol::pipeValue(payload, "name").c_str());
        }

        game::Player player;
        player.netId = netId;
        player.userId = protocol::pipeInt(payload, "userID");
        player.name = protocol::pipeValue(payload, "name");
        player.country = protocol::pipeValue(payload, "country");
        player.invisible = protocol::pipeInt(payload, "invis") != 0;
        player.modState = static_cast<uint32_t>(protocol::pipeInt(payload, "mstate"));
        player.superModState = static_cast<uint32_t>(protocol::pipeInt(payload, "smstate"));
        player.collisionRect = protocol::pipeValue(payload, "colrect");
        player.titleIcon = protocol::pipeValue(payload, "titleIcon");
        player.isLocal = isLocal;

        const std::string position = protocol::pipeValue(payload, "posXY");
        if (parsePosition(position, player.worldX, player.worldY)) {
            // The same sprite-offset conversion every other position read uses.
            player.x = game::playerTileX(player.worldX);
            player.y = game::playerTileY(player.worldY);
        }
        parseAvatar(protocol::pipeValue(payload, "avatar"), player);
        players_.add(player);

        if (isLocal) {
            world_.world().setAccessUid(player.userId > 0 ? static_cast<uint32_t>(player.userId) : 0);
            updateLocalPosition(player.worldX, player.worldY);
        } else if (config_.autoLeaveOnMod && player.isModerator()) {
            // A moderator joining the world is the one event that should end a
            // session before they can act. Logged with the three flags so a
            // false positive is diagnosable: `invis` is also set for the game's
            // own hidden players, and `mstate`/`smstate` are the real tiers.
            log(core::LogLevel::Warn,
                "bot %u: moderator '%s' spawned (mstate=%u smstate=%u invis=%d) in %s", id_,
                player.name.c_str(), player.modState, player.superModState,
                player.invisible ? 1 : 0, world_.name().c_str());
            // Count across world changes: leaving on the first spawn makes a
            // per-world threshold unreachable.
            if (config_.autoDisconnectModThreshold > 0) {
                const uint32_t spawned = modSpawnsThisSession_.fetch_add(1) + 1;
                if (spawned >= config_.autoDisconnectModThreshold) {
                    logGame("Mod wave threshold reached (" + std::to_string(spawned) +
                            " >= " + std::to_string(config_.autoDisconnectModThreshold) +
                            ") -- disconnecting.");
                    pendingModDisconnect_.store(true);
                    return;
                }
            }
            logGame("Moderator detected: " + player.name + " -- leaving the world.");
            static_cast<void>(leaveWorld());
        }
        if (bus_ != nullptr) {
            bus_->publish(std::make_shared<BotPlayerEvent>(core::EventType::PlayerJoined, id_, netId,
                                                           player.name, player.x, player.y));
        }
        return;
    }

    if (function == protocol::callFunction::kOnRemove) {
        const int32_t netId = protocol::pipeInt(payload, "netID");
        if (netId == 0) {
            return;
        }
        // Read the name before the registry drops the player, so a script can
        // say goodbye by name the way GTBot-JS's onPlayerLeave does.
        std::string name;
        if (const game::Player* leaving = players_.find(netId); leaving != nullptr) {
            name = leaving->name;
        }
        players_.remove(netId);
        if (bus_ != nullptr) {
            bus_->publish(
                std::make_shared<BotPlayerEvent>(core::EventType::PlayerLeft, id_, netId,
                                                 std::move(name)));
        }
        return;
    }

    if (function == protocol::callFunction::kOnSetPos) {
        const protocol::VariantList& data = update.objectData();
        const game::Player* player = players_.local();
        if (data.size() < 2 || player == nullptr) {
            return;
        }
        const int32_t previousX = player->x;
        const int32_t previousY = player->y;
        protocol::Vec2 position;
        if (const auto* vector = data.at(1).vec2()) {
            position = *vector;
        } else if (!parsePosition(data.at(1).asString(), position.x, position.y)) {
            return;
        }
        if (updateLocalPosition(position.x, position.y)) {
            if (const auto* updated = players_.local(); updated != nullptr &&
                (updated->x != previousX || updated->y != previousY)) {
                onLocalTileCorrected(updated->x, updated->y);
            }
        }
        return;
    }

    if (function == protocol::callFunction::kLogonAccepted) {
        acceptLogon();
        return;
    }

    if (function == protocol::callFunction::kOnSetBux) {
        const int32_t coins = protocol::pipeInt(payload, "coins", -1);
        if (coins >= 0) {
            coins_ = static_cast<uint64_t>(coins);
        }
        int64_t gems = protocol::pipeInt(payload, "gems", -1);
        const auto& arguments = update.objectData();
        if (gems < 0 && arguments.size() > 1) {
            const auto& value = arguments.at(1);
            if (value.type() == protocol::Variant::kInt32 || value.type() == protocol::Variant::kUInt32) {
                gems = value.asInt64(-1);
            }
        }
        if (gems >= 0) {
            gems_.store(static_cast<uint64_t>(gems));
            balanceKnown_.store(true);
        }
        const int32_t lvl = protocol::pipeInt(payload, "level", -1);
        if (lvl >= 0) {
            level_ = static_cast<uint32_t>(lvl);
            levelKnown_ = true;
        }
        const int32_t mal = protocol::pipeInt(payload, "malady", -1);
        if (mal == 0) {
            clearMalady();
        } else if (mal > 0) {
            malady_.store(true);
        }
        log(core::LogLevel::Debug, "bot %u balance: %lld coins, %lld gems",
                  static_cast<long long>(coins_), static_cast<long long>(gems_));
        if (bus_ != nullptr) {
            core::BotEvent event(core::EventType::BotStateChanged, id_, name_);
            event.detail = "coins=" + std::to_string(coins_.load()) + " gems=" + std::to_string(gems_.load());
            bus_->publish(std::make_shared<core::BotEvent>(std::move(event)));
        }
        return;
    }

    if (function == protocol::callFunction::kOnSetClothing) {
        const auto& data=update.objectData();
        int32_t netId=0;
        std::array<uint32_t,game::clothingSlot::kCount> clothing{};
        std::optional<uint32_t> skin;
        if(data.size()>=2 && data.at(1).type()==protocol::Variant::kVector3) {
            // Retail capture 2026-10-30: vectors 1..3, skin 4, extra 5;
            // target net id is the update header, not an extra variant.
            if(data.size()<6 || update.innerNetId()<=0) return;
            netId=update.innerNetId();
            const auto item=[](float value)->std::optional<uint32_t> {
                if(!std::isfinite(value) || value<0 || value>=game::kEmptySlot || std::floor(value)!=value) return {};
                return static_cast<uint32_t>(value);
            };
            for(size_t group=0;group<3;++group) {
                const auto* vector=data.at(group+1).vec3(); if(!vector) return;
                const float values[]={vector->x,vector->y,vector->z};
                for(size_t part=0;part<3;++part) {
                    const auto id=item(values[part]); if(!id) return;
                    clothing[group*3+part]=*id;
                }
            }
            const auto* extra=data.at(5).vec3(); if(!extra) return;
            const auto ances=item(extra->x); if(!ances) return;
            clothing[game::clothingSlot::kAnces]=*ances;
            if(data.at(4).type()!=protocol::Variant::kUInt32 && data.at(4).type()!=protocol::Variant::kInt32) return;
            const auto color=data.at(4).asInt64(-1);
            if(color<0 || color>UINT32_MAX) return;
            skin=static_cast<uint32_t>(color);
        } else {
            // Preserve support for named avatar-map events and existing callers.
            netId=protocol::pipeInt(payload,"netID");
            const auto previous=players_.clothingSnapshot(netId); if(!previous) return;
            clothing=*previous;
            for(size_t slot=0;slot<clothing.size();++slot) {
                const auto field=protocol::pipeValue(payload,"clothing"+std::to_string(slot));
                if(field.empty()) continue;
                uint32_t id=0; const auto parsed=std::from_chars(field.data(),field.data()+field.size(),id);
                if(parsed.ec!=std::errc{} || parsed.ptr!=field.data()+field.size() || id>=game::kEmptySlot) return;
                clothing[slot]=id;
            }
        }
        if(netId<=0) return;
        players_.updateAppearance(netId,clothing,skin);
        if(netId==localPlayerNetId()) for(size_t slot=0;slot<game::kEquipmentSlots;++slot)
            static_cast<void>(inventory_.equip(slot,static_cast<uint16_t>(clothing[slot])));
        return;
    }

    if (function == protocol::callFunction::kOnTalkBubble) {
        std::string text = protocol::pipeValue(payload, "text");
        int32_t netId = protocol::pipeInt(payload, "netID");
        const auto& data = update.objectData();
        if (text.empty() && data.size() >= 3) {
            netId = data.at(1).asInt();
            text = data.at(2).asString();
        }
        if (!text.empty()) {
            // A speech bubble, shown the way the client shows speech: who said
            // it, then what. The net id resolves against the player list, which
            // onPlayerJoined/Leave keeps current; an unknown id logs the text
            // alone rather than a blank name.
            const game::Player* speaker = netId != 0 ? players_.find(netId) : nullptr;
            // Chat envelopes also arrive as a complete, channel-tagged console line.
            if (!chatEnvelopeBody(text)) {
                if (netId <= 0 || netId == players_.localNetId()) recordWrenchDenial(text);
                logGame(speaker != nullptr ? speaker->name + ": " + text : text);
            }
            if (bus_ != nullptr) {
                bus_->publish(std::make_shared<core::ConsoleEvent>("bubble", text));
            }
        }
        return;
    }

    if (function == protocol::callFunction::kOnNameChanged) {
        const int32_t netId = protocol::pipeInt(payload, "netID");
        const std::string name = protocol::pipeValue(payload, "name");
        if (netId != 0 && !name.empty()) {
            if (game::Player* player = players_.find(netId); player != nullptr) {
                player->name = name;
            }
        }
        return;
    }

    if (function == protocol::callFunction::kOnCountryState ||
        function == protocol::callFunction::kOnSetPearl ||
        function == protocol::callFunction::kOnSetVouchers) {
        // Country flag, pearls, vouchers: cosmetic or not tracked. Named so the
        // log stays quiet about the frames that arrive on every world entry.
        return;
    }

    if (function == protocol::callFunction::kFTUESetBeginingState ||
        function == protocol::callFunction::kShowStartFTUEPopup) {
        // The retail capture has a state event before the map and a welcome
        // popup after it. Either identifies the tutorial session.
        ftueActive_.store(true);
        if (function == protocol::callFunction::kShowStartFTUEPopup) {
            const std::lock_guard lock(tutorialMutex_);
            tutorialWelcomePopup_ = true;
        }
        log(core::LogLevel::Info,
            "bot %u: server flagged this session as being in the tutorial world", id_);
        return;
    }

    if (function == protocol::callFunction::kOnFtueButtonDataSet) {
        const auto& data = update.objectData();
        TutorialProgress progress;
        if (data.size() > 1 && TutorialTask::progressFrom(data.at(1).asString(), progress)) {
            const std::lock_guard lock(tutorialMutex_);
            tutorialProgress_ = std::move(progress);
        }
        return;
    }

    if (function == protocol::callFunction::kOnDialogRequestRML) {
        // The tutorial's Seed Diary arrives as an RML push, not a pipe-map dialog
        // (capture L1388). Record it for the seed-diary step; any other RML push
        // is recognised but not acted on -- nothing here wants one.
        const protocol::VariantList& data = update.objectData();
        const std::string ui = data.size() > 1 ? data.at(1).asString() : std::string();
        if (ui.find("seed_diary") != std::string::npos) {
            const std::lock_guard lock(tutorialMutex_);
            seedDiaryShown_ = true;
        }
        return;
    }

    if (function == protocol::callFunction::kOnConsoleMessage) {
        // A console message arrives in two shapes: a pipe map, which is how
        // say() sends it (`action|say\nmsg|...`), or the raw line the server
        // broadcasts. Chat is the raw kind — `action|input\n|text|<name>|<msg>`
        // has no `msg|` key, and parsePipeMap would cut it at the very newline
        // that separates the wrapper from the speaker, so fall back to the
        // variant string when there is no `msg|` value to read.
        std::string text = protocol::pipeValue(payload, "msg");
        if (text.empty()) {
            const protocol::VariantList& data = update.objectData();
            if (data.size() >= 2) {
                text = data.at(1).asString();
            }
        }
        if (bus_ != nullptr && !text.empty()) {
            bus_->publish(std::make_shared<core::ConsoleEvent>("chat", text));
        }
        // Broadcasts, warnings and chat all arrive as console messages; the
        // in-game sub-tab is exactly this stream plus speech bubbles. Player chat
        // is logged the way the client's own World tab shows it -- who said it,
        // then what -- instead of the `action|input` wrapper it travels in.
        if (const auto body = chatEnvelopeBody(text)) {
            const size_t channelEnd = body->starts_with("CT:[") ? body->find("]_") : std::string_view::npos;
            if (channelEnd != std::string_view::npos) {
                const auto channel = body->substr(3, channelEnd - 2);
                const std::string line = std::string(channel) + " " +
                                         std::string(trimView(body->substr(channelEnd + 2)));
                logGame(line);
                if (channel == "[SB]") {
                    TelemetryCollector::instance().noteBroadcast(line);
                }
            } else if (!body->empty()) {
                logGame(std::string(trimView(*body)));
            }
            return;
        }
        if (!text.empty()) {
            std::string speaker;
            std::string message;
            // Player chat rides inside OnConsoleMessage wrapped in
            // `action|input`; a server line never carries that wrapper, so it
            // stays a console entry and never reaches a script's chat listener.
            if (protocol::parseChatInput(text, speaker, message)) {
                logGame(speaker + ": " + message);
                if (bus_ != nullptr) {
                    bus_->publish(std::make_shared<BotChatEvent>(id_, speaker, message));
                }
                const ChatMoveCommand command = parseChatMoveCommand(message);
                if (command.kind != ChatMoveCommand::Kind::None &&
                    chatMoveOwnerMatches(speaker, config_.chatOwner)) {
                    const std::lock_guard lock(chatMoveMutex_);
                    pendingChatMove_ = PendingChatMove{command, speaker};
                }
            } else {
                logGame(text);
                {
                    const std::lock_guard lock(dialogMutex_);
                    serverActivity_.emplace_back(++serverActivitySequence_, text.substr(0, 16384));
                    if (serverActivity_.size() > 64) serverActivity_.pop_front();
                }
                recordWrenchDenial(text);
                noteLockAccessOffer(text);
                updateMaladyFromConsole(text);
                // Banwave Monitor: the global online count is only ever in
                // this server-line stream. One collector per process, not per
                // bot, so a fleet in one world contributes one sensor, not N.
                const std::string stripped = game::colorStripped(text);
                TelemetryCollector::instance().noteBroadcast(text);
                if (const auto online = parseGlobalOnlineCount(stripped)) {
                    TelemetryCollector::instance().noteOnlineCount(id_, *online);
                }
                // Server lines also carry tutorial progress ("Congratulations,
                // You have completed the task: X"), which is what the
                // TutorialTask stage machine reads. Chat was parsed out above,
                // so these titles can only come from the server.
                std::string completionTitle;
                if (TutorialTask::completionTitleFrom(text, completionTitle)) {
                    const std::lock_guard lock(tutorialMutex_);
                    tutorialCompletions_.push_back(std::move(completionTitle));
                }
                // A ban does not arrive as `action|logon_fail` on a live
                // session. A real 60-day ban (2026-10-22) came as server console
                // lines -- "Warning from System: You've been BANNED from
                // Growtopia for 60 days", then "AUTO-BANNED BY SYSTEM" -- and
                // the tree wrote all four lines to the log and kept the session.
                // Only a server line is classified (player chat was parsed out
                // above, so a player typing "banned" cannot stop a bot), and
                // only a terminal refusal (`stop`) ends anything, which leaves
                // the maintenance broadcast and the rate-limit phrasings alone.
                const game::LoginCooldown refusal =
                    game::classifyGameServerRefusal("msg|" + game::colorStripped(text));
                if (refusal.stop) {
                    // A banned-kind line only ends this bot when it is about
                    // this bot: global broadcasts ban OTHER players by name
                    // ("AUTO-BANNED BY SYSTEM", "Ban mod added") on every
                    // session in the world. Update/wrong-credentials are not
                    // broadcast about other players, so the gate is banned only.
                    if (refusal.kind == "banned") {
                        std::string ownName = growId();
                        if (ownName.empty()) {
                            ownName = config_.username;
                        }
                        if (!isOwnBanText(game::colorStripped(text), ownName)) {
                            log(core::LogLevel::Info,
                                "bot %u: global ban broadcast, not this bot", id_);
                            // A ban broadcast about another player is the
                            // global suspension signal; the backend dedups by
                            // normalized text, and this is where it is heard.
                            TelemetryCollector::instance().noteSuspension(
                                game::colorStripped(text));
                            return;
                        }
                    }
                    log(core::LogLevel::Error, "bot %u: the server ended this session (%s)", id_,
                        refusal.kind.c_str());
                    const std::lock_guard lock(serverTextMutex_);
                    pendingRefusal_ = refusal;
                } else if (lower(game::colorStripped(text)).find("must complete the tutorial first") !=
                           std::string::npos) {
                    // A world the user asked for was refused because this account
                    // has not finished the tutorial. The remedy is not the
                    // world the user picked: on a token session the server does
                    // not push the tutorial world by itself (no FTUE flag, no
                    // SendMapData -- the Gazette is all it sends), so the
                    // account's own world is the only door it opens. Record it:
                    // tick warps there when Auto Tutorial is on.
                    tutorialRefused_.store(true);
                    // A new account that has not finished the tutorial is kicked
                    // out of every world it joins ("You must complete the
                    // tutorial first!"). The account and the session are fine, so
                    // this ends nothing -- but the world request must stop, or the
                    // 6 s join retry keeps asking a question the server has
                    // already refused. The way out used to be the retail client;
                    // the Auto Tutorial switch plays it instead.
                    log(core::LogLevel::Error,
                        "bot %u: the server refused the world request: this account must finish "
                        "the tutorial first (turn Auto Tutorial on in the bot's Preferences, "
                        "or sign in with the real client once)",
                        id_);
                    const std::lock_guard lock(warpMutex_);
                    pendingWarpWorld_.clear();
                    waitingForRedirectedMap_.store(false);
                    setState(BotState::Connected);
                }
            }
        }
        return;
    }

    if (function == "OnTextOverlay") {
        const auto& args = update.objectData();
        if (args.size() > 1) noteLockAccessOffer(args.at(1).asString());
        return;
    }

    if (function == protocol::callFunction::kOnDialogRequest) {
        // A dialog is the server asking a question (a door's passcode, a lock's
        // access grant, a vending machine's price). Record it for UI and
        // scripts, and queue any configured reply for the bot tick.
        recordDialog(payload);
        return;
    }

    if (function == protocol::callFunction::kSetHasGrowID) {
        // The server telling the session its own GrowID. An ltoken login never
        // knows the account name it authenticated as, so this is the only source
        // for it. The account name is variant index 2, not 1: index 1 is the
        // "this account has a GrowID" flag, and reading that as the name is the
        // mistake this comment exists to prevent (Mori core.rs, nxrth
        // bot_handlers.cpp and GTBot-JS client.js all read get(2)). Nothing is
        // sent back.
        const protocol::VariantList& data = update.objectData();
        const std::string growId = data.size() > 2 ? data.at(2).asString() : std::string();
        if (!growId.empty()) {
            {
                const std::lock_guard lock(identityMutex_);
                growId_ = growId;
            }
            log(core::LogLevel::Info, "bot %u grow id '%s'", id_, growId.c_str());
        }
        return;
    }

    if (function == protocol::callFunction::kOnRequestWorldSelectMenu) {
        // The server is asking which world to enter. The old code answered
        // `quit_to_exit` here, which told the server we wanted to LEAVE — the
        // exact opposite — and the session then sat on the menu forever.
        // The correct answer (GTBot-JS client.js::_onLeaveWorld, Mori
        // core.rs::warp) is a join_request for the world we want.
        //
        // Only a world the user asked for is answered. The menu used to be
        // answered with `config_.world`, so every login warped itself into a
        // world — a player does not do that (live log 2026-10-29: logon accepted
        // 20:14:44, "answering with world 'FARM'" 20:14:45) — and an account that
        // has not finished the tutorial is kicked for exactly that ("You must
        // complete the tutorial first!"). With nothing pending the bot stays on
        // the menu, which is where a real client waits for its player.
        log(core::LogLevel::Info, "bot %u: server asked for a world", id_);
        waitingForRedirectedMap_.store(false);
        // Arriving at the menu is also how a tutorial session ends: the retail
        // capture shows the menu offered right after the Set-Home task, and a
        // session under the tutorial flag then plays the last beats of it.
        ftueActive_.store(false);
        if (tutorialQueued_.exchange(false)) {
            tutorialRefused_.store(false);
            tutorialNextRetryAtMs_.store(0);
        }
        world_.reset("");
        players_.clear();

        std::string requested;
        {
            const std::lock_guard lock(warpMutex_);
            WorldMenu menu;
            std::vector<std::string>* section = nullptr;
            for (const auto& [key, value] : payload) {
                if (key == "add_heading") {
                    std::string heading = game::colorStripped(value.substr(0, value.find('|')));
                    if (const size_t row = heading.find('<'); row != std::string::npos) {
                        heading.resize(row);
                    }
                    section = nullptr;
                    if (heading == "Top Worlds") section = &menu.top;
                    if (heading == "My Worlds") section = &menu.owned;
                    if (heading == "Recently Visited Worlds") section = &menu.recent;
                } else if (key == "add_floater" && section != nullptr && section->size() < 64) {
                    const std::string name = value.substr(0, value.find('|'));
                    if (!name.empty() && name.size() <= 32 &&
                        name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") ==
                            std::string::npos &&
                        std::find(section->begin(), section->end(), name) == section->end()) {
                        section->push_back(name);
                    }
                }
            }
            worldMenu_ = std::move(menu);
            requested = pendingWarpWorld_;
        }
        if (requested.empty()) {
            setState(BotState::Connected);
            log(core::LogLevel::Info,
                "bot %u: at the world-select menu; warp it to a world when you want one", id_);
            return;
        }
        log(core::LogLevel::Info, "bot %u: answering with world '%s'", id_, requested.c_str());
        const core::Status joined = joinWorld(requested);
        if (!joined.isOk()) {
            log(core::LogLevel::Error, "bot %u: join_request failed: %s", id_,
                joined.error().toString().c_str());
            const std::lock_guard lock(warpMutex_);
            pendingWarpWorld_.clear();
        }
        return;
    }

    // Anything else is named, not silently dropped. A login that reaches the
    // server but never enters a world is diagnosed from exactly this: which
    // CallFunction arrived and was not one the engine knows. Without it the log
    // shows only "packet type 1 (N bytes) while not in world" and the function
    // that mattered is invisible.
    //
    // A short list of purely cosmetic server pushes is logged at Trace instead of
    // Debug. They arrive on every session and carry nothing the engine can act on
    // (a date, a chat-privacy toggle, role skins), so at Debug they buried the
    // one CallFunction that did matter. A name not on this list still logs at
    // Debug, which is the point: a new one stands out.
    static const char* const kBenignFunctions[] = {
        // Client UI/telemetry pushes with nothing the engine acts on. They
        // arrive on every world entry and would otherwise bury the one function
        // that mattered. Grouped here so Debug stays readable.
        "OnTodaysDate",
        "SetShowChatOnlyFromFriends",
        "OnRequestHoustonPricing",
        "OnSetRoleSkinsAndTitles",
        "OnOverrideGDPRFromServer",
        "OnClearItemTransforms",
        "OnEventButtonDataSet",
        "OnEmoticonDataChanged",
        "HidePearlCurrency",
        "OnFlagMay2019",
        "OnSetFriendOfWorldOwner",
        "OnDisabledParticleList",
        "OnSetRoleSkinsAndIcons",
        "OnMagicCompassTrackingItemIDChanged",
        "OnDailyChallengeRequest",
        "OnActiveAuctionUpdate",
        "OnSetFeatureEnableFlags",
        "SetHasAccountSecured",
        "SetTapjoyTags",
        "OnAuctionPageTimeoutLogon",
        "OnZoomCamera",
        "OnSetFreezeState",
        "OnPlayPositioned",
        "SetRespawnPos",
        "OnBillboardChange",
        "OnTransmutateLinkDataModified",
        "OnAddNotification",
        "OnSetSpikeCheck",
        "OnForceTradeEnd",
        "OnSetPearl",
        "OnSetVouchers",
        "OnCountryState",
        // FTUE and May 2019 skin pushes: same class as the rest, and they are the
        // ones the live log still showed at Debug.
        "OnPaw2018SkinColor1Changed",
        "OnPaw2018SkinColor2Changed",
    };
    bool benign = false;
    for (const char* name : kBenignFunctions) {
        if (function == name) {
            benign = true;
            break;
        }
    }
    log(benign ? core::LogLevel::Trace : core::LogLevel::Debug,
        "bot %u: unhandled call function '%s'", id_, function.c_str());
}

void Bot::acceptLogon() {
    // The server has accepted the ltoken. The only thing it wants back is
    // `action|enter_game`, and until that is sent it sends nothing else: no
    // map, no inventory, no spawn. The old code only flipped a state flag here,
    // so the session was authenticated and then sat silent, which reads exactly
    // like a login that hung.
    log(core::LogLevel::Info, "bot %u logon accepted", id_);
    const core::Status entered = connection_.acknowledgeLogon();
    if (!entered.isOk()) {
        // Refusing to move on is deliberate. Reporting the login as successful
        // without having told the server we are ready is how a session ends up
        // connected and permanently stuck on the world select menu.
        log(core::LogLevel::Warn, "bot %u could not send enter_game: %s", id_,
            entered.error().toString().c_str());
        worldHandshakeFailed_.store(true);
        return;
    }
    // Fresh login stops at Connected. After a world-entry redirect the
    // subserver can send the map as soon as it receives enter_game. Give it
    // time to do so before tick retries the outstanding warp.
    logonHandled_.store(true);
    if (state() == BotState::ChangingSubserver && waitingForRedirectedMap_.load()) {
        setState(BotState::EnteringWorld);
    } else if (state() != BotState::EnteringWorld && state() != BotState::InWorld) {
        setState(BotState::Connected);
    }
}

void Bot::parseAvatar(const std::string& avatar, game::Player& player) const {
    player.rawAvatar = avatar;
    if (avatar.empty()) {
        return;
    }
    // The avatar payload is itself a pipe map of `clothing0` .. `clothing9`
    // plus the skin and hair colours.
    const protocol::PipeMap map = protocol::parsePipeMap(avatar);
    for (size_t slot = 0; slot < game::clothingSlot::kCount; ++slot) {
        const int32_t value = protocol::pipeInt(map, "clothing" + std::to_string(slot), -1);
        if (value > 0) {
            player.clothing[slot] = static_cast<uint32_t>(value);
        }
    }
    player.skinColor = static_cast<uint32_t>(protocol::pipeInt(map, "skinColor", -1)) > 0
                           ? static_cast<uint32_t>(protocol::pipeInt(map, "skinColor", 0))
                           : 0xFFFFFFFF;
    const int32_t hair = protocol::pipeInt(map, "hairColor", -1);
    if (hair > 0) {
        player.hairColor = static_cast<uint32_t>(hair);
    }
}

void Bot::applyTileUpdatePayload(const protocol::GameUpdatePacket& update) {
    if (!hasWorld()) {
        return;
    }
    const std::vector<uint8_t>& payload = update.extraData();
    if (payload.empty()) {
        return;
    }
    protocol::ByteReader reader(payload);
    game::Tile tile;
    const core::Error failure = game::World::readTile(reader, update.intX(), update.intY(),
                                                     world_.world().version(), tile);
    if (failure.hasError()) {
        log(core::LogLevel::Debug, "bot %u: tile update at (%d,%d) failed: %s", id_, update.intX(),
            update.intY(), failure.toString().c_str());
        return;
    }
    handleTileUpdate(update.intX(), update.intY(), tile);
}

void Bot::applyTileChangeEcho(const protocol::GameUpdatePacket& update) {
    if (!hasWorld()) {
        return;
    }
    // The server echoes item 18 when a punch actually removes a tile layer.
    // Nonlethal punches only generate damage packets.
    const game::ItemDefinition* item = items_ != nullptr ? items_->find(update.value()) : nullptr;
    if (update.value() == protocol::actionId::kFistItemId ||
        (item != nullptr && item->actionType == game::itemType::kFist)) {
        if (world_.world().applyTileBreak(update.intX(), update.intY())) {
            log(core::LogLevel::Debug, "bot %u: tile (%d,%d) broke", id_, update.intX(),
                update.intY());
        }
        return;
    }
    if (item == nullptr || update.value() == kWrenchItemId ||
        item->actionType == game::itemType::kWrench) {
        return;
    }
    // Read the old tile under a shared guard. `World::tile()` only bounds-checks
    // and hands back a pointer straight into `tiles_`, while the network thread
    // writes that array under the write lock -- copying through the raw pointer
    // is a data race that corrupts the heap (crash 0xc0000005 in the tile path).
    game::Tile tile;
    {
        const game::World& raw = world_.world();
        auto guard = raw.readGuard();
        if (const game::Tile* existing = raw.tile(update.intX(), update.intY());
            existing != nullptr) {
            tile = *existing;
        } else {
            return;
        }
    }
    const game::Tile previous = tile;
    switch (item->actionType) {
        case game::itemType::kBackgroundBlock:
            tile.background = static_cast<uint16_t>(item->id);
            break;
        default:
            tile.foreground = static_cast<uint16_t>(item->id);
            break;
    }
    if (tile.foreground == previous.foreground && tile.background == previous.background) {
        return;
    }
    if (tile.foreground != previous.foreground) {
        // A new foreground replaces whatever the old block carried. The flags
        // and `parent` stay: a block placed inside a lock region inherits the
        // region's parent link, and the parent is what `hasLockAccess` walks.
        tile.extraKind = game::tileExtra::kNone;
        tile.objectData = 0;
        tile.accessUids.clear();
        tile.signText.clear();
        tile.ovenIngredientCount = 0;
        tile.seedAge = 0;
        if (item->actionType == game::itemType::kLock) {
            // The placement echo names the item and the actor, not the lock's
            // owner, so the world used to keep a lock-less tile until the next
            // relog re-read the full map: ownsLock()/hasLockAccess() then said
            // "unknown block", which blocked world setup and team access.
            // Reconstruct what the map parser would have read.
            tile.extraKind = game::tileExtra::kLock;
            const game::Player* placer = players_.find(update.actorNetId());
            tile.objectData = placer != nullptr && placer->userId > 0
                                  ? static_cast<uint32_t>(placer->userId) : 0;
        } else if (game::cooking::isSupportedOven(
                       game::Tile{.foreground = tile.foreground}, *items_)) {
            tile.extraKind = game::tileExtra::kNone;
            tile.ovenIngredientCount = 0;
            tile.objectData = 0;
        }
    }
    // The server's placement echo also spends one item for the placing client.
    // In this packet type particleRotation is zero when the bag should be debited.
    const int32_t localNetId = localPlayerNetId();
    if (localNetId > 0 && update.actorNetId() == localNetId && update.particleRotation() == 0.0f &&
        inventory_.remove(static_cast<uint16_t>(item->id), 1) && bus_ != nullptr) {
        auto event = std::make_shared<core::BotEvent>(core::EventType::InventoryChanged, id_, name_);
        event->detail = std::to_string(inventory_.usedSlots()) + '/' +
                        std::to_string(game::kTotalSlots);
        bus_->publish(std::move(event));
    }
    handleTileUpdate(update.intX(), update.intY(), tile);
}

void Bot::applyTileUpdatesMultiple(const protocol::GameUpdatePacket& update) {
    if (!hasWorld()) {
        return;
    }
    // A run of records, each prefixed by the tile position. An x of 0xFFFFFFFF
    // terminates the run.
    const std::vector<uint8_t>& payload = update.extraData();
    protocol::ByteReader reader(payload);
    const uint16_t version = world_.world().version();
    int32_t applied = 0;
    while (reader.remaining() >= 16) {
        const uint32_t rawX = reader.readU32();
        if (rawX == 0xFFFFFFFFu) {
            break;
        }
        const uint32_t rawY = reader.readU32();
        if (reader.overflowed()) {
            break;
        }
        game::Tile tile;
        const core::Error failure = game::World::readTile(reader, static_cast<int32_t>(rawX),
                                                         static_cast<int32_t>(rawY), version, tile);
        if (failure.hasError()) {
            log(core::LogLevel::Debug, "bot %u: bulk tile update failed: %s", id_,
                failure.toString().c_str());
            return;
        }
        handleTileUpdate(static_cast<int32_t>(rawX), static_cast<int32_t>(rawY), tile);
        ++applied;
    }
    if (applied > 0) {
        log(core::LogLevel::Trace, "bot %u: applied %d tile update(s)", id_, applied);
    }
}

void Bot::applyItemChangeObject(const protocol::GameUpdatePacket& update) {
    // net_id -1 is a new drop (and `value` is the item id), -3 changes a
    // stack's count (the uid is target_net_id), and anything else is *a
    // collection*: net_id is the collector and `value` is the dropped object's
    // uid (gtools proxy/state.py, ITEM_CHANGE_OBJECT). The old code read
    // net_id as the uid and value as the item id on a take, so a pickup removed
    // the wrong object from our world view and never reached the bag -- which is
    // how a bot that had visibly collected seeds still showed an empty
    // inventory.
    const int32_t netId = update.innerNetId();

    if (!hasWorld()) {
        return;
    }

    if (netId == -1) {
        game::DroppedItem item;
        item.itemId = static_cast<uint16_t>(update.value());
        item.x = std::ceil(update.vectorX());
        item.y = std::ceil(update.vectorY());
        item.count = static_cast<uint8_t>(update.floatVariable());
        item.flags = update.objectType();
        const auto uid=world_.world().addDroppedItem(item);
        item.uid=uid;
        static_cast<void>(ownDrops_.contains(world_.name(),item));
        return;
    }
    if (netId == -3) {
        world_.world().setDroppedItemCount(
            static_cast<uint32_t>(update.targetNetId()),
            static_cast<uint8_t>(update.floatVariable()));
        if (const auto drop=world_.world().droppedItem(static_cast<uint32_t>(update.targetNetId())))
            static_cast<void>(ownDrops_.contains(world_.name(),*drop));
        return;
    }

    // A pickup. The drop's item id and count only exist in our own list, so it
    // has to be read before it is removed.
    const uint32_t collectedUid = static_cast<uint32_t>(update.value());
    ownDrops_.forget(world_.name(),collectedUid);
    for (const game::DroppedItem& drop : world_.world().droppedItems()) {
        if (drop.uid != collectedUid) {
            continue;
        }
        if (netId == localPlayerNetId()) {
            addInventoryItem(drop.itemId, drop.count == 0 ? 1 : drop.count);
        }
        world_.world().removeDroppedItem(drop.uid);
        if (fleet_ != nullptr) fleet_->forgetProtectedDrop(world_.name(), drop.uid);
        break;
    }
}

void Bot::addInventoryItem(uint16_t itemId, uint32_t amount) {
    if (itemId == 0 || amount == 0) {
        return;
    }
    // Stack onto the item's existing slot, or take the next free one. The 200
    // cap is the game's own per-item stack limit (gtools Item.add clamps to it).
    size_t slot = inventory_.firstSlotOf(itemId);
    if (slot == game::kEmptySlot) {
        slot = inventory_.firstSlotOf(game::kEmptySlot);
        if (slot == game::kEmptySlot) {
            return;
        }
    }
    const uint32_t have = inventory_.countAt(slot);
    const uint32_t next = std::min<uint32_t>(have + amount, 200);
    inventory_.applyUpdate(slot, itemId, next);

    if (bus_ != nullptr) {
        core::BotEvent event(core::EventType::InventoryChanged, id_, name_);
        event.detail = std::to_string(inventory_.usedSlots()) + '/' +
                       std::to_string(game::kTotalSlots);
        bus_->publish(std::make_shared<core::BotEvent>(std::move(event)));
    }
}

void Bot::applyNpcPacket(const protocol::GameUpdatePacket& update) {
    if (!hasWorld()) {
        return;
    }
    game::World& world = world_.world();
    const std::vector<uint8_t>& payload = update.extraData();
    if (!payload.empty()) {
        // Bulk form: a count followed by 30 byte records.
        const size_t count = payload[0];
        constexpr size_t kEntrySize = 30;
        for (size_t i = 0; i < count; ++i) {
            const size_t offset = 1 + i * kEntrySize;
            if (offset + kEntrySize > payload.size()) {
                break;
            }
            protocol::ByteReader reader(payload);
            reader.seek(offset);
            game::Npc npc;
            npc.type = reader.readU8();
            npc.id = reader.readU8();
            npc.x = reader.readF32();
            npc.y = reader.readF32();
            npc.destX = reader.readF32();
            npc.destY = reader.readF32();
            npc.unk1 = reader.readI32();
            npc.unk2 = reader.readI32();
            npc.variant = reader.readF32();
            npc.observedAtMs = nowMs();
            world.setNpc(npc);
        }
        return;
    }

    // Single form: animation_type carries the action, jump_count the npc index.
    game::Npc npc;
    npc.id = update.jumpCount();
    npc.type = update.objectType();
    switch (update.animationType()) {
    case protocol::npcAction::kAdd:
    case protocol::npcAction::kFullState:
        npc.x = update.vectorX();
        npc.y = update.vectorY();
        npc.destX = update.vectorX2();
        npc.destY = update.vectorY2();
        npc.unk1 = update.intX();
        npc.unk2 = update.intY();
        npc.variant = update.particleRotation();
        npc.observedAtMs = nowMs();
        world.setNpc(npc);
        break;
    case protocol::npcAction::kMoveTo:
        // MOVE carries a destination, not a replacement type/origin (gtools state.py).
        world.moveNpc(npc.id, update.vectorX2(), update.vectorY2(), update.intX(),
                      update.intY(), update.particleRotation(), nowMs());
        break;
    case protocol::npcAction::kDelete:
    case protocol::npcAction::kSucked:
    case protocol::npcAction::kDie:
        world.removeNpc(npc.id);
        break;
    default:
        break;
    }
}

bool Bot::updateLocalPosition(float x, float y) {
    // A position outside the world is a defect upstream, not a place the bot can
    // stand, and storing it disables the whole page: walkPath refuses every click
    // with "path start is outside the world" and the character is drawn off
    // canvas. One wrong field is enough (see the SetCharacterState note in
    // dispatchGameUpdate), so the bad value is dropped instead of kept.
    if (!std::isfinite(x) || !std::isfinite(y) || x < 0.0f || y < 0.0f ||
        x >= static_cast<float>(world_.width()) * 32.0f ||
        y >= static_cast<float>(world_.height()) * 32.0f) {
        return false;
    }
    return players_.updatePosition(localPlayerNetId(), x, y, 0, 0, game::PlayerState::Idle);
}

void Bot::onLocalTileCorrected(int32_t x, int32_t y) {
    positionEpoch_.fetch_add(1);
    if (walking()) {
        stopWalk();
        log(core::LogLevel::Warn, "bot %u: walk stopped after server moved the bot to %d,%d",
            id_, x, y);
    }
}

// ---------------------------------------------------------------------------
// Server text actions
// ---------------------------------------------------------------------------

void Bot::handleServerText(const std::string& text) {
    // The server's own `action|…` channel on a live session. Three verbs matter;
    // everything else (`action|play_sfx`, chat, the client's console lines) is
    // already logged by the connection and needs no reply.
    //
    // A refusal arrives as two frames: `action|log` carrying the phrase ("too
    // many people logging in", the ban text with its duration) and then
    // `action|logon_fail`. Only the pair says why, so the first is remembered.
    // It is never acted on alone: "the server will go into maintenance in 5
    // minutes" travels on the same verb and is a warning, not a refusal, and
    // ending a healthy session for it is worse than ignoring it. The verb set
    // and the ordering are what GTBot-JS (`client.js`), SylphieJS
    // (`engine/client.js` 1111-1150) and nxrth (`bot_handlers.cpp` 346-410) all
    // read.
    const std::string_view view(text);
    const size_t newline = view.find('\n');
    const std::string_view verb =
        view.substr(0, newline == std::string_view::npos ? view.size() : newline);

    // A join the server will not serve is explained on this same channel
    // ("That world is full", "You can't enter this world", the password
    // prompt), and until now those lines only reached the Debug log. While the
    // bot is waiting for world data they are the entire answer to "why is it
    // timing out", so they are lifted to INFO and colour-stripped. Bounded: the
    // state lasts at most the 30 s entry timeout, and chat/sound verbs are not
    // a join answer.
    if (state_.load() == BotState::EnteringWorld && !verb.empty() &&
        verb != "action|input" && verb != "action|play_sfx") {
        std::string line = game::colorStripped(text);
        // `action|log` carries its words on the next line as `msg|...`; the
        // marker is wire punctuation, not something a reader wants.
        const size_t firstBreak = line.find('\n');
        if (firstBreak != std::string::npos) {
            line = line.substr(firstBreak + 1);
        }
        if (line.rfind("msg|", 0) == 0) {
            line.erase(0, 4);
        }
        const size_t cut = line.find('\n');
        if (cut != std::string::npos) {
            line.resize(cut);
        }
        if (!line.empty()) {
            log(core::LogLevel::Info, "bot %u: server said while entering a world: %s", id_,
                line.c_str());
        }
    }

    if (verb == "action|request_token") {
        // The server wants a fresh ltoken for this session. nxrth re-runs its
        // login here (`reconnect_main(true)`); a bot that ignores it keeps a
        // session the server will not serve, and whatever it does next is
        // traffic on an account the server has already asked to re-authenticate.
        if (tokenRefreshUsed_.exchange(true)) {
            log(core::LogLevel::Warn,
                "bot %u: the server asked for a fresh token again; one reconnect per session",
                id_);
            return;
        }
        tokenRefreshRequested_.store(true);
        log(core::LogLevel::Info, "bot %u: the server asked for a fresh login token", id_);
        return;
    }

    if (verb == "action|log") {
        if (game::classifyGameServerRefusal(text).kind.empty()) {
            return;  // ordinary console chatter, not a refusal phrase
        }
        const std::lock_guard lock(serverTextMutex_);
        lastServerLog_ = text;
        return;
    }

    if (verb != "action|logon_fail") {
        return;
    }

    std::string combined;
    {
        const std::lock_guard lock(serverTextMutex_);
        combined.swap(lastServerLog_);
    }
    combined += text;
    // A bare `action|logon_fail` classifies as rate_limited (15 s), which is the
    // right default: slow down, never retry at once.
    const game::LoginCooldown refusal = game::classifyGameServerRefusal(combined);
    log(core::LogLevel::Warn, "bot %u: the server ended the session (%s)", id_,
        refusal.reason.c_str());
    {
        const std::lock_guard lock(serverTextMutex_);
        pendingRefusal_ = refusal;
    }
}

void Bot::applyServerRefusals(uint64_t now) {
    std::optional<game::LoginCooldown> refusal;
    {
        const std::lock_guard lock(serverTextMutex_);
        refusal.swap(pendingRefusal_);
    }
    if (refusal.has_value()) {
        const game::LoginCooldown& held = *refusal;
        // The same policy `start()` applies to a refused login, because this is
        // the same refusal: a ban, an update requirement and a wrong password
        // are permanent until the credentials change, and everything else names
        // the wait the server itself asks for. The two clocks are the same pair
        // start() uses: the cooldown is monotonic, the hold is wall clock.
        const std::string reason = held.detail.empty() ? held.reason : held.detail;
        if (held.stop) {
            startCooldownUntilMs_.store(0);
            startStopped_.store(true);
            setLoginHold(held.kind, reason, 0);
            log(core::LogLevel::Error,
                "bot %u: the server refused this account (%s); it is not logged in again until "
                "its credentials change",
                id_, reason.c_str());
        } else {
            const uint64_t waitMs = static_cast<uint64_t>(held.seconds) * 1000;
            startFailures_.store(0);
            startCooldownUntilMs_.store(waitMs == 0 ? 0 : now + waitMs);
            setLoginHold(held.kind, reason, waitMs == 0 ? 0 : wallNowMs() + waitMs);
            log(core::LogLevel::Warn, "bot %u: not logging in again for %u s (%s)", id_,
                held.seconds, reason.c_str());
        }
        connection_.disconnect(DisconnectReason::Kicked, reason);
        disconnectReason_.store(DisconnectReason::Kicked);
        // The session is over, so the world it was standing in is too. Leaving
        // `world_` populated is what kept a live ban on screen as "in world
        // GM1AL" for ten minutes, drawing a map whose clicks went nowhere
        // (2026-10-22).
            if (automation_) {
            automation_->cancelAll();
        }
        world_.reset("");
        players_.clear();
        // A ban is not an error to retry: it gets its own state so the UI says
        // what happened rather than "error".
        setState(held.kind == "banned" ? BotState::Banned : BotState::Error);
    }
    if (tokenRefreshRequested_.exchange(false)) {
        // A full reconnect, which is what renews the token: the connect path
        // already refreshes a stored ltoken through checktoken
        // (BotConnection::connect, the tokenOnly branch).
        log(core::LogLevel::Info, "bot %u: reconnecting to renew the login token", id_);
        static_cast<void>(reconnect());
    }
}

bool Bot::tickOwnerFollow(uint64_t now) {
    if (state() != BotState::InWorld || !hasWorld() || !automation_->idle() || walking()) return false;
    std::string owner;
    size_t maxNodes;
    {
        const std::lock_guard lock(mutex_);
        owner = config_.chatOwner;
        maxNodes = config_.pathfindingMaxNodes;
    }
    const auto target = players_.followTiles(trimView(owner));
    if (!target) return false;
    if (std::max(std::abs(target->localX - target->ownerX),
                 std::abs(target->localY - target->ownerY)) <= 1 ||
        now < pacer_.readyAt(ActionKind::Walk)) return true;

    const auto generation = worldGeneration();
    const auto path = Pathfinder::findDirectional(world_.world(), target->localX, target->localY,
                                                  target->ownerX, target->ownerY, maxNodes);
    if (path.hasValue() && path.value().nodes.size() > 1 && generation == worldGeneration() &&
        state() == BotState::InWorld) {
        const auto& next = path.value().nodes[1];
        static_cast<void>(moveTo(next.x, next.y));
    }
    return true;
}

void Bot::tickAutoCollect(uint64_t now) {
    const auto task = automation_ ? automation_->currentTaskName() : std::string{};
    const bool ready = state() == BotState::InWorld && hasWorld() && localPlayer() != nullptr &&
                       !worldSearchActive_.load() && !dirtFarmDonating_.load() &&
                       task != "factory" && task != "farm rotation" &&
                       autoFarmSettings().autoCollect;
    const uint64_t generation = worldGeneration();
    if (!ready || generation != autoCollectWorld_) autoCollector_.reset();
    if (ready && autoCollector_ == nullptr) {
        CollectProfile profile;
        profile.stopWhenFull = false;
        autoCollector_ = std::make_unique<AutoCollectTask>(std::move(profile), std::vector<uint16_t>{}, true);
        if (!autoCollector_->start(*this).isOk()) autoCollector_.reset();
        autoCollectWorld_ = generation;
    }
    autoCollectActive_.store(autoCollector_ != nullptr);
    if (autoCollector_ != nullptr) {
        if (automationOwnsCollection()) return;
        // An explicit collector already owns this tick when the queue runs.
        if (!config_.startPaused && task == "auto-collect") return;
        auto cleanup = CollectCleanup::None;
        if (automation_->currentTaskState() == TaskState::Running) {
            if (task == AutoClearWorldTask::kName) cleanup = CollectCleanup::ClearWorld;
            if (task == DirtFarmTask::kName) cleanup = CollectCleanup::DirtFarm;
        }
        autoCollector_->updateStanding(*this, now, cleanup);
    }
}

const BotConfig::AutoBuyPackSettings::PackInfo&
BotConfig::AutoBuyPackSettings::packInfo(Pack pack) {
    for (const PackInfo& info : kPacks) {
        if (info.pack == pack) return info;
    }
    return kPacks.front();
}

BotConfig::AutoBuyPackSettings::Pack
BotConfig::AutoBuyPackSettings::packFromStoreId(std::string_view storeId) {
    for (const PackInfo& info : kPacks) {
        if (storeId == packStoreId(info.pack)) return info.pack;
    }
    // A missing or unknown id (an old bots.json has no pack key at all) is the
    // plain World Lock pack: the behaviour before pack choice existed.
    return Pack::WorldLock;
}

const char* BotConfig::AutoBuyPackSettings::packStoreId(Pack pack) {
    switch (pack) {
        case Pack::WorldLock10: return "world_lock_10_pack";
        case Pack::SignalJammer: return "signal_jammer";
        case Pack::WorldLock: break;
    }
    return "world_lock";
}

const char* BotConfig::AutoBuyPackSettings::packLabel(Pack pack) {
    switch (pack) {
        case Pack::WorldLock10: return "World Lock x10";
        case Pack::SignalJammer: return "Signal Jammer";
        case Pack::WorldLock: break;
    }
    return "World Lock x1";
}

int BotConfig::AutoBuyPackSettings::packIndex(Pack pack) {
    for (size_t i = 0; i < kPacks.size(); ++i) {
        if (kPacks[i].pack == pack) return static_cast<int>(i);
    }
    return 0;
}

bool BotConfig::AutoBuyPackSettings::validStorageWorld(std::string_view world) {
    return !world.empty() && world.size() <= 32 && std::all_of(world.begin(), world.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    });
}

bool BotConfig::AutoWearSettings::validStorageWorld(std::string_view world) {
    // "WORLD" or "WORLD|DOOR": the pipe form is what warp() itself parses, so
    // one lowercase letter would split a world into two names. The door id is
    // the game's own; keep it verbatim (letters and digits).
    const size_t pipe = world.find('|');
    const std::string_view name = world.substr(0, pipe);
    if (name.empty() || name.size() > 32 || !validStorageWorld(name)) return false;
    if (pipe == std::string_view::npos) return true;
    const std::string_view door = world.substr(pipe + 1);
    return !door.empty() && door.size() <= 32 &&
           std::all_of(door.begin(), door.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
           });
}

bool Bot::tickAutoBuyPack(uint64_t now) {
    using Settings = BotConfig::AutoBuyPackSettings;
    using Phase = AutoBuyPackRun::Phase;
    constexpr uint64_t kRequestTimeoutMs = 15000;
    constexpr uint64_t kWarpTimeoutMs = 35000;
    auto& run = autoBuyPackRun_;
    const BotState current = state();
    const auto settings = [this] {
        const std::lock_guard lock(mutex_);
        return config_.autoBuyPack;
    }();
    if (!settings.enabled) run.blocked = false;
    if (run.phase == Phase::Idle) {
        const Settings::PackInfo info = settings.selectedPack();
        if (!settings.enabled || run.blocked || now < run.nextStart ||
            current != BotState::InWorld || !hasWorld() || localPlayer() == nullptr ||
            !inventoryReceived() || !hasBalance() ||
            gems() < static_cast<uint64_t>(std::max(info.price, settings.gemsLimit)) ||
            ftueActive_.load() || tutorialRefused_.load() || config_.startPaused ||
            worldSearchActive_.load() || dirtFarmDonating_.load() ||
            (automation_ != nullptr && (automation_->reconnectPending() || automation_->hasTaskNamed("auto-cook"))) ||
            !Settings::validStorageWorld(settings.storageWorld) ||
            lower(world_.name()) == lower(settings.storageWorld)) {
            return false;
        }
        if (inventory_.countOf(info.itemId) == 0 && inventory_.isFull()) return false;

        run.origin = world_.name();
        run.storage = settings.storageWorld;
        run.phase = Phase::Buy;
        run.storeId = Settings::packStoreId(info.pack);
        run.itemId = info.itemId;
        run.price = info.price;
        run.quantity = static_cast<uint32_t>(info.quantity);
        run.originalCount = inventory_.countOf(info.itemId);
        run.deadline = now + kRequestTimeoutMs;
        stopWalk();
        log(core::LogLevel::Info, "auto-buy pack: buying %s (%s, %d gems)",
            Settings::packLabel(info.pack), Settings::packStoreId(info.pack), info.price);
    }
    if (!isOnline(current)) {
        if (current == BotState::Banned || current == BotState::Disconnected || current == BotState::Error) {
            run.blocked = settings.enabled;
            run.phase = Phase::Idle;
            log(core::LogLevel::Warn, "auto-buy pack: session ended; check inventory before re-enabling");
        }
        return false;
    }

    const auto finish = [&] {
        run.phase = Phase::Idle;
        run.nextStart = now + 5000;
    };
    const auto returnToWork = [&](const char* error) {
        if (error != nullptr) {
            run.blocked = settings.enabled;
            log(core::LogLevel::Warn, "auto-buy pack: %s", error);
        }
        run.phase = Phase::Return;
        run.warpSent = false;
        run.deadline = now + kWarpTimeoutMs;
    };
    const auto atWorld = [&](std::string_view target) {
        return current == BotState::InWorld && hasWorld() && lower(world_.name()) == lower(std::string(target));
    };
    const auto warpTo = [&](std::string_view target) {
        if (run.warpSent || (current != BotState::Connected && current != BotState::InWorld)) {
            return true;
        }
        const auto status = warpForAutomation(target);
        if (status.isOk()) run.warpSent = true;
        return status.isOk() || pacedOut(status);
    };

    switch (run.phase) {
    case Phase::Idle:
        return false;
    case Phase::Buy: {
        if (!settings.enabled || !atWorld(run.origin) || gems() < static_cast<uint64_t>(run.price) ||
            now >= run.deadline) {
            returnToWork("purchase interrupted; any confirmed pack items stay in inventory");
            break;
        }
        run.countBeforeAction = inventory_.countOf(run.itemId);
        run.gemsBeforeBuy = gems();
        const auto result = buy(run.storeId);
        if (pacedOut(result)) break;
        if (!result.isOk()) {
            returnToWork("store request failed");
            break;
        }
        run.phase = Phase::ConfirmBuy;
        run.deadline = now + kRequestTimeoutMs;
        break;
    }
    case Phase::ConfirmBuy:
        // Confirmed only when BOTH answers arrive: the pack's full quantity in
        // the bag and the price gone from the balance. Either alone could be
        // another feature's doing, and dropping on a guess would store items
        // this run never bought.
        if (inventory_.countOf(run.itemId) >= run.countBeforeAction + run.quantity &&
            gems() <= run.gemsBeforeBuy - static_cast<uint64_t>(run.price)) {
            run.phase = Phase::Storage;
            run.warpSent = false;
            run.deadline = now + kWarpTimeoutMs;
        } else if (now >= run.deadline) {
            returnToWork("store purchase was not confirmed; check inventory before re-enabling");
        }
        break;
    case Phase::Storage:
        if (!settings.enabled || now >= run.deadline) {
            returnToWork("storage trip interrupted; purchased pack items stay in inventory");
        } else if (atWorld(run.storage)) {
            if (localPlayer() == nullptr) break;
            run.countBeforeAction = inventory_.countOf(run.itemId);
            if (run.countBeforeAction < run.originalCount + run.quantity) {
                returnToWork("purchased pack items are missing");
                break;
            }
            const auto result = drop(run.itemId, run.quantity);
            if (pacedOut(result) || (!result.isOk() && result.error().code() == ErrorCode::ALREADY_RUNNING)) break;
            if (!result.isOk()) {
                returnToWork("could not start the drop");
                break;
            }
            run.phase = Phase::ConfirmDrop;
            run.deadline = now + kRequestTimeoutMs;
        } else if (!warpTo(run.storage)) {
            returnToWork("could not warp to the storage world");
        }
        break;
    case Phase::ConfirmDrop:
        if (atWorld(run.storage) && inventory_.countOf(run.itemId) <= run.countBeforeAction - run.quantity) {
            log(core::LogLevel::Info, "auto-buy pack: dropped %u pack item(s) in %s",
                run.quantity, run.storage.c_str());
            returnToWork(nullptr);
        } else if (now >= run.deadline) {
            returnToWork("drop was not confirmed; check inventory before re-enabling");
        }
        break;
    case Phase::Return:
        if (atWorld(run.origin)) {
            if (localPlayer() == nullptr && now < run.deadline) break;
            finish();
            return false;
        }
        if (now >= run.deadline || !warpTo(run.origin)) {
            run.blocked = settings.enabled;
            log(core::LogLevel::Warn, "auto-buy pack: could not return to %s", run.origin.c_str());
            if (automation_ != nullptr) automation_->cancelAll();
            finish();
        }
        break;
    }
    return true;
}

bool Bot::tickAutoWear(uint64_t now) {
    using Phase = AutoWearRun::Phase;
    using Settings = BotConfig::AutoWearSettings;
    constexpr uint64_t kWarpTimeoutMs = 35000;
    constexpr uint64_t kCollectTimeoutMs = 30000;
    auto& run = autoWearRun_;
    const BotState current = state();
    const auto settings = [this] {
        const std::lock_guard lock(mutex_);
        return config_.autoWear;
    }();

    // A slug of the item id is not needed: the slot is the item's own clothing
    // type, which is what the game itself uses (hand = 5 for a Pickaxe). A
    // non-wearable id is refused rather than sent as a guess.
    const auto slotFor = [this](uint32_t itemId) -> std::optional<size_t> {
        const game::ItemDatabase* catalogue = items_;
        if (catalogue == nullptr) return std::nullopt;
        const game::ItemDefinition* definition = catalogue->find(static_cast<uint16_t>(itemId));
        if (definition == nullptr || definition->clothingType >= game::kEquipmentSlots) {
            return std::nullopt;
        }
        return static_cast<size_t>(definition->clothingType);
    };
    const auto equippedAlready = [this](uint32_t itemId, size_t slot) {
        return inventory_.equipped(slot) == itemId;
    };

    if (!settings.enabled || settings.itemId == 0 || settings.itemId > 0xFFFF) {
        run.blocked = false;
        if (run.phase != Phase::Idle) {
            run.phase = Phase::Idle;
            run.warpSent = false;
        }
        return false;
    }
    // A corrected item id or storage world is a new decision: unblock it.
    if (run.lastItem != settings.itemId || run.lastStorage != settings.storageWorld) {
        run.lastItem = settings.itemId;
        run.lastStorage = settings.storageWorld;
        run.blocked = false;
    }
    if (current != BotState::InWorld || !hasWorld() || localPlayer() == nullptr ||
        !inventoryReceived() || config_.startPaused || worldSearchActive_.load() ||
        dirtFarmDonating_.load() || ftueActive_.load() || tutorialRefused_.load()) {
        // A session that ended mid-trip restarts the decision from scratch on
        // the next one: the "already carried" check is what makes the reconnect
        // path cheap.
        if (!isOnline(current)) {
            run.phase = Phase::Idle;
            run.warpSent = false;
        }
        return false;
    }
    const auto itemId = static_cast<uint16_t>(settings.itemId);
    const auto slot = slotFor(settings.itemId);
    if (!slot) {
        if (!run.blocked) {
            log(core::LogLevel::Warn, "auto wear: item %u is not a wearable this build knows",
                settings.itemId);
            run.blocked = true;
        }
        return false;
    }

    if (run.phase == Phase::Idle) {
        if (run.blocked) return false;
        if (equippedAlready(itemId, *slot)) return false;
        if (inventory_.countOf(itemId) > 0) {
            // The reconnect rule: the item is already carried, so the storage
            // trip is skipped entirely and it is put straight on.
            run.phase = Phase::Wear;
            return true;
        }
        if (!Settings::validStorageWorld(settings.storageWorld)) {
            if (!run.blocked) {
                log(core::LogLevel::Warn,
                    "auto wear: %u is not in the backpack and the supplies world is not set",
                    settings.itemId);
                run.blocked = true;
            }
            return false;
        }        run.origin = world_.name();
        run.storage = settings.storageWorld;
        run.phase = Phase::ToStorage;
        run.warpSent = false;
        run.deadline = now + kWarpTimeoutMs;
        stopWalk();
        log(core::LogLevel::Info, "auto wear: fetching item %u from %s", settings.itemId,
            run.storage.c_str());
        return true;
    }

    if (!isOnline(current)) {
        // Unreachable in this frame (the gate above returned), but a defensive
        // reset keeps a stale phase from surviving into the next session.
        run.phase = Phase::Idle;
        run.warpSent = false;
        return false;
    }

    const auto finish = [&] {
        run.phase = Phase::Idle;
        run.warpSent = false;
        run.blocked = false;
    };
    const auto atWorld = [&](std::string_view target) {
        return hasWorld() && lower(world_.name()) == lower(std::string(target));
    };
    const auto warpTo = [&](std::string_view target) {
        if (run.warpSent || (current != BotState::Connected && current != BotState::InWorld)) {
            return true;
        }
        const auto status = warpForAutomation(target);
        if (status.isOk()) run.warpSent = true;
        return status.isOk() || pacedOut(status);
    };
    const auto returnOrFinish = [&] {
        if (run.origin.empty() || atWorld(run.origin)) {
            finish();
            return false;
        }
        run.phase = Phase::Return;
        run.warpSent = false;
        run.deadline = now + kWarpTimeoutMs;
        return true;
    };

    switch (run.phase) {
    case Phase::Idle:
        return false;
    case Phase::Wear: {
        if (equippedAlready(itemId, *slot)) {
            log(core::LogLevel::Info, "auto wear: wearing item %u", settings.itemId);
            return returnOrFinish();
        }
        if (inventory_.countOf(itemId) == 0) {
            log(core::LogLevel::Warn, "auto wear: item %u disappeared before it could be worn",
                settings.itemId);
            finish();
            return false;
        }
        const auto worn = wear(itemId, *slot);
        if (pacedOut(worn)) return true;
        if (!worn.isOk()) {
            log(core::LogLevel::Warn, "auto wear: could not wear item %u: %s", settings.itemId,
                worn.error().toString().c_str());
            run.blocked = true;
            finish();
            return false;
        }
        // The equip echo is the confirmation; wait for it next tick.
        return true;
    }
    case Phase::ToStorage:
        if (!settings.enabled) {
            finish();
            return false;
        }
        if (atWorld(run.storage)) {
            run.phase = Phase::Collect;
            run.deadline = now + kCollectTimeoutMs;
            return true;
        }
        if (now >= run.deadline || !warpTo(run.storage)) {
            log(core::LogLevel::Warn, "auto wear: could not reach %s", run.storage.c_str());
            run.blocked = true;
            return returnOrFinish();
        }
        return true;
    case Phase::Collect: {
        if (!atWorld(run.storage)) {
            run.phase = Phase::ToStorage;
            run.warpSent = false;
            run.deadline = now + kWarpTimeoutMs;
            return true;
        }
        if (inventory_.countOf(itemId) > 0) {
            run.phase = Phase::Wear;
            return true;
        }
        if (now >= run.deadline) {
            log(core::LogLevel::Warn, "auto wear: no item %u on the ground in %s",
                settings.itemId, run.storage.c_str());
            run.blocked = true;
            return returnOrFinish();
        }
        const auto result = pickupMaterials(*this, std::span{&itemId, 1});
        if (result.hasError()) {
            log(core::LogLevel::Warn, "auto wear: pickup failed: %s",
                result.error().toString().c_str());
            run.blocked = true;
            return returnOrFinish();
        }
        return true;
    }
    case Phase::Return:
        if (atWorld(run.origin)) {
            finish();
            return false;
        }
        if (now >= run.deadline || !warpTo(run.origin)) {
            log(core::LogLevel::Warn, "auto wear: could not return to %s", run.origin.c_str());
            finish();
        }
        return true;
    }
    return false;
}

void Bot::tick(uint64_t now) {
    if (pendingModDisconnect_.exchange(false)) {
        static_cast<void>(stop(DisconnectReason::UserRequest));
        return;
    }
    if (worldHandshakeFailed_.exchange(false)) {
        static_cast<void>(stopSession(DisconnectReason::NetworkError,
                                      suspendAutomationForReconnect()));
        setState(BotState::Error);
        return;
    }
    // The world-entry timeout runs even for a paused bot: it is a connection
    // health check, not automation, and a paused session must not be able to
    // sit in EnteringWorld forever either.
    constexpr uint64_t kEnteringWorldTimeoutMs = 30000;
    if (state_.load() == BotState::EnteringWorld) {
        const uint64_t enteredAt = stateEnteredAtMs_.load();
        const uint64_t elapsed = enteredAt != 0 && now > enteredAt ? now - enteredAt : 0;
        constexpr uint64_t kJoinRetryIntervalMs = 6000;
        const uint64_t retryWindow = elapsed / kJoinRetryIntervalMs;
        const bool redirected = waitingForRedirectedMap_.load();
        std::string requested;
        {
            const std::lock_guard lock(warpMutex_);
            if (state() == BotState::EnteringWorld && stateEnteredAtMs_.load() == enteredAt &&
                !pendingWarpWorld_.empty()) {
                if (redirected && retryWindow > 0 && !redirectedJoinRetried_ &&
                    elapsed < kEnteringWorldTimeoutMs) {
                    // Reserve a retry for the new subserver even if the old host
                    // used the regular budget. Another redirect cannot rearm it.
                    redirectedJoinRetried_ = true;
                    requested = pendingWarpWorld_;
                } else if (!redirected && retryWindow > worldRetryCount_ && retryWindow <= 3) {
                    worldRetryCount_ = static_cast<uint32_t>(retryWindow);
                    requested = pendingWarpWorld_;
                }
            }
        }
        if (!requested.empty() && state() == BotState::EnteringWorld &&
            stateEnteredAtMs_.load() == enteredAt) {
            log(core::LogLevel::Info, "bot %u: re-sending join_request for '%s'",
                id_, requested.c_str());
            // A session that never received an inventory is half-open: the
            // server still believes the previous session is in the world, so a
            // join to it is a silent no-op (live 2026-12-10 02:39:23: three
            // unanswered joins, then the 30 s timeout). Leaving the server-side
            // world first is what clears that state. Only on the last retry and
            // only when no inventory ever arrived: a working session must never
            // be sent a quit in the middle of a join.
            if (!inventoryReceived() && !hasWorld() && retryWindow >= 3) {
                log(core::LogLevel::Info,
                    "bot %u: no inventory this session; leaving the stale server world before the last join",
                    id_);
                static_cast<void>(connection_.sendText(protocol::netid::GameMessage,
                                                       "action|quit_to_exit\n"));
            }
            // The initial warp already asked to leave. The old map can still
            // be loaded locally while the server is processing that request.
            const core::Status joined = connection_.joinWorld(requested, false);
            if (!joined.isOk()) {
                log(core::LogLevel::Warn, "bot %u: join retry failed: %s", id_,
                    joined.error().toString().c_str());
            }
        }
        if (elapsed > kEnteringWorldTimeoutMs && state() == BotState::EnteringWorld &&
            stateEnteredAtMs_.load() == enteredAt) {
            log(core::LogLevel::Warn, "bot %u timed out waiting for world data (%.1f s)", id_,
                elapsed / 1000.0);
            static_cast<void>(suspendAutomationForReconnect());
            connection_.disconnect(DisconnectReason::NetworkError,
                                   "timeout waiting for world data");
            disconnectReason_.store(DisconnectReason::NetworkError);
            // Leave EnteringWorld, or this fires again on every tick: the
            // disconnect does not change the state, so the bot would keep
            // logging the timeout and re-disconnecting until something else
            // stopped it. The old code did exactly that, once per tick.
            setState(BotState::Error);
            return;
        }
    }

    // World-entry redirect (OnSendToServer) is stuck if the new subserver never
    // greets: Connecting early-return keeps it from being called session loss,
    // so without this timeout it would sit in ChangingSubserver forever
    // (observed 2026-11-09: redirect to 177:17135, socket closed 31 s later).
    constexpr uint64_t kChangingSubserverTimeoutMs = 30000;
    if (state_.load() == BotState::ChangingSubserver) {
        const uint64_t startedAt = stateEnteredAtMs_.load();
        if (startedAt != 0 && now > startedAt && now - startedAt > kChangingSubserverTimeoutMs) {
            log(core::LogLevel::Warn, "bot %u timed out waiting for subserver (%.1f s)", id_,
                (now - startedAt) / 1000.0);
            static_cast<void>(suspendAutomationForReconnect());
            connection_.disconnect(DisconnectReason::NetworkError,
                                   "timeout waiting for subserver");
            disconnectReason_.store(DisconnectReason::NetworkError);
            setState(BotState::Error);
            return;
        }
    }

    const uint32_t maxPingMs = maxPingMs_.load();
    // A disconnected socket clears pingMs; zero is "not measured", not healthy.
    const uint32_t pingMs = connection_.pingMs();
    if (maxPingMs > 0 && pingMs > maxPingMs && isOnline(state_.load())) {
        const std::string detail = "ping " + std::to_string(pingMs) + " ms exceeded maximum " +
                                   std::to_string(maxPingMs) + " ms";
        log(core::LogLevel::Warn, "bot %u: %s", id_, detail.c_str());
        static_cast<void>(stopSession(DisconnectReason::PingLimit, false));
        return;
    }

    // What the server said about this session, applied here because the reactor
    // thread that received it must not tear down its own socket. Session health,
    // like the timeout above, so it runs even for a paused bot.
    applyServerRefusals(now);

    // The reactor clears the connection's own flag when the socket leaves
    // Connected, but nothing here was watching it: a live 2026-10-22 session was
    // banned at 16:43:24, its socket read Closed from 16:43:35, and the bot drew
    // "in world GM1AL" for the next ten minutes -- answering a click with a
    // packet that had nowhere to go. The latch is consumed rather than read, so
    // a bot that never had a socket (a test fixture) is not mistaken for one that
    // lost it, and one loss is reported once.
    if (connection_.consumeSessionLoss() && isOnline(state_.load())) {
        stopChatSpam();
        log(core::LogLevel::Warn, "bot %u: the game session is gone (the socket closed)", id_);
        if (automation_) {
            factoryResumePending_.store(automation_->hasTaskNamed("factory"));
            if (!suspendAutomationForReconnect()) automation_->cancelAll();
        }
        world_.reset("");
        players_.clear();
        disconnectReason_.store(DisconnectReason::ServerClosed);
        setState(BotState::Error);
        return;
    }

    applyLockAccessAnswer();
    applyItemDialogAnswer(!config_.startPaused);
    if (tickAutoBuyPack(now)) return;
    if (tickAutoWear(now)) return;
    applyAutoPortal();
    {
        const std::lock_guard lock(chatSpamMutex_);
        if (chatSpam_ != nullptr) chatSpam_->update(*this, now);
    }
    static_cast<void>(tickOwnerFollow(now));
    if (config_.startPaused) {
        // Explicit starts can run while background automation is paused.
        if (automation_) {
            const std::string task = automation_->currentTaskName();
            if (task == "auto-cook") static_cast<void>(automation_->cancelTaskNamed(task));
            if ((task == "place-break" && hasWorld()) || task == DirtFarmTask::kName ||
                task == AutoClearWorldTask::kName || task == "factory" ||
                task == "farm rotation" || task == "auto-surgery" ||
                task == "auto-crime") automation_->tick(now);
        }
        tickAutoCollect(now);
        return;
    }
    // A click-to-walk target advances one step per tick, which is what lets the
    // whole route ride the walk pacer instead of a click buying one tile.
    const core::Status walkStatus = pumpWalk();
    if (!walkStatus.isOk() && !pacedOut(walkStatus)) {
        log(core::LogLevel::Warn, "bot %u: walk stopped: %s", id_,
            walkStatus.error().toString().c_str());
    }
    applyChatMoveCommand();
    // Allow one tutorial task per login because the server may already have
    // confirmed some steps when a task finishes or stops.
    //
    // A seller-token session can reach a different state: no FTUE flag, no
    // tutorial world pushed (the Gazette dialog is all the server sends after
    // enter_game), and any world except the account's own refused with "must
    // complete the tutorial first". The only door such an account opens is its
    // own world, so warp there once after an explicit refusal. A normal FTUE
    // login gets SendMapData from the server. Only latch the warp on a sent join.
    const bool autoTutorial = [this] {
        const std::lock_guard lock(mutex_);
        return config_.autoTutorial;
    }();
    if (autoTutorial && !hasWorld() && tutorialRefused_.load() &&
        !tutorialWarped_.load() && !tutorialQueued_.load()) {
        std::string own = growId();
        for (char& c : own) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        // The tutorial world is named after the account (retail capture 181823:
        // a world named after the account, uppercase). Without a known GrowID
        // there is nothing to warp to; wait for SetHasGrowID.
        if (!own.empty() && own.size() <= 32) {
            if (warpForAutomation(own).isOk()) {
                tutorialWarped_.store(true);
                log(core::LogLevel::Info,
                    "bot %u: auto tutorial warping to the account's own world '%s'", id_,
                    own.c_str());
            }
        }
    }
    if (autoTutorial && hasWorld() && !tutorialQueued_.load() &&
        now >= tutorialNextRetryAtMs_.load() && automation_ != nullptr) {
        if (!ftueActive_.load() && tutorialRefused_.load()) {
            if (TutorialTask::matchesTutorialWorld(lower(growId()), lower(world_.name()),
                                                   tutorialWarped_.load())) {
                ftueActive_.store(true);
            }
        }
        if (ftueActive_.load() && automation_->enqueue(std::make_shared<TutorialTask>(), 1).isOk()) {
            tutorialQueued_.store(true);
            log(core::LogLevel::Info, "bot %u: auto tutorial queued in world '%s'", id_,
                world_.name().c_str());
        }
    }
    if (automation_) {
        if (factoryResumePending_.load() && isOnline(state_.load()) &&
            inventoryReceived() && automation_->idle() && factoryResumePending_.exchange(false)) {
            static_cast<void>(automation_->enqueue(
                std::make_shared<FactoryTask>(configSnapshot().factory), 1));
        }
        automation_->tick(now);
    }

    // Publish this bot's view for the rest of the fleet, then run the enabled
    // fleet modules. Publishing is a small copy under a shared lock; the modules
    // read the others and claim their targets.
    if (fleet_ != nullptr) {
        FleetBotView view;
        view.id = id_;
        view.name = name_;
        view.online = isOnline(state_.load());
        view.inWorld = hasWorld();
        view.worldName = world_.name();
        if (const game::Player* player = players_.local(); player != nullptr) {
            view.x = player->x;
            view.y = player->y;
        }
        view.updatedAtMs = now;
        fleet_->upsert(view);

        if (hasWorld() && isOnline(state_.load())) {
            const AutomationConfig config = fleet_->config();
            for (const auto& module : fleetModules_) {
                if (config.isEnabledFor(std::string(module->name()), id_)) {
                    module->tick(*this, *fleet_);
                }
            }
        }
    }
    // Punch, place and collect share the tile pacer. Give active work first use.
    tickAutoCollect(now);
}

void Bot::setFleet(FleetHandle fleet) { fleet_ = std::move(fleet); }

void Bot::addFleetModule(std::unique_ptr<FleetModule> module) {
    if (module != nullptr) {
        fleetModules_.push_back(std::move(module));
    }
}

std::vector<std::string> Bot::fleetModuleNames() const {
    std::vector<std::string> names;
    names.reserve(fleetModules_.size());
    for (const auto& module : fleetModules_) {
        names.emplace_back(module->name());
    }
    return names;
}

uint64_t Bot::uptimeMs() const {
    const uint64_t started = startedAtMs_.load();
    return started == 0 ? 0 : nowMs() - started;
}

void Bot::recordLoginAttempt() {
    // Bounded: the oldest entry is the one that leaves the window first anyway,
    // and a bot in a retry storm must not grow this without limit.
    constexpr size_t kMaxRemembered = 64;
    const std::lock_guard lock(loginTimesMutex_);
    loginTimesMs_.push_back(nowMs());
    while (loginTimesMs_.size() > kMaxRemembered) {
        loginTimesMs_.pop_front();
    }
}

uint32_t Bot::loginsLastHour() const {
    constexpr uint64_t kWindowMs = 3600ull * 1000ull;
    const uint64_t now = nowMs();
    const std::lock_guard lock(loginTimesMutex_);
    // Only the front can be out of the window: the deque is appended in order.
    // A timestamp ahead of `now` (clock stepped backwards) is kept rather than
    // dropped, so the count never folds to zero after a time correction.
    while (!loginTimesMs_.empty() && now > loginTimesMs_.front() &&
           now - loginTimesMs_.front() > kWindowMs) {
        loginTimesMs_.pop_front();
    }
    return static_cast<uint32_t>(loginTimesMs_.size());
}

BotSnapshot Bot::snapshot() const {
    BotSnapshot out;
    out.id = id_;
    out.name = name_;
    // The server's own answer wins: an ltoken login authenticated as a token, so
    // config_.username is only what the user typed (or a generated name).
    out.username = growId();
    if (out.username.empty()) {
        out.username = config_.username;
    }
    out.state = state_.load();
    out.activity = activity_.load();
    out.disconnectReason = disconnectReason_.load();
    out.worldName = world_.name();
    out.worldWidth = world_.width();
    out.worldHeight = world_.height();
    {
        const game::World& world = world_.world();
        const uint64_t revision = world.revision();
        std::lock_guard cacheLock(jammerCacheMutex_);
        if (jammerCacheRevision_ != revision) {
            bool active = false;
            if (world.loaded()) {
                const auto guard = world.readGuard();
                for (int32_t y = 0; y < world.height() && !active; ++y) {
                    for (int32_t x = 0; x < world.width(); ++x) {
                        const game::Tile* tile = world.tile(x, y);
                        if (tile != nullptr && tile->foreground == 226 && tile->isOn()) {
                            active = true;
                            break;
                        }
                    }
                }
            }
            jammerCacheActive_ = active;
            jammerCacheRevision_ = revision;
        }
        out.hiddenBySignalJammer = jammerCacheActive_;
    }

    const game::Player* player = players_.local();
    if (player != nullptr) {
        out.x = player->x;
        out.y = player->y;
    }
    const ConnectionStats stats = connection_.stats();
    out.pingMs = isOnline(out.state) ? stats.pingMs : 0;
    out.maxPingMs = maxPingMs_.load();
    out.packetsSent = stats.packetsSent;
    out.packetsReceived = stats.packetsReceived;
    out.uptimeMs = uptimeMs();
    out.playersInWorld = players_.size();
    out.inventoryUsed = inventory_.usedSlots();
    out.scriptName = config_.scriptName;
    out.hasGemBalance = hasBalance();
    out.gems = out.hasGemBalance ? gems() : inventory_.countOf(game::kGemItemId);
    out.hasGemBalance = out.hasGemBalance || out.gems > 0;
    out.hasLevel = levelKnown_.load();
    out.level = level_.load();
    {
        const std::lock_guard lock(maladyMutex_);
        const uint64_t now = nowMs();
        if (activeMalady_ != nullptr && (maladyEndsAtMs_ == 0 || maladyEndsAtMs_ > now)) {
            out.maladyName = activeMalady_;
            if (maladyEndsAtMs_ != 0) {
                out.maladyRemainingMs = maladyEndsAtMs_ - now;
            }
        }
        out.hasMalady = activeMalady_ == nullptr ? malady_.load() : !out.maladyName.empty();
    }
    if (config_.hasProxy()) {
        out.proxy = config_.proxyHost + ':' + std::to_string(config_.proxyPort);
    }
    {
        // The live connection's own settings, not the config: this is the path a
        // connected session is actually using, which is what the Switch column
        // reports. Read without the bot mutex because the connection owns them
        // and only writes them from applyConfiguration, which is not racing a
        // UI snapshot in practice; matching the existing reads above.
        const ConnectionSettings& settings = connection_.settings();
        out.socks5 = settings.useSocks5;
        if (settings.useSocks5) {
            out.activeProxy = settings.socks5.host + ':' + std::to_string(settings.socks5.port);
        }
    }
    if (automation_ != nullptr) {
        out.taskName = automation_->currentTaskName();
        out.taskState = automation_->currentTaskState();
    }
    {
        std::lock_guard lock(mutex_);
        out.lastError = lastError_;
    }
    {
        const std::lock_guard lock(holdMutex_);
        out.loginHoldKind = loginHoldKind_;
        out.loginHoldReason = loginHoldReason_;
        out.loginHoldUntilMs = loginHoldUntilMs_;
    }
    return out;
}


} // namespace zephyr::bot
