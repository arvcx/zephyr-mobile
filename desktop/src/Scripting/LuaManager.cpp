#include "Scripting/LuaManager.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "Bot/BotEvents.hpp"
#include "Core/Logger.hpp"
#include "Core/Storage.hpp"
#include "Core/Version.hpp"
#include "Scripting/Bindings/BotAPI.hpp"
#include "Scripting/Bindings/EventAPI.hpp"
#include "Scripting/Bindings/HttpAPI.hpp"
#include "Scripting/Bindings/InventoryAPI.hpp"
#include "Scripting/Bindings/PacketAPI.hpp"
#include "Scripting/Bindings/PlayerAPI.hpp"
#include "Scripting/Bindings/UtilAPI.hpp"
#include "Scripting/Bindings/WorldAPI.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

namespace {

constexpr const char* kSubsystem = "scripting.manager";

std::string readFileOrEmpty(const std::string& path, bool& ok) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open()) {
        ok = false;
        return {};
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    ok = true;
    return buffer.str();
}

} // namespace

LuaManager::LuaManager(core::EventBus* bus, core::Config* config, core::TaskManager* tasks,
                       net::HttpClient* http, bot::BotManager* bots, core::Storage* storage)
    : bus_(bus), config_(config), tasks_(tasks), http_(http), bots_(bots) {
    // Scripts live next to the executable, not in the platform profile. A user
    // who drops Zephyr in a folder expects a scripts/ folder beside it, the way
    // every portable tool works, rather than one buried in AppData. The exe
    // directory is only unavailable in the pathological case (a bare binary name
    // with no path); then the storage root is the fallback.
    const std::string exeDir = core::Storage::executableDirectory();
    if (!exeDir.empty()) {
        scriptsDir_ = (std::filesystem::path(exeDir) / "scripts").string();
    } else {
        scriptsDir_ = storage != nullptr ? storage->scriptsDir()
                                         : core::Storage::defaultRoot() + "/scripts";
    }
    if (config_ != nullptr) {
        applyConfig(*config_);
    }
}

LuaManager::~LuaManager() {
    stopAll();
    if (bus_ != nullptr) {
        for (const auto& subscription : subscriptions_) {
            bus_->unsubscribe(subscription.id);
        }
    }
}

void LuaManager::applyConfig(const core::Config& config) {
    runtimeConfig_.instructionBudget =
        static_cast<uint64_t>(config.getInt("scripts.instruction_budget", 2000000));
    runtimeConfig_.allowFileIo = config.getBool("scripts.allow_file_io", true);
    runtimeConfig_.allowHttp = config.getBool("scripts.allow_http", true);
    const std::string root = config.getString("scripts.script_root", "scripts");
    if (!root.empty() && std::filesystem::path(root).is_relative()) {
        const core::Storage storage(core::Storage::defaultRoot());
        runtimeConfig_.scriptRoot = storage.path(root);
    } else {
        runtimeConfig_.scriptRoot = root;
    }

    std::lock_guard lock(mutex_);
    for (auto& [name, script] : scripts_) {
        script->setRuntimeConfig(runtimeConfig_);
    }
}

ScriptRuntimeConfig LuaManager::runtimeConfig() {
    std::lock_guard lock(mutex_);
    return runtimeConfig_;
}

