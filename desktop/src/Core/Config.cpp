#include "Core/Config.hpp"

#include "Core/Logger.hpp"
#include "Core/Storage.hpp"
#include "Core/Version.hpp"

namespace zephyr::core {

namespace {

constexpr const char* kSubsystem = "core.config";

JsonValue makeGeneral() {
    JsonValue general = JsonValue::object();
    return general;
}

JsonValue makeAppearance() {
    JsonValue appearance = JsonValue::object();
    appearance.set("ui_scale", 1.0);
    appearance.set("font_scale", 1.0);
    // The theme's own metrics are the baseline; these are multipliers on top of
    // them, so 1.0 means "exactly as designed" rather than "ImGui defaults".
    appearance.set("rounding", 4.0);
    // Compact on by default. A table-driven tool shows far more per screen
    // this way, and the theme's own metrics already guarantee legibility.
    appearance.set("compact_rows", true);
    // Animations on by default. The setting is honoured by the panels and by
    // the theme's tween clock, so the file carries it rather than leaving it
    // to a default nobody can see.
    appearance.set("animate", true);
    // Which of the six presets the app opens in. Dark is the default.
    //
    // There is deliberately no accent colour here any more. The presets own
    // the accent (REWORKUI.md 4: the user picks a theme and cannot edit its
    // colours), and a key that overrode the accent would have overridden it
    // for every preset -- the schema's own default would have won over all
    // six, and the themes would have differed only in their background.
    appearance.set("theme_preset", 0);
    // Colour-only world tiles, no seeds/drops. Read every frame, saved on toggle.
    appearance.set("performance_mode", false);
    appearance.set("hide_jammer_bot_names", false);
    return appearance;
}

/// Points the renderer at the game's own files.
///
/// `game_asset_root` is empty by default, which means "detect it". The client
/// puts `cache/items.dat` and `cache/game/*.rttex` in its install directory.
/// `items.dat` is still never bundled or downloaded -- the running client's own
/// copy is the only honest source for it. The common tile atlases are compiled
/// into the executable (see vs/ZephyrAtlases.rc), so a machine with no install
/// and no network still draws real sprites; nothing is fetched at run time.
JsonValue makeAssets() {
    JsonValue assets = JsonValue::object();
    assets.set("game_asset_root", "");
    assets.set("auto_detect", true);
    assets.set("atlas_load_budget", 2);
    // Must match UIManager's fallback (512). A small cap evicts and re-uploads
    // atlases mid-frame, which is what made the world canvas blink: the cache is
    // keyed per composite sprite, not per file, so a single tile can hold several
    // entries and 24 thrashed on any real world.
    assets.set("atlas_cache_size", 512);
    return assets;
}

JsonValue makeNetwork() {
    JsonValue network = JsonValue::object();
    // No host or port: the address comes from the server_data handshake, and a
    // value offered here would be a guess that quietly sends a bot to the wrong
    // machine.
    network.set("connect_timeout_ms", 10000);
    return network;
}

JsonValue makeProxy() {
    JsonValue proxy = JsonValue::object();
    // The escape hatch for a sign-in the proxies cannot serve: the Google flow
    // fetches its entry URL directly when this is on.
    proxy.set("force_direct", false);
    return proxy;
}

/// The view preferences of the panels. They are not behaviour, so they live
/// apart from it: what a panel shows is the panel's own business, and a value
/// here never changes what the app does.
JsonValue makeUi() {
    JsonValue ui = JsonValue::object();
    ui.set("frame_limit", 30);
    ui.set("fleet_online_only", false);
    ui.set("players_local_only", false);
    ui.set("growscan_auto", true);
    ui.set("growscan_only_gems", false);
    ui.set("proxy_show_passwords", false);
    return ui;
}

JsonValue makeBots() {
    JsonValue bots = JsonValue::object();
    bots.set("tick_rate_ms", 50);
    bots.set("max_bots", 16);
    // Saved bots are restored on launch and left stopped. Every launch is a
    // login, and the dashboard counts logins per account rather than per
    // intention — this is what got the test account soft-limited. Set it to true
    // for the old "connect everything as soon as the app opens" behaviour.
    bots.set("auto_start", false);
    // No `ignore_hosts_for_direct` key: direct connections always ignore
    // hosts-file overrides (hardcoded ON, 2026-12-12), so there is no setting
    // left to read. An old config.json may still carry the key; it is ignored.
    // The ceiling for the backoff between two automatic login attempts.
    bots.set("reconnect_max_delay_ms", 60000);
    // Whether a new bot remembers its password. Per bot after that: the value
    // lives in the bot's own profile, and a global switch over it would
    // silently undo what the user chose for one bot.
    bots.set("remember_credentials", true);
    // The pathfinder's safety valve for a huge world.
    bots.set("pathfinding_max_nodes", 20000);
    return bots;
}

JsonValue makeScripts() {
    JsonValue scripts = JsonValue::object();
    scripts.set("instruction_budget", 2000000);
    scripts.set("allow_file_io", true);
    scripts.set("allow_http", true);
    scripts.set("script_root", "scripts");
    return scripts;
}

JsonValue makeLogging() {
    JsonValue logging = JsonValue::object();
    logging.set("level", "info");
    logging.set("file_logging", true);
    logging.set("file_name", "zephyr.log");
    logging.set("max_file_bytes", 4194304);
    logging.set("max_files", 5);
    logging.set("console_sink", true);
    // The Console page's ring buffer. 4096 was small enough that a long session
    // lost the log leading up to a disconnect; 5000 is the default and the page
    // floors it at 100 so a hand-edited config cannot turn the ring off.
    logging.set("ui_capacity", 5000);
    logging.set("ui_autoscroll", true);
    return logging;
}

JsonValue makeDiscord() {
    // Presence is always on and its identity is compiled in
    // (Core/DiscordConstants.hpp), so nothing here can turn it off or point it
    // at another application. Only the party display is user-tunable.
    JsonValue discord = JsonValue::object();
    discord.set("show_party", true);
    return discord;
}

JsonValue makeStorage() {
    JsonValue storage = JsonValue::object();
    return storage;
}

JsonValue makeAdvanced() {
    JsonValue advanced = JsonValue::object();
    return advanced;
}

JsonValue makeUpdates() {
    JsonValue updates = JsonValue::object();
    // Empty manifest disables the checker; the app never contacts a server on
    // its own unless the user fills this in or turns the startup check on.
    updates.set("manifest_url", "");
    updates.set("check_on_startup", false);
    updates.set("minimum_interval_hours", 6);
    return updates;
}

JsonValue makeLicense() {
    JsonValue license = JsonValue::object();
    // The licence server is not a setting. It is compiled in (obfuscated, so it
    // does not appear in `strings`) and a build that has to point somewhere
    // else keeps the override in the secret store. The licence itself is a
    // signed envelope in SecureStorage, never a config key, so there is no
    // plaintext license field here to leak into a file the user can edit.
    return license;
}

/// The Banwave Monitor preferences (BW PRD 3.6). Thresholds are fractions, not
/// percentages: 0.60 is a 0.60% player drop, never 60%. The UI shows them with
/// two decimals; keeping the stored form a plain fraction is what stops a
/// 0.60 -> 60.0 slip between the widget and the file.
JsonValue makeMonitor() {
    JsonValue monitor = JsonValue::object();
    // Off until the user opts in: telemetry leaves the machine, and an
    // opt-out-by-default collector is the only honest default.
    monitor.set("enabled", false);
    monitor.set("auto_disconnect", false);
    monitor.set("auto_reconnect", false);
    // min is the point a tripped fleet may reconnect; max is the protective
    // disconnect trigger. min < max, both percentages in 0.00-100.00.
    monitor.set("min_threshold", 0.00);
    monitor.set("max_threshold", 0.60);
    monitor.set("recovery_cooldown", 60);
    // Anonymous per-install id. Empty here; the app fills it on first send.
    monitor.set("client_id", "");
    return monitor;
}

} // namespace

const char* toString(ConfigCategory category) noexcept {
    switch (category) {
    case ConfigCategory::General: return "general";
    case ConfigCategory::Appearance: return "appearance";
    case ConfigCategory::Network: return "network";
    case ConfigCategory::Proxy: return "proxy";
    case ConfigCategory::Bots: return "bots";
    case ConfigCategory::Scripts: return "scripts";
    case ConfigCategory::Logging: return "logging";
    case ConfigCategory::Storage: return "storage";
    case ConfigCategory::Advanced: return "advanced";
    case ConfigCategory::License: return "license";
    case ConfigCategory::Updates: return "updates";
    case ConfigCategory::Assets: return "assets";
    case ConfigCategory::Count: break;
    }
    return "general";
}

const char* Config::sectionName(ConfigCategory category) noexcept {
    return toString(category);
}

Config::Config() {
    applyDefaultsLocked();
    defaults_ = root_;
}

void Config::applyDefaultsLocked() {
    root_ = JsonValue::object();
    root_.set("version", ZEPHYR_VERSION_STRING);
    root_.set("general", makeGeneral());
    root_.set("appearance", makeAppearance());
    root_.set("network", makeNetwork());
    root_.set("proxy", makeProxy());
    root_.set("ui", makeUi());
    root_.set("bots", makeBots());
    root_.set("scripts", makeScripts());
    root_.set("logging", makeLogging());
    root_.set("storage", makeStorage());
    root_.set("discord", makeDiscord());
    root_.set("advanced", makeAdvanced());
    root_.set("license", makeLicense());
    root_.set("updates", makeUpdates());
    JsonValue client=JsonValue::object(); client.set("auto_update",true); client.set("profile_cache","");
    root_.set("client",std::move(client));
    root_.set("assets", makeAssets());
    root_.set("monitor", makeMonitor());

    // Unknown sections from future versions are preserved rather than dropped.
    for (size_t i = 0; i < static_cast<size_t>(ConfigCategory::Count); ++i) {
        const auto category = static_cast<ConfigCategory>(i);
        if (!root_.contains(sectionName(category))) {
            root_.set(sectionName(category), JsonValue::object());
        }
    }
}

void Config::resetToDefaults() {
    {
        std::lock_guard lock(mutex_);
        applyDefaultsLocked();
        dirty_ = true;
    }
    notify("reset", JsonValue(true));
}

Status Config::loadFromString(std::string_view json) {
    Result<JsonValue> parsed = JsonValue::parse(json);
    if (parsed.hasError()) {
        return parsed.error();
    }
    if (!parsed.value().isObject()) {
        return Error(ErrorCode::CONFIG_LOAD_FAILED, "configuration root must be a JSON object");
    }

    {
        std::lock_guard lock(mutex_);
        JsonValue defaults = root_;
        // Merge file over defaults so partial files stay valid: a file that
        // names one setting keeps every other setting at its default, and a
        // section a newer or older build wrote stays intact.
        for (const auto& [key, value] : parsed.value().asObject()) {
            if (value.isObject() && defaults[key].isObject()) {
                JsonValue merged = defaults[key];
                for (const auto& [memberKey, memberValue] : value.asObject()) {
                    merged.set(memberKey, memberValue);
                }
                defaults.set(key, std::move(merged));
            } else {
                defaults.set(key, value);
            }
        }
        root_ = std::move(defaults);
        for (const auto& [key, value] : overrides_) {
            setLocked(key, value);
        }
    }
    return Status::ok();
}

void Config::setLocked(std::string_view key, const JsonValue& value) {
    // Dotted keys address nested sections, e.g. "network.socks5_host".
    const size_t dot = key.find('.');
    if (dot == std::string_view::npos) {
        root_.set(std::string(key), value);
        return;
    }
    const std::string section(key.substr(0, dot));
    if (!root_[section].isObject()) {
        root_.set(section, JsonValue::object());
    }
    root_[section].set(std::string(key.substr(dot + 1)), value);
}

Status Config::load(const std::string& path) {
    std::string text;
    Storage storage(Storage::defaultRoot());
    if (!storage.exists(path)) {
        LUM_INFO(kSubsystem, "configuration file not found, using defaults: %s", path.c_str());
        return Status::ok();
    }
    Status read = storage.readFile(path, text);
    if (!read.isOk()) {
        return read.error();
    }
    Status status = loadFromString(text);
    if (!status.isOk()) {
        LUM_ERROR(kSubsystem, "failed to load configuration: %s", status.error().toString().c_str());
    }
    return status;
}

Status Config::save(const std::string& path) const {
    Storage storage(Storage::defaultRoot());
    Status status = storage.writeFileAtomic(path, serialize());
    if (!status.isOk()) {
        return status;
    }
    std::lock_guard lock(mutex_);
    dirty_ = false;
    return Status::ok();
}

std::string Config::serialize() const {
    std::lock_guard lock(mutex_);
    // The file beside the executable holds the settings and nothing else. The
    // values that are not settings -- the app version, the presence identity,
    // the protocol constants, the licence server -- are compiled into the
    // binary or kept in the secret store, so a user who edits this file cannot
    // talk the app into a different build or a different licence server.
    //
    // Every setting is written, not only the ones that differ: the file is
    // meant to be read and edited by hand, and a setting that is not in it
    // cannot be found.
    JsonValue out = JsonValue::object();
    for (const auto& [name, section] : defaults_.asObject()) {
        if (!section.isObject()) {
            continue;                      // the root's "version"
        }
        if (name == "license") {
            continue;                      // the licence server is not a setting
        }
        out.set(name, root_[name]);
    }
    // A section this build does not know about belongs to a build that does:
    // it is written back unchanged rather than silently erased, so a downgrade
    // and an upgrade again do not lose the newer build's settings.
    for (const auto& [name, section] : root_.asObject()) {
        if (!section.isObject() || name == "license" || defaults_.contains(name)) {
            continue;
        }
        out.set(name, section);
    }
    return
        "// Zephyr settings.\n"
        "//\n"
        "// Every value in this file is a setting. The file is read when the app\n"
        "// starts and written back when something changes, so a value you edit\n"
        "// here survives the next run.\n"
        "//\n"
        "// The app version, the licence server and the other internal values are\n"
        "// not in this file: they are compiled into the program.\n" +
        out.dump(2) + "\n";
}

std::string freshInstallConfigText() {
    // Written beside the executable on a machine that has never run Zephyr
    // before (AppContext::configPath). The same content the app writes back:
    // every setting with its default value, and nothing that is not a setting.
    Config defaults;
    return defaults.serialize();
}
Status Config::applyOverrides(const std::vector<std::pair<std::string, std::string>>& overrides) {
    {
        std::lock_guard lock(mutex_);
        overrides_.assign(overrides.begin(), overrides.end());
        for (const auto& [key, value] : overrides_) {
            // Command line values are strings; infer the intended type from the
            // currently stored default so `--network.login_port 1702` works.
            JsonValue typed(value);
            const JsonValue& existing = getValueLocked(key);
            if (existing.isBool()) {
                typed = JsonValue(value == "1" || value == "true" || value == "yes" || value == "on");
            } else if (existing.isNumber()) {
                try {
                    if (existing.asDouble() != static_cast<double>(static_cast<int64_t>(existing.asDouble()))) {
                        typed = JsonValue(std::stod(value));
                    } else {
                        typed = JsonValue(static_cast<int64_t>(std::stoll(value)));
                    }
                } catch (const std::exception&) {
                    typed = JsonValue(value);
                }
            }
            setLocked(key, typed);
        }
    }
    return Status::ok();
}

const JsonValue& Config::getValueLocked(std::string_view key) const {
    const size_t dot = key.find('.');
    if (dot == std::string_view::npos) {
        return root_[key];
    }
    return root_[key.substr(0, dot)][key.substr(dot + 1)];
}

JsonValue Config::getValue(std::string_view key) const {
    std::lock_guard lock(mutex_);
    return getValueLocked(key);
}

bool Config::getBool(std::string_view key, bool fallback) const {
    std::lock_guard lock(mutex_);
    return getValueLocked(key).asBool(fallback);
}

int64_t Config::getInt(std::string_view key, int64_t fallback) const {
    std::lock_guard lock(mutex_);
    return getValueLocked(key).asInt(fallback);
}

double Config::getDouble(std::string_view key, double fallback) const {
    std::lock_guard lock(mutex_);
    return getValueLocked(key).asDouble(fallback);
}

std::string Config::getString(std::string_view key, std::string fallback) const {
    std::lock_guard lock(mutex_);
    return getValueLocked(key).asString(std::move(fallback));
}

void Config::set(std::string_view key, const JsonValue& value) {
    {
        std::lock_guard lock(mutex_);
        setLocked(key, value);
        dirty_ = true;
    }
    notify(key, value);
}

void Config::setBool(std::string_view key, bool value) { set(key, JsonValue(value)); }
void Config::setInt(std::string_view key, int64_t value) { set(key, JsonValue(value)); }
void Config::setDouble(std::string_view key, double value) { set(key, JsonValue(value)); }
void Config::setString(std::string_view key, std::string value) { set(key, JsonValue(std::move(value))); }

void Config::remove(std::string_view key) {
    {
        std::lock_guard lock(mutex_);
        const size_t dot = key.find('.');
        if (dot == std::string_view::npos) {
            root_.erase(key);
        } else {
            root_[key.substr(0, dot)].erase(key.substr(dot + 1));
        }
        dirty_ = true;
    }
    notify(key, JsonValue());
}

JsonValue Config::section(ConfigCategory category) const {
    std::lock_guard lock(mutex_);
    return root_[sectionName(category)];
}

void Config::setSection(ConfigCategory category, const JsonValue& value) {
    set(sectionName(category), value);
}

std::vector<std::string> Config::keys() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> out;
    for (const auto& [key, section] : root_.asObject()) {
        if (!section.isObject()) {
            out.push_back(key);
            continue;
        }
        for (const auto& [memberKey, value] : section.asObject()) {
            out.push_back(key + "." + memberKey);
        }
    }
    return out;
}

void Config::setListener(Listener listener) {
    std::lock_guard lock(mutex_);
    listener_ = std::move(listener);
}

void Config::notify(std::string_view key, const JsonValue& value) {
    Listener listener;
    {
        std::lock_guard lock(mutex_);
        listener = listener_;
    }
    if (listener) {
        listener(key, value);
    }
}

bool Config::dirty() const {
    std::lock_guard lock(mutex_);
    return dirty_;
}

void Config::markClean() {
    std::lock_guard lock(mutex_);
    dirty_ = false;
}

} // namespace zephyr::core
