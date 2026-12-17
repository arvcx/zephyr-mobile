#include "ScriptHost.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <thread>
#include <utility>

#include "Bot/Bot.hpp"
#include "Bot/BotEvents.hpp"
#include "Bot/BotState.hpp"
#include "Core/Error.hpp"
#include "Core/Logger.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "Scripting/LuaEvents.hpp"
#include "Scripting/LuaScript.hpp"

namespace zephyr::android {
namespace {
constexpr const char* kSubsystem = "scripting.android";
constexpr uint64_t kTickIntervalMs = 20;
constexpr uint64_t kMaxScriptBytes = 8 * 1024 * 1024;

uint64_t monotonicMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

// The desktop LuaManager maps bus events to the payload a script sees. The
// same shapes live here because the Android client has no LuaManager: it owns
// one LuaScript directly and forwards the bus itself. Keep the two in step.
bool buildPayload(const core::Event& event, scripting::LuaEvent& targetOut,
                  std::map<std::string, std::string>& payload, uint32_t& botIdOut) {
    using scripting::LuaEvent;
    LuaEvent target = LuaEvent::Tick;
    payload["type"] = core::toString(event.type);
    payload["source"] = event.source;

    uint32_t botId = 0;
    switch (event.type) {
    case core::EventType::PacketReceived:
    case core::EventType::PacketSent: {
        const auto* packet = dynamic_cast<const core::PacketEvent*>(&event);
        if (packet == nullptr) return false;
        payload["direction"] = packet->direction;
        payload["net_id"] = std::to_string(packet->netId);
        payload["type_name"] = packet->typeName;
        payload["size"] = std::to_string(packet->size);
        payload["summary"] = packet->summary;
        break;
    }
    case core::EventType::WorldEntered:
    case core::EventType::WorldLeft: {
        const auto* world = dynamic_cast<const bot::BotWorldEvent*>(&event);
        if (world == nullptr) return false;
        target = event.type == core::EventType::WorldEntered ? LuaEvent::WorldEnter : LuaEvent::WorldLeave;
        payload["name"] = world->worldName;
        if (event.type == core::EventType::WorldEntered) {
            payload["width"] = std::to_string(world->width);
            payload["height"] = std::to_string(world->height);
        }
        botId = world->botId;
        break;
    }
    case core::EventType::BotConnected: {
        const auto* connected = dynamic_cast<const bot::BotConnectedEvent*>(&event);
        if (connected == nullptr) return false;
        target = LuaEvent::BotConnect;
        payload["bot"] = connected->botName;
        payload["server"] = connected->server;
        botId = connected->botId;
        break;
    }
    case core::EventType::BotDisconnected: {
        const auto* disconnected = dynamic_cast<const bot::BotDisconnectedEvent*>(&event);
        if (disconnected == nullptr) return false;
        target = LuaEvent::BotDisconnect;
        payload["bot"] = disconnected->botName;
        payload["reason"] = bot::disconnectReasonName(disconnected->reason);
        if (!disconnected->detail.empty()) payload["detail"] = disconnected->detail;
        botId = disconnected->botId;
        break;
    }
    case core::EventType::PlayerJoined:
    case core::EventType::PlayerLeft: {
        const auto* player = dynamic_cast<const bot::BotPlayerEvent*>(&event);
        if (player == nullptr) return false;
        target = event.type == core::EventType::PlayerJoined ? LuaEvent::PlayerJoin : LuaEvent::PlayerLeave;
        payload["name"] = player->playerName;
        payload["netId"] = std::to_string(player->netId);
        if (event.type == core::EventType::PlayerJoined) {
            payload["x"] = std::to_string(player->x);
            payload["y"] = std::to_string(player->y);
        }
        botId = player->botId;
        break;
    }
    case core::EventType::ChatReceived: {
        const auto* chat = dynamic_cast<const bot::BotChatEvent*>(&event);
        if (chat == nullptr) return false;
        target = LuaEvent::Chat;
        payload["name"] = chat->name;
        payload["text"] = chat->message;
        botId = chat->botId;
        break;
    }
    case core::EventType::TileChanged: {
        const auto* tile = dynamic_cast<const bot::BotTileEvent*>(&event);
        if (tile == nullptr) return false;
        target = LuaEvent::TileChange;
        payload["x"] = std::to_string(tile->x);
        payload["y"] = std::to_string(tile->y);
        payload["foreground"] = std::to_string(tile->foreground);
        payload["background"] = std::to_string(tile->background);
        botId = tile->botId;
        break;
    }
    case core::EventType::DialogRequest: {
        const auto* dialog = dynamic_cast<const bot::BotDialogEvent*>(&event);
        if (dialog == nullptr) return false;
        target = LuaEvent::Dialog;
        payload["name"] = dialog->name;
        payload["text"] = dialog->text;
        payload["buttons"] = dialog->buttons;
        botId = dialog->botId;
        break;
    }
    case core::EventType::ConsoleMessage: {
        const auto* console = dynamic_cast<const core::ConsoleEvent*>(&event);
        if (console == nullptr) return false;
        target = LuaEvent::Console;
        payload["severity"] = console->severity;
        payload["message"] = console->message;
        break;
    }
    default:
        return false;
    }

    targetOut = target;
    botIdOut = botId;
    return true;
}
} // namespace

ScriptHost& ScriptHost::instance() {
    static ScriptHost host;
    return host;
}

ScriptHost::ScriptHost() = default;

ScriptHost::~ScriptHost() {
    stop();
}

void ScriptHost::configure(core::EventBus* bus, const game::ItemDatabase* items,
                           std::string scriptsRoot) {
    std::lock_guard lock(mutex_);
    bus_ = bus;
    items_ = items;
    scriptsRoot_ = std::move(scriptsRoot);
}

int ScriptHost::run(std::string name, std::string source, bot::Bot* bot, uint32_t botId) {
    if (name.empty() || source.empty() || source.size() > kMaxScriptBytes) {
        return static_cast<int>(core::ErrorCode::INVALID_ARGUMENT);
    }
    // Refuse a file name that would escape the scripts directory before it is
    // joined to a path: run() does not write, but the editor's Save does, and
    // the same name is the file's identity.
    std::string nameError;
    if (!validName(name, nameError)) return static_cast<int>(core::ErrorCode::INVALID_ARGUMENT);

    // A previous run owns the ticker thread (or is being pumped by a session
    // worker). Join and stop it before its Lua state is replaced.
    stop();

    scripting::ScriptRuntimeConfig config;
    config.instructionBudget = 2000000;
    config.memoryLimitKb = 64 * 1024;
    config.allowOsInfo = true;
    config.allowHttp = false;

    std::shared_ptr<scripting::LuaScript> script;
    scripting::ScriptContext context;
    {
        std::lock_guard lock(mutex_);
        config.allowFileIo = !scriptsRoot_.empty();
        config.scriptRoot = scriptsRoot_;
        script = std::make_shared<scripting::LuaScript>(name, source, config);
        context.bot = bot;
        context.bots = nullptr;
        context.bus = bus_;
        context.tasks = nullptr;
        context.http = nullptr;
        context.items = items_;
        context.scriptName = name;
        context.scriptRoot = scriptsRoot_;
        context.allowFileIo = config.allowFileIo;
        context.allowHttp = config.allowHttp;
        context.botId = botId;

        script_ = script;
        context_ = context;
        bound_ = bot;
        loadPending_ = true;
        scriptName_ = name;
        lastErrorCode_ = 0;
        lastError_.clear();
    }

    // A bound script is loaded and stepped by its session worker, on the same
    // thread as Bot::tick. Loading it here would run its chunk (and any bot
    // call in it) against a bot another thread is ticking.
    if (bot != nullptr) return 0;

    {
        std::lock_guard lock(mutex_);
        loadPending_ = false;
    }
    const auto loaded = script->load(context);
    bool current = false;
    {
        std::lock_guard lock(mutex_);
        current = script_ == script && bound_ == nullptr;
        if (current) {
            lastErrorCode_ = loaded.isOk() ? 0 : static_cast<int>(loaded.error().code());
            lastError_ = loaded.isOk() ? std::string() : loaded.error().toString();
        }
    }
    if (!loaded.isOk()) {
        if (current) {
            LUM_WARN(kSubsystem, "script '%s' could not start: %s", name.c_str(),
                     lastError_.c_str());
        }
        return static_cast<int>(loaded.error().code());
    }
    if (!current) {
        script->stop();
        return 0;
    }
    if (script->state() == scripting::ScriptState::Running) startUnboundTicker();
    return 0;
}

void ScriptHost::startUnboundTicker() {
    ticking_.store(true);
    try {
        ticker_ = std::thread(&ScriptHost::tickUnbound, this);
    } catch (...) {
        ticking_.store(false);
        std::lock_guard lock(mutex_);
        lastErrorCode_ = static_cast<int>(core::ErrorCode::LUA_RUNTIME_ERROR);
        lastError_ = "could not start the script thread";
    }
}

void ScriptHost::tickUnbound() {
    {
        std::lock_guard lock(mutex_);
        ownerThread_ = std::this_thread::get_id();
    }
    while (ticking_.load()) {
        if (bus_ != nullptr) bus_->drain(std::chrono::milliseconds(4));
        auto script = current();
        if (!script) break;
        script->step(monotonicMs());
        if (script->state() != scripting::ScriptState::Running) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(kTickIntervalMs));
    }
    ticking_.store(false);
}