core::Status LuaManager::validateScriptName(std::string_view name) {
    // PRD E-5. A script name becomes a *file name* — it is joined to scripts/ and
    // used as a path — so it has to be a plain file stem with nothing in it that
    // can steer the path elsewhere or break the filesystem.
    //
    // Every rejection here is a path traversal or a cross-platform write
    // failure, not a style preference.
    if (name.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "script name is empty");
    }
    if (name.size() > 64) {
        return Error(ErrorCode::INVALID_ARGUMENT, "script name is longer than 64 characters");
    }
    if (name == "." || name == "..") {
        return Error(ErrorCode::INVALID_ARGUMENT, "script name is a path segment, not a name");
    }
    if (name.front() == ' ' || name.back() == ' ') {
        return Error(ErrorCode::INVALID_ARGUMENT, "script name may not start or end with a space");
    }
    // Trailing dots and spaces are silently stripped by Windows, which means two
    // different names would resolve to one file. Refused rather than normalised,
    // because a name that changes under you is worse than one that is rejected.
    if (name.back() == '.') {
        return Error(ErrorCode::INVALID_ARGUMENT, "script name may not end with a dot");
    }
    for (const char character : name) {
        const auto byte = static_cast<unsigned char>(character);
        if (byte < 0x20 || byte == 0x7F) {
            return Error(ErrorCode::INVALID_ARGUMENT,
                         "script name may not contain control characters");
        }
        // Path separators, both spellings, on every platform — not just the one
        // this build is on. A scripts/ folder is shared between machines.
        if (character == '/' || character == '\\') {
            return Error(ErrorCode::INVALID_ARGUMENT,
                         "script name may not contain a path separator");
        }
        // Reserved on Windows. Refused everywhere so a scripts/ folder written on
        // one platform is usable on another.
        if (std::string_view("<>:\"|?*").find(character) != std::string_view::npos) {
            return Error(ErrorCode::INVALID_ARGUMENT,
                         "script name may not contain < > : \" | ? or *");
        }
    }
    return Status::ok();
}

Result<LuaScriptPtr> LuaManager::registerScript(std::string name, std::string source,
                                                std::string description,
                                                std::string sourcePath) {
    const Status valid = validateScriptName(name);
    if (!valid.isOk()) {
        return valid.error();
    }
    // E-5's duplicate rule is enforced by the check-and-insert under the lock
    // below, which has to be atomic: two threads creating "farm" at once would
    // both pass a check done outside it.
    ScriptRuntimeConfig config = runtimeConfig();
    auto script = std::make_shared<LuaScript>(name, std::move(source), config);
    if (!description.empty()) {
        script->setDescription(std::move(description));
    }
    if (!sourcePath.empty()) {
        script->setPath(std::move(sourcePath));
    }
    {
        std::lock_guard lock(mutex_);
        if (scripts_.find(name) != scripts_.end()) {
            return Error(ErrorCode::LUA_SCRIPT_EXISTS, "a script with that name is registered")
                .with("name", name);
        }
        scripts_[name] = script;
    }
    LUM_INFO(kSubsystem, "registered script '%s' (%zu bytes)", name.c_str(), script->info().source.size());
    return script;
}

Result<LuaScriptPtr> LuaManager::loadScript(const std::string& fileName) {
    // E-5: validated before it is joined to scripts/. Without this a file name of
    // "../../config/zephyr" reads a file outside the scripts directory, which is
    // the whole point of the requirement.
    const Status valid = validateScriptName(fileName);
    if (!valid.isOk()) {
        return valid.error();
    }
    const std::string path = (std::filesystem::path(scriptsDir_) / fileName).string();
    bool ok = false;
    const std::string source = readFileOrEmpty(path, ok);
    if (!ok) {
        return Error(ErrorCode::LUA_SCRIPT_NOT_FOUND, "cannot open script: " + path).with("path", path);
    }
    Result<LuaScriptPtr> script = registerScript(fileName, source, {}, path);
    if (script.hasError()) {
        return script.error();
    }
    return script;
}

Status LuaManager::reloadScript(const std::string& name) {
    LuaScript* script = find(name);
    if (script == nullptr) {
        return Error(ErrorCode::LUA_SCRIPT_NOT_FOUND, "no such script").with("name", name);
    }
    const std::string path = script->info().path;
    if (!path.empty()) {
        bool ok = false;
        const std::string source = readFileOrEmpty(path, ok);
        if (!ok) return Error(ErrorCode::LUA_SCRIPT_NOT_FOUND, "cannot open script: " + path);
        const Status valid = script->validateSource(source);
        if (!valid.isOk()) return valid;
        script->setSource(source);
    }
    return script->reload(buildContext(*script));
}

