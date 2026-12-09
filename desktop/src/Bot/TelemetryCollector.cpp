#include "Bot/TelemetryCollector.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>

#include "Core/Json.hpp"
#include "Core/TaskManager.hpp"
#include "Game/Text/ColorCodes.hpp"

namespace zephyr::bot {
namespace {

uint64_t steadyNowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

int64_t unixSeconds() {
    return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::seconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count());
}

// How often a batch is sent and the status polled. Both are deliberately slow:
// the backend's own freshness window is 90 s, and telemetry every few seconds
// per client would be the traffic pattern the login gate exists to avoid. The
// values match the backend's default evaluation interval.
constexpr uint64_t kFlushIntervalMs = 10'000;
constexpr uint64_t kPollIntervalMs = 15'000;
constexpr uint32_t kRequestTimeoutMs = 8'000;

std::string compact(std::string_view text) {
    // Collapse whitespace the way the backend's sanitizeText does, so the same
    // broadcast from two colour-code variants is one local event, not two.
    std::string out;
    out.reserve(text.size());
    bool pendingSpace = false;
    for (char c : text) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (std::isspace(uc) != 0) {
            pendingSpace = !out.empty();
            continue;
        }
        if (pendingSpace) {
            out.push_back(' ');
            pendingSpace = false;
        }
        out.push_back(c);
    }
    return out;
}

} // namespace

std::optional<int64_t> parseGlobalOnlineCount(std::string_view stripped) {
    const size_t at = stripped.rfind(" online");
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    size_t end = at;
    while (end > 0 && std::isspace(static_cast<unsigned char>(stripped[end - 1])) != 0) {
        --end;
    }
    size_t begin = end;
    while (begin > 0) {
        const char c = stripped[begin - 1];
        if (std::isdigit(static_cast<unsigned char>(c)) != 0 || c == ',') {
            --begin;
        } else {
            break;
        }
    }
    if (begin == end) {
        return std::nullopt;
    }
    int64_t value = 0;
    bool any = false;
    for (size_t i = begin; i < end; ++i) {
        if (stripped[i] == ',') {
            continue;
        }
        any = true;
        value = value * 10 + (stripped[i] - '0');
    }
    if (!any) {
        return std::nullopt;
    }
    return value;
}

TelemetryCollector& TelemetryCollector::instance() {
    static TelemetryCollector collector;
    return collector;
}

void TelemetryCollector::noteOnlineCount(uint32_t botId, int64_t online) {
    if (online < 0) {
        return;
    }
    const std::lock_guard lock(mutex_);
    online_[botId] = online;
    onlineDirty_[botId] = online;
}