void ScriptHost::pump(bot::Bot* bot, uint64_t nowMs) {
    bool owner = false;
    bool drain = false;
    {
        std::lock_guard lock(mutex_);
        if (script_ && bound_ != nullptr) {
            owner = bound_ == bot;
            drain = owner;
            if (owner) ownerThread_ = std::this_thread::get_id();
        } else if (script_) {
            // An unbound script is drained and stepped by its own thread.
            drain = false;
        } else {
            // No script: keep the deferred queue from growing without bound.
            drain = true;
        }
    }
    if (drain && bus_ != nullptr) bus_->drain(std::chrono::milliseconds(4));
    if (!owner) return;

    std::shared_ptr<scripting::LuaScript> script;
    scripting::ScriptContext context;
    bool load = false;
    {
        std::lock_guard lock(mutex_);
        if (!script_ || bound_ != bot) return;
        script = script_;
        if (loadPending_) {
            context = context_;
            loadPending_ = false;
            load = true;
        }
    }

    if (load) {
        const auto loaded = script->load(context);
        bool current = false;
        {
            std::lock_guard lock(mutex_);
            current = script_ == script && bound_ == bot;
            if (current) {
                lastErrorCode_ = loaded.isOk() ? 0 : static_cast<int>(loaded.error().code());
                lastError_ = loaded.isOk() ? std::string() : loaded.error().toString();
            }
        }
        if (!loaded.isOk()) {
            if (current) {
                LUM_WARN(kSubsystem, "script '%s' could not start: %s", scriptName_.c_str(),
                         lastError_.c_str());
            }
            return;
        }
        if (!current) {
            // Stop landed while the chunk was loading: it must not be stepped
            // on a bot the session is about to drop.
            script->stop();
            return;
        }
    }

    script->step(nowMs);
}