core::Status LuaManager::removeScript(const std::string& name) {
    LuaScriptPtr removed;
    {
        std::lock_guard lock(mutex_);
        const auto it = scripts_.find(name);
        if (it == scripts_.end()) {
            return Error(ErrorCode::LUA_SCRIPT_NOT_FOUND, "no such script").with("name", name);
        }
        removed = it->second;
        scripts_.erase(it);
    }
    removed->stop();
    return Status::ok();
}

core::Status LuaManager::duplicateScript(const std::string& name, const std::string& newName) {
    LuaScript* script = find(name);
    if (script == nullptr) {
        return Error(ErrorCode::LUA_SCRIPT_NOT_FOUND, "no such script").with("name", name);
    }
    // E-5: the *new* name is validated here as well, because registerScript is
    // also reached from the UI and from scripts, and a duplicate is the one
    // place a bad name would otherwise turn into a second file on disk.
    const Status valid = validateScriptName(newName);
    if (!valid.isOk()) {
        return valid.error();
    }
    Result<LuaScriptPtr> copy = registerScript(newName, script->info().source,
                                               script->info().description);
    if (copy.hasError()) {
        return copy.error();
    }
    return Status::ok();
}

Status LuaManager::saveScript(const std::string& name, const std::string& source) {
    LuaScript* script = find(name);
    if (script == nullptr) {
        return Error(ErrorCode::LUA_SCRIPT_NOT_FOUND, "no such script").with("name", name);
    }
    // E-5, and the reason it matters most here: this is the one function that
    // *writes*. A name of "../../config/zephyr" would otherwise create a file
    // outside scripts/, which is both a traversal and a way to overwrite the
    // app's own configuration.
    const Status valid = validateScriptName(name);
    if (!valid.isOk()) {
        return valid.error();
    }
    const core::Storage storage(core::Storage::defaultRoot());
    static_cast<void>(storage.ensureLayout());
    const std::string path = script->info().path.empty()
                                 ? (std::filesystem::path(scriptsDir_) / name).string()
                                 : script->info().path;
    Status status = storage.writeFileAtomic(path, source);
    if (status.isOk()) {
        script->setSource(source);
    }
    return status;
}

ScriptContext LuaManager::buildContext(LuaScript& script) {
    ScriptContext context;
    context.bus = bus_;
    context.tasks = tasks_;
    context.http = http_;
    context.bots = bots_;
    context.items = items_;
    context.scriptName = script.name();
    context.scriptRoot = runtimeConfig().scriptRoot;
    context.allowFileIo = runtimeConfig().allowFileIo;
    context.allowHttp = runtimeConfig().allowHttp;
    context.botId = script.botId();
    if (bots_ != nullptr && script.botId() != 0) {
        context.bot = bots_->find(script.botId());
    }
    return context;
}

Status LuaManager::run(const std::string& name, uint32_t botId,
                       std::optional<std::string_view> source) {
    LuaScript* script = find(name);
    if (script == nullptr) {
        return Error(ErrorCode::LUA_SCRIPT_NOT_FOUND, "no such script").with("name", name);
    }
    if (bots_ != nullptr && botId != 0 && bots_->find(botId) == nullptr) {
        return Error(ErrorCode::BOT_NOT_FOUND, "no bot with that id").with("id", std::to_string(botId));
    }
    if (botId != 0) {
        script->setBotId(botId);
    }

    ScriptContext context = buildContext(*script);
    Status status = script->load(context, source);
    if (!status.isOk()) {
        return status;
    }
    if (bus_ != nullptr) {
        bus_->publish(std::make_shared<core::ScriptEvent>(core::EventType::ScriptStarted, name));
    }
    return Status::ok();
}

Status LuaManager::stop(const std::string& name) {
    LuaScript* script = find(name);
    if (script == nullptr) {
        return Error(ErrorCode::LUA_SCRIPT_NOT_FOUND, "no such script").with("name", name);
    }
    if (script->state() != ScriptState::Running) {
        // Reported instead of silently succeeding: the console and the UI both
        // need to tell the user the script was not running.
        return Error(ErrorCode::LUA_SCRIPT_NOT_RUNNING, "script is not running").with("name", name);
    }
    script->stop();
    if (bus_ != nullptr) {
        bus_->publish(std::make_shared<core::ScriptEvent>(core::EventType::ScriptStopped, name));
    }
    return Status::ok();
}