bool isGameBroadcast(std::string_view stripped) {
    std::string line = compact(stripped);
    std::transform(line.begin(), line.end(), line.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    const auto first = line.find_first_not_of("*< ");
    if (first == std::string::npos) return false;
    const std::string_view body = std::string_view(line).substr(first);
    constexpr std::string_view shortHeader = "[sb] ** from (";
    if (body.starts_with(shortHeader)) {
        const auto worldStart = body.find(") in [", shortHeader.size());
        if (worldStart == std::string_view::npos || worldStart == shortHeader.size()) return false;
        const auto worldEnd = body.find("] **", worldStart + 6);
        if (worldEnd == std::string_view::npos || worldEnd == worldStart + 6) return false;
        const auto suffix = body.substr(worldEnd + 4);
        return suffix.starts_with(":") || suffix.starts_with(" :");
    }
    auto world = body.find("(in ");
    if (world == std::string_view::npos) world = body.find("( in ");
    return (body.starts_with("broadcast from ") || body.starts_with("super-broadcast from ") ||
            body.starts_with("super broadcast from ")) &&
           world != std::string_view::npos && body.find(')', world) != std::string_view::npos;
}

void TelemetryCollector::noteSuspension(std::string text) {
    noteEvent(std::move(text), false);
}

void TelemetryCollector::noteBroadcast(std::string_view rawText) {
    std::string text = game::colorStripped(rawText);
    if (isGameBroadcast(text)) noteEvent(std::move(text), true, rawText);
}

void TelemetryCollector::noteEvent(std::string text, bool broadcast, std::string_view rawText) {
    std::string normalized = compact(text);
    if (normalized.empty()) {
        return;
    }
    if (broadcast && normalized.size() > 1024) return;
    QueuedEvent event{std::move(normalized), broadcast, unixSeconds(),
                      rawText.size() <= 1024 ? std::string(rawText) : std::string{}};
    const std::lock_guard lock(mutex_);
    if (std::ranges::any_of(events_, [&](const auto& queued) { return queued.sameMessage(event); })) {
        return;
    }
    if (events_.size() >= kMaxQueuedEvents) {
        events_.pop_front();
    }
    events_.push_back(std::move(event));
}

void TelemetryCollector::noteBotState(uint32_t botId, std::string state, bool suspended) {
    const std::lock_guard lock(mutex_);
    const auto next = std::make_pair(std::move(state), suspended);
    const auto it = botStates_.find(botId);
    if (it != botStates_.end() && it->second == next) {
        return;
    }
    botStates_[botId] = next;
    stateDirty_[botId] = next;
}

void TelemetryCollector::configure(const MonitorConfig& config, std::string code,
                                   std::string machineId, std::string serverBase) {
    const std::lock_guard lock(mutex_);
    config_ = config;
    code_ = std::move(code);
    machineId_ = std::move(machineId);
    if (!serverBase.empty()) {
        serverBase_ = std::move(serverBase);
    }
}

MonitorStatus TelemetryCollector::status() const {
    const std::lock_guard lock(mutex_);
    return status_;
}

void TelemetryCollector::resetForTesting() {
    const std::lock_guard lock(mutex_);
    online_.clear();
    onlineDirty_.clear();
    events_.clear();
    botStates_.clear();
    stateDirty_.clear();
    status_ = MonitorStatus{};
    nextFlushMs_ = 0;
    nextPollMs_ = 0;
}

size_t TelemetryCollector::pendingBroadcastsForTesting() const {
    const std::lock_guard lock(mutex_);
    return static_cast<size_t>(std::ranges::count_if(events_, &QueuedEvent::broadcast));
}

void TelemetryCollector::tick(core::TaskManager& tasks) {
    std::string serverBase;
    {
        const std::lock_guard lock(mutex_);
        if (!config_.enabled || code_.empty() || machineId_.empty()) {
            return;
        }
        serverBase = serverBase_;
    }
    if (serverBase.empty()) {
        return;
    }

    const uint64_t now = steadyNowMs();
    bool doFlush = false;
    {
        const std::lock_guard lock(mutex_);
        if (now >= nextFlushMs_ && !flushInFlight_.load()) {
            nextFlushMs_ = now + kFlushIntervalMs;
            doFlush = true;
        }
    }

    if (doFlush) {
        flushInFlight_.store(true);
        const core::Status queued = tasks.submit([this, serverBase] { flushNow(serverBase); });
        if (!queued.isOk()) {
            flushInFlight_.store(false);
        }
    }
    requestStatus(tasks);
}

void TelemetryCollector::requestStatus(core::TaskManager& tasks) {
    std::string serverBase;
    {
        const std::lock_guard lock(mutex_);
        const uint64_t now = steadyNowMs();
        if (serverBase_.empty() || now < nextPollMs_ || pollInFlight_.exchange(true)) return;
        nextPollMs_ = now + kPollIntervalMs;
        serverBase = serverBase_;
    }
    const core::Status queued = tasks.submit([this, serverBase] { pollNow(serverBase); });
    if (!queued.isOk()) pollInFlight_.store(false);
}

void TelemetryCollector::flushNow(std::string serverBase) {
    // Snapshot under the lock, then release it before the HTTP call: the bot
    // tick thread must never wait on a socket.
    MonitorConfig config;
    std::string code;
    std::string machineId;
    std::unordered_map<uint32_t, int64_t> samples;
    std::unordered_map<uint32_t, std::pair<std::string, bool>> states;
    std::vector<QueuedEvent> events;
    {
        const std::lock_guard lock(mutex_);
        config = config_;
        code = code_;
        machineId = machineId_;
        samples = onlineDirty_;
        states = stateDirty_;
        events.assign(events_.begin(), events_.end());
        onlineDirty_.clear();
        stateDirty_.clear();
        events_.clear();
    }

    if (!config.enabled || code.empty() || machineId.empty() || serverBase.empty()) {
        flushInFlight_.store(false);
        return;
    }
    if (samples.empty() && states.empty() && events.empty()) {
        // Nothing changed since the last send: stay quiet.
        flushInFlight_.store(false);
        return;
    }

    const int64_t now = unixSeconds();
    core::JsonValue root = core::JsonValue::object();
    root.set("code", code);
    root.set("machine_id", machineId);
    root.set("client_id", config.clientId);
    root.set("sent_at", now);

    core::JsonValue sampleArr = core::JsonValue::array();
    for (const auto& [botId, online] : samples) {
        core::JsonValue s = core::JsonValue::object();
        s.set("bot_id", std::to_string(botId));
        s.set("online", online);
        s.set("at", now);
        sampleArr.push(std::move(s));
    }
    root.set("samples", std::move(sampleArr));

    core::JsonValue eventArr = core::JsonValue::array();
    size_t colorBudget = 64 * 1024;
    for (const auto& event : events) {
        core::JsonValue e = core::JsonValue::object();
        e.set("kind", std::string(event.broadcast ? "broadcast" : "suspension"));
        e.set("text", event.text);
        e.set("at", event.at);
        if (!event.rawText.empty()) {
            const auto runs = game::colorRuns(event.rawText);
            if (runs.size() <= 32 && std::ranges::any_of(runs, &game::ColorRun::colored)) {
                auto colors = core::JsonValue::array();
                for (const auto& run : runs) {
                    if (run.text.empty()) continue;
                    auto span = core::JsonValue::object();
                    span.set("text", run.text);
                    if (run.colored) span.set("rgb", run.rgb);
                    colors.push(std::move(span));
                }
                const size_t bytes = colors.dump(0).size();
                if (bytes <= colorBudget) {
                    e.set("colors", std::move(colors));
                    colorBudget -= bytes;
                }
            }
        }
        eventArr.push(std::move(e));
    }
    root.set("events", std::move(eventArr));

    core::JsonValue botArr = core::JsonValue::array();
    for (const auto& [botId, state] : states) {
        core::JsonValue b = core::JsonValue::object();
        b.set("bot_id", std::to_string(botId));
        b.set("state", state.first);
        b.set("suspended", state.second);
        b.set("at", now);
        botArr.push(std::move(b));
    }
    root.set("bots", std::move(botArr));

    const std::string url = serverBase + "/v1/telemetry";
    const core::Result<net::HttpResponse> reply =
        http_.postJson(url, root.dump(0), kRequestTimeoutMs);
    if (reply.hasError()) {
        // A failed flush stays dirty: the next tick retries with the same
        // current-state samples. Telemetry never blocks the game.
        const std::lock_guard lock(mutex_);
        for (const auto& [botId, online] : samples) {
            online_[botId] = online;
            onlineDirty_[botId] = online;
        }
        for (const auto& [botId, state] : states) {
            botStates_[botId] = state;
            stateDirty_[botId] = state;
        }
        for (const auto& event : events) {
            if (events_.size() < kMaxQueuedEvents &&
                std::ranges::none_of(events_, [&](const auto& queued) { return queued.sameMessage(event); })) {
                events_.push_back(event);
            }
        }
        status_.backendError = reply.error().toString();
        status_.ok = false;
        flushInFlight_.store(false);
        return;
    }

    const net::HttpResponse& response = reply.value();
    if (response.ok()) {
        absorbStatusBody(response.body, true);
    } else {
        const std::lock_guard lock(mutex_);
        status_.ok = false;
        status_.backendError = "HTTP " + std::to_string(response.statusCode);
    }
    flushInFlight_.store(false);
}

void TelemetryCollector::pollNow(std::string serverBase) {
    const core::Result<net::HttpResponse> reply =
        http_.get(serverBase + "/v1/monitor/status", kRequestTimeoutMs);
    if (reply.hasError()) {
        const std::lock_guard lock(mutex_);
        status_.ok = false;
        status_.backendError = reply.error().toString();
        pollInFlight_.store(false);
        return;
    }
    const net::HttpResponse& response = reply.value();
    if (response.ok()) {
        absorbStatusBody(response.body, true);
    } else {
        const std::lock_guard lock(mutex_);
        status_.ok = false;
        status_.backendError = "HTTP " + std::to_string(response.statusCode);
    }
    pollInFlight_.store(false);
}

std::optional<MonitorStatus> parseMonitorStatus(std::string_view body) {
    core::Result<core::JsonValue> parsed = core::JsonValue::parse(std::string(body));
    if (parsed.hasError() || !parsed.value().isObject()) {
        return std::nullopt;
    }
    // A telemetry reply wraps the status under "status"; the status endpoint
    // returns it at the top level. Accept either.
    const core::JsonValue& root = parsed.value();
    const core::JsonValue& node =
        (root.contains("status") && root["status"].isObject()) ? root["status"] : root;

    MonitorStatus st;
    st.ok = true;
    st.state = node.getString("state", st.state);
    st.confidence = node.getString("confidence", "low");
    st.freshness = node.getString("freshness", "unavailable");
    st.message = node.getString("message", "");
    st.playersOnline = node.getInt("players_online", 0);
    st.previousOnline = node.getInt("previous_online", 0);
    st.playerDropPercent = node.getDouble("player_drop_percent", 0.0);
    st.dropAvailable = node.contains("drop_available") && node["drop_available"].isBool()
                           ? node["drop_available"].asBool()
                           : false;
    st.uniqueSuspensions = node.getInt("unique_suspensions", 0);
    st.uniqueWorldNukes = node.getInt("unique_world_nukes", 0);
    st.onlineClients = node.getInt("online_clients", node.getInt("clients", 0));
    st.reportingBots = node.getInt("bots", -1);
    st.lastBanRate = node.getDouble("last_ban_rate", 0.0);
    st.lastBanAt = node.getInt("last_ban_at", 0);
    st.updatedAt = node.getInt("updated_at", 0);
    st.officialStatus = node.getString("official_status", "unknown");
    st.officialPlayers = node.getInt("official_players", 0);
    st.officialFresh = node.contains("official_fresh") && node["official_fresh"].isBool()
                           ? node["official_fresh"].asBool()
                           : false;
    st.officialCheckedAt = node.getInt("official_checked_at", 0);
    st.officialSource = node.getString("official_source", "");
    return st;
}

void TelemetryCollector::absorbStatusBody(const std::string& body, bool transportOk) {
    const std::optional<MonitorStatus> parsed = parseMonitorStatus(body);
    if (!parsed.has_value()) {
        const std::lock_guard lock(mutex_);
        status_.ok = false;
        if (transportOk) {
            status_.backendError = "malformed status reply";
        }
        return;
    }
    const std::lock_guard lock(mutex_);
    status_ = *parsed;
    status_.ok = true;
    status_.backendError.clear();
}

} // namespace zephyr::bot