void ScriptHost::stop() {
    ticking_.store(false);
    // The unbound ticker is ours to join. A bound script has no thread here;
    // its session worker only steps while bound_, which is cleared below.
    if (ticker_.joinable()) ticker_.join();
    std::shared_ptr<scripting::LuaScript> script;
    {
        std::lock_guard lock(mutex_);
        script = script_;
        bound_ = nullptr;
        loadPending_ = false;
        ownerThread_ = std::thread::id{};
    }
    if (script) script->stop();
}

void ScriptHost::endSession(bot::Bot* bot) {
    std::shared_ptr<scripting::LuaScript> script;
    bool wasRunning = false;
    {
        std::lock_guard lock(mutex_);
        if (bound_ != bot) return;
        script = script_;
        bound_ = nullptr;
        loadPending_ = false;
        ownerThread_ = std::thread::id{};
    }
    if (!script) return;
    wasRunning = script->state() == scripting::ScriptState::Running;
    script->stop();
    if (wasRunning) {
        std::lock_guard lock(mutex_);
        lastError_ = "stopped: the bot session ended";
    }
}

std::shared_ptr<scripting::LuaScript> ScriptHost::current() const {
    std::lock_guard lock(mutex_);
    return script_;
}

void ScriptHost::forward(const core::Event& event) {
    std::shared_ptr<scripting::LuaScript> script;
    {
        std::lock_guard lock(mutex_);
        script = script_;
        if (!script || ownerThread_ != std::this_thread::get_id()) return;
    }
    if (script->state() != scripting::ScriptState::Running) return;
    auto* events = script->events();
    if (events == nullptr) return;

    scripting::LuaEvent target = scripting::LuaEvent::Tick;
    std::map<std::string, std::string> payload;
    uint32_t botId = 0;
    if (!buildPayload(event, target, payload, botId)) return;
    // The desktop rule: a script bound to one bot does not receive another
    // bot's events. A script bound to none receives every bot's.
    if (botId != 0 && script->botId() != 0 && script->botId() != botId) return;
    if (events->listenerCount(target) == 0 && !events->hasGlobalHandler(target)) return;
    events->emit(target, payload);
}

bool ScriptHost::running() const {
    auto script = current();
    return script && script->state() == scripting::ScriptState::Running;
}

int ScriptHost::state() const {
    auto script = current();
    return script ? static_cast<int>(script->state()) : -1;
}

int ScriptHost::errorCode() const {
    std::lock_guard lock(mutex_);
    return lastErrorCode_.load();
}