Status LuaManager::stopAll() {
    for (LuaScript* script : all()) {
        script->stop();
    }
    return Status::ok();
}

Status LuaManager::interrupt(const std::string& name, std::string reason) {
    LuaScript* script = find(name);
    if (script == nullptr) {
        return Error(ErrorCode::LUA_SCRIPT_NOT_FOUND, "no such script").with("name", name);
    }
    script->interrupt(std::move(reason));
    return Status::ok();
}

Status LuaManager::bindBot(const std::string& name, uint32_t botId) {
    LuaScript* script = find(name);
    if (script == nullptr) {
        return Error(ErrorCode::LUA_SCRIPT_NOT_FOUND, "no such script").with("name", name);
    }
    if (bots_ != nullptr && botId != 0 && bots_->find(botId) == nullptr) {
        return Error(ErrorCode::BOT_NOT_FOUND, "no bot with that id").with("id", std::to_string(botId));
    }
    script->setBotId(botId);
    ScriptContext* context = script->context();
    if (context != nullptr) {
        context->botId = botId;
        context->bot = bots_ != nullptr ? bots_->find(botId) : nullptr;
    }
    return Status::ok();
}

LuaScript* LuaManager::find(const std::string& name) {
    std::lock_guard lock(mutex_);
    const auto it = scripts_.find(name);
    return it == scripts_.end() ? nullptr : it->second.get();
}

std::vector<LuaScript*> LuaManager::all() {
    std::lock_guard lock(mutex_);
    std::vector<LuaScript*> out;
    out.reserve(scripts_.size());
    for (auto& [name, script] : scripts_) {
        static_cast<void>(name);
        out.push_back(script.get());
    }
    return out;
}

std::vector<ScriptInfo> LuaManager::infos() const {
    std::lock_guard lock(mutex_);
    std::vector<ScriptInfo> out;
    out.reserve(scripts_.size());
    for (const auto& [name, script] : scripts_) {
        static_cast<void>(name);
        out.push_back(script->info());
    }
    return out;
}

size_t LuaManager::count() const {
    std::lock_guard lock(mutex_);
    return scripts_.size();
}

size_t LuaManager::runningCount() {
    size_t count = 0;
    for (LuaScript* script : all()) {
        if (script->state() == ScriptState::Running) {
            ++count;
        }
    }
    return count;
}

core::JsonValue LuaManager::toJson() const {
    core::JsonArray entries;
    for (const ScriptInfo& info : infos()) {
        core::JsonValue entry = core::JsonValue::object();
        entry.set("name", info.name);
        entry.set("path", info.path);
        entry.set("state", std::string(toString(info.state)));
        entry.set("listeners", static_cast<int64_t>(info.listeners));
        entry.set("runs", static_cast<int64_t>(info.runs));
        entry.set("errors", static_cast<int64_t>(info.errors));
        entry.set("last_error", info.lastError);
        entries.push_back(std::move(entry));
    }
    core::JsonValue root = core::JsonValue::object();
    root.set("scripts", core::JsonValue::array(std::move(entries)));
    return root;
}

Status LuaManager::scanScriptsDirectory() {
    const core::Storage storage(core::Storage::defaultRoot());
    static_cast<void>(storage.ensureLayout());
    // Create the scripts folder itself, which may be beside the exe rather than
    // under the storage root. Without this the folder does not exist until the
    // first save, and a user looking for where to drop a script sees nothing.
    static_cast<void>(storage.ensureDirectory(scriptsDir_));
    const std::vector<std::string> entries = storage.listDirectory(scriptsDir_);
    size_t loaded = 0;
    for (const std::string& entry : entries) {
        if (entry.size() < 4 || entry.substr(entry.size() - 4) != ".lua") {
            continue;
        }
        Result<LuaScriptPtr> script = loadScript(entry);
        if (!script.hasError()) {
            ++loaded;
        } else if (script.error().code() != ErrorCode::LUA_SCRIPT_EXISTS) {
            LUM_WARN(kSubsystem, "cannot load '%s': %s", entry.c_str(),
                     script.error().toString().c_str());
        }
    }
    LUM_INFO(kSubsystem, "scanned %s: %zu script(s) available", scriptsDir_.c_str(), loaded);
    return Status::ok();
}

void LuaManager::attachToBus() {
    if (bus_ == nullptr) {
        return;
    }
    // subscribeDeferred, not subscribe. An immediate subscription runs the
    // handler inside publish(), i.e. on whatever thread published -- which for
    // every one of these is a bot's tick thread. forwardEvent() then takes this
    // manager's mutex_ (via all()) and runs Lua, while the frame thread takes the
    // same mutex_ in infos()/find(); worse, a script that touches a bot from one
    // of these handlers acquires a BotManager/Bot lock in the opposite order to
    // the bot thread that is publishing, which is the deadlock that froze the
    // Executor page. Deferred handlers run on the frame thread from
    // Application::tick's events.drain(), so Lua never executes on a worker and
    // the lock order is the same everywhere.
    subscriptions_.push_back(bus_->subscribeDeferred(core::EventType::PacketReceived,
                                                     [this](const core::Event& event) { forwardEvent(event); }));
    subscriptions_.push_back(bus_->subscribeDeferred(core::EventType::WorldEntered,
                                                     [this](const core::Event& event) { forwardEvent(event); }));
    subscriptions_.push_back(bus_->subscribeDeferred(core::EventType::WorldLeft,
                                                     [this](const core::Event& event) { forwardEvent(event); }));
    subscriptions_.push_back(bus_->subscribeDeferred(core::EventType::BotConnected,
                                                     [this](const core::Event& event) { forwardEvent(event); }));
    subscriptions_.push_back(bus_->subscribeDeferred(core::EventType::BotDisconnected,
                                                     [this](const core::Event& event) { forwardEvent(event); }));
    subscriptions_.push_back(bus_->subscribeDeferred(core::EventType::PlayerJoined,
                                                     [this](const core::Event& event) { forwardEvent(event); }));
    subscriptions_.push_back(bus_->subscribeDeferred(core::EventType::PlayerLeft,
                                                     [this](const core::Event& event) { forwardEvent(event); }));
    subscriptions_.push_back(bus_->subscribeDeferred(core::EventType::ChatReceived,
                                                     [this](const core::Event& event) { forwardEvent(event); }));
    subscriptions_.push_back(bus_->subscribeDeferred(core::EventType::TileChanged,
                                                     [this](const core::Event& event) { forwardEvent(event); }));
    subscriptions_.push_back(bus_->subscribeDeferred(core::EventType::ConsoleMessage,
                                                     [this](const core::Event& event) { forwardEvent(event); }));
}

void LuaManager::emitToScript(LuaScript& script, LuaEvent event,
                              const std::map<std::string, std::string>& payload) {
    if (script.state() != ScriptState::Running) {
        return;
    }
    LuaEventDispatcher* dispatcher = script.events();
    if (dispatcher == nullptr) {
        return;
    }
    // A script that never calls listen() can still receive an event through the
    // global handler it defines, so `listen` counts alone would drop the event
    // for exactly the scripts the PRD's names are aimed at.
    if (dispatcher->listenerCount(event) == 0 && !dispatcher->hasGlobalHandler(event)) {
        return;
    }
    dispatcher->emit(event, payload);
}