std::string ScriptHost::lastError() const {
    std::lock_guard lock(mutex_);
    return lastError_;
}

std::string ScriptHost::scriptName() const {
    std::lock_guard lock(mutex_);
    return scriptName_;
}

std::string ScriptHost::stats() const {
    auto script = current();
    if (!script) return {};
    const auto info = script->info();
    return "runs=" + std::to_string(info.runs) +
           " listeners=" + std::to_string(info.listeners) +
           " events=" + std::to_string(info.eventsDelivered) +
           " errors=" + std::to_string(info.errors);
}

bool ScriptHost::validName(std::string_view name, std::string& error) {
    error.clear();
    if (name.empty()) {
        error = "script name is empty";
        return false;
    }
    if (name.size() > 64) {
        error = "script name is longer than 64 characters";
        return false;
    }
    if (name == "." || name == "..") {
        error = "script name is a path segment, not a name";
        return false;
    }
    if (name.front() == ' ' || name.back() == ' ') {
        error = "script name may not start or end with a space";
        return false;
    }
    if (name.back() == '.') {
        error = "script name may not end with a dot";
        return false;
    }
    for (const char character : name) {
        const auto byte = static_cast<unsigned char>(character);
        if (byte < 0x20 || byte == 0x7F) {
            error = "script name may not contain control characters";
            return false;
        }
        if (character == '/' || character == '\\') {
            error = "script name may not contain a path separator";
            return false;
        }
        if (std::string_view("<>:\"|?*").find(character) != std::string_view::npos) {
            error = "script name may not contain < > : \" | ? or *";
            return false;
        }
    }
    return true;
}

std::string ScriptHost::filePath(const std::string& name) const {
    return (std::filesystem::path(scriptsRoot_) / name).string();
}

std::string ScriptHost::scriptsRoot() const {
    std::lock_guard lock(mutex_);
    return scriptsRoot_;
}

std::vector<ScriptFile> ScriptHost::files() const {
    std::vector<ScriptFile> out;
    std::string root;
    {
        std::lock_guard lock(mutex_);
        root = scriptsRoot_;
    }
    if (root.empty()) return out;
    std::error_code ec;
    std::filesystem::directory_iterator it(root, ec);
    if (ec) return out;
    for (const auto& entry : it) {
        std::error_code entryError;
        if (!entry.is_regular_file(entryError) || entryError) continue;
        const std::string name = entry.path().filename().string();
        if (name.empty() || name.front() == '.') continue;
        std::string unused;
        if (!validName(name, unused)) continue;
        ScriptFile file;
        file.name = name;
        file.size = entry.file_size(entryError);
        if (entryError) file.size = 0;
        const auto modified = entry.last_write_time(entryError);
        file.modifiedMs = entryError ? 0 : static_cast<uint64_t>(modified.time_since_epoch().count());
        out.push_back(std::move(file));
    }
    std::sort(out.begin(), out.end(),
              [](const ScriptFile& lhs, const ScriptFile& rhs) { return lhs.name < rhs.name; });
    return out;
}

bool ScriptHost::readFile(const std::string& name, std::string& out) const {
    std::string error;
    if (!validName(name, error)) return false;
    std::string path;
    {
        std::lock_guard lock(mutex_);
        if (scriptsRoot_.empty()) return false;
        path = filePath(name);
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open()) return false;
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    if (!stream.good() && !stream.eof()) return false;
    out = buffer.str();
    return out.size() <= kMaxScriptBytes;
}

bool ScriptHost::writeFile(const std::string& name, std::string_view source, std::string& error) const {
    if (!validName(name, error)) return false;
    if (source.size() > kMaxScriptBytes) {
        error = "the script exceeds 8 MB";
        return false;
    }
    std::string path;
    {
        std::lock_guard lock(mutex_);
        if (scriptsRoot_.empty()) {
            error = "the scripts folder is unavailable";
            return false;
        }
        path = filePath(name);
    }
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream.is_open()) {
        error = "cannot open the script for writing";
        return false;
    }
    stream.write(source.data(), static_cast<std::streamsize>(source.size()));
    stream.flush();
    if (!stream.good()) {
        error = "the script could not be written";
        return false;
    }
    return true;
}

bool ScriptHost::deleteFile(const std::string& name) const {
    std::string error;
    if (!validName(name, error)) return false;
    std::string path;
    {
        std::lock_guard lock(mutex_);
        if (scriptsRoot_.empty()) return false;
        path = filePath(name);
    }
    std::error_code ec;
    return std::filesystem::remove(path, ec) && !ec;
}
} // namespace zephyr::android