bool LuaManager::buildPayload(const core::Event& event, LuaEvent& targetOut,
                              std::map<std::string, std::string>& payload, uint32_t& botIdOut) {
    LuaEvent target = LuaEvent::Tick;
    payload["type"] = toString(event.type);
    payload["source"] = event.source;

    uint32_t botId = 0;

    switch (event.type) {
    case core::EventType::PacketReceived:
    case core::EventType::PacketSent: {
        // A `static_cast` is only safe because PacketEvent is the single
        // publisher of these two tags. Every bot event below is a
        // `dynamic_cast` instead; see the note there.
        const auto* packet = dynamic_cast<const core::PacketEvent*>(&event);
        if (packet == nullptr) {
            return false;
        }
        payload["direction"] = packet->direction;
        payload["net_id"] = std::to_string(packet->netId);
        payload["type_name"] = packet->typeName;
        payload["size"] = std::to_string(packet->size);
        payload["summary"] = packet->summary;
        break;
    }
    // The bot event payloads are the typed ones from Bot/BotEvents.hpp, which
    // do NOT share a layout with the same-tagged structs in Core/EventBus.hpp.
    // `BotDisconnectedEvent` puts a `DisconnectReason` enum between botName and
    // detail, so reading `detail` through a `core::BotEvent` view lands on the
    // high bytes of that enum plus the start of a std::string: a garbage
    // std::string with a null data pointer and a non-zero length, which
    // segfaults in the copy. Every one of these is a dynamic_cast so a tag that
    // arrives with an unexpected payload is skipped instead of reinterpreted.
    case core::EventType::WorldEntered:
    case core::EventType::WorldLeft: {
        const auto* world = dynamic_cast<const bot::BotWorldEvent*>(&event);
        if (world == nullptr) {
            return false;
        }
        target = event.type == core::EventType::WorldEntered ? LuaEvent::WorldEnter : LuaEvent::WorldLeave;
        // Field names follow GTBot-JS's registry, so `world.name` works in a
        // script copied from there: world={name,width,height}.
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
        if (connected == nullptr) {
            return false;
        }
        target = LuaEvent::BotConnect;
        payload["bot"] = connected->botName;
        payload["server"] = connected->server;
        botId = connected->botId;
        break;
    }
    case core::EventType::BotDisconnected: {
        const auto* disconnected = dynamic_cast<const bot::BotDisconnectedEvent*>(&event);
        if (disconnected == nullptr) {
            return false;
        }
        target = LuaEvent::BotDisconnect;
        payload["bot"] = disconnected->botName;
        payload["reason"] = bot::disconnectReasonName(disconnected->reason);
        if (!disconnected->detail.empty()) {
            payload["detail"] = disconnected->detail;
        }
        botId = disconnected->botId;
        break;
    }
    case core::EventType::PlayerJoined:
    case core::EventType::PlayerLeft: {
        const auto* player = dynamic_cast<const bot::BotPlayerEvent*>(&event);
        if (player == nullptr) {
            return false;
        }
        target = event.type == core::EventType::PlayerJoined ? LuaEvent::PlayerJoin
                                                             : LuaEvent::PlayerLeave;
        payload["name"] = player->playerName;
        // `netId`, not `net_id`: GTBot-JS documents player={name,netId,x,y},
        // and a script reading `player.netId` must not find nil.
        payload["netId"] = std::to_string(player->netId);
        if (event.type == core::EventType::PlayerJoined) {
            // Tile coordinates, which is what a reference handler prints.
            payload["x"] = std::to_string(player->x);
            payload["y"] = std::to_string(player->y);
        }
        botId = player->botId;
        break;
    }
    case core::EventType::ChatReceived: {
        const auto* chat = dynamic_cast<const bot::BotChatEvent*>(&event);
        if (chat == nullptr) {
            return false;
        }
        target = LuaEvent::Chat;
        payload["name"] = chat->name;
        payload["text"] = chat->message;
        botId = chat->botId;
        break;
    }
    case core::EventType::TileChanged: {
        const auto* tile = dynamic_cast<const bot::BotTileEvent*>(&event);
        if (tile == nullptr) {
            return false;
        }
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
        if (dialog == nullptr) {
            return false;
        }
        target = LuaEvent::Dialog;
        payload["name"] = dialog->name;
        payload["text"] = dialog->text;
        // Flat on purpose: the payload map every listener receives is string to
        // string, so the buttons ride as `1:acceptlock, 2:cancel`.
        payload["buttons"] = dialog->buttons;
        botId = dialog->botId;
        break;
    }
    case core::EventType::ConsoleMessage: {
        const auto* console = dynamic_cast<const core::ConsoleEvent*>(&event);
        if (console == nullptr) {
            return false;
        }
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

void LuaManager::forwardEvent(const core::Event& event) {
    LuaEvent target = LuaEvent::Tick;
    std::map<std::string, std::string> payload;
    uint32_t botId = 0;
    if (!buildPayload(event, target, payload, botId)) {
        return;
    }

    for (LuaScript* script : all()) {
        if (botId != 0 && script->botId() != 0 && script->botId() != botId) {
            continue;
        }
        emitToScript(*script, target, payload);
    }
}

namespace {

/// Seconds since the epoch of a file's last write, or zero when it cannot be
/// read. Second resolution is deliberate: a filesystem with 1-second mtime
/// granularity would otherwise reload the script several times for one save.
uint64_t fileMtimeSeconds(const std::string& path) {
    if (path.empty()) {
        return 0;
    }
    std::error_code error;
    const auto written = std::filesystem::last_write_time(path, error);
    if (error) {
        return 0;
    }
    const auto since = std::chrono::duration_cast<std::chrono::seconds>(written.time_since_epoch());
    return static_cast<uint64_t>(since.count());
}

} // namespace

void LuaManager::checkHotReload() {
    if (!hotReload_) {
        return;
    }
    for (LuaScript* script : all()) {
        // Only a running script is reloaded. An idle one has nothing to reload
        // into, and reloading it would silently discard the user's unsaved
        // buffer with nothing on screen to explain it.
        if (script->state() != ScriptState::Running) {
            continue;
        }
        // A script that neither holds a suspended chunk nor has a listener has
        // nothing left to do, even though its state still says Running: `return`
        // out of the main chunk completes the chunk, and LuaScript::run cannot
        // tell that from a yield. Reloading it would restart it for no reason.
        const LuaRuntime* runtime = script->runtime();
        const bool alive = (runtime != nullptr && runtime->suspended()) ||
                           (script->events() != nullptr && script->events()->totalListeners() > 0);
        if (!alive) {
            continue;
        }
        const std::string path = script->info().path;
        const uint64_t mtime = fileMtimeSeconds(path);
        if (mtime == 0) {
            continue;
        }
        const auto it = scriptMtimes_.find(path);
        if (it != scriptMtimes_.end() && it->second == mtime) {
            continue;
        }
        const bool first = it == scriptMtimes_.end();
        scriptMtimes_[path] = mtime;
        if (first) {
            // Remember where the file was when the script started, so the first
            // tick after enabling this does not count as an edit.
            continue;
        }

        const Status reloaded = reloadScript(script->info().name);
        if (reloaded.isOk()) {
            hotReloads_.fetch_add(1);
            LUM_INFO(kSubsystem, "script '%s' reloaded from disk", script->info().name.c_str());
        } else {
            LUM_ERROR(kSubsystem, "script '%s' failed to reload: %s", script->info().name.c_str(),
                      reloaded.error().toString().c_str());
        }
    }
}

void LuaManager::tick(uint64_t now) {
    ticks_.fetch_add(1);
    checkHotReload();
    // sleep() deadlines live on the scripting layer's own monotonic clock, so
    // they are compared against the same source rather than the frame's `now`.
    const uint64_t clock = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    const auto scripts = all();
    if (scripts.empty()) return;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4);
    nextScript_ %= scripts.size();
    for (size_t visited = 0; visited < scripts.size(); ++visited) {
        if (visited != 0 && std::chrono::steady_clock::now() >= deadline) break;
        LuaScript* script = scripts[nextScript_];
        nextScript_ = (nextScript_ + 1) % scripts.size();
        if (script->state() != ScriptState::Running) {
            continue;
        }
        script->step(clock);
        if (script->state() != ScriptState::Running) {
            continue;   // resuming it ended the script
        }
        LuaEventDispatcher* dispatcher = script->events();
        if (dispatcher == nullptr) {
            continue;
        }
        if (dispatcher->listenerCount(LuaEvent::Tick) == 0) {
            continue;
        }
        std::map<std::string, std::string> payload;
        payload["now"] = std::to_string(now);
        payload["type"] = "tick";
        dispatcher->emit(LuaEvent::Tick, payload);
    }
}

} // namespace zephyr::scripting
