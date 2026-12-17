#include "Core/Application.hpp"
#include "Core/ClientIdentityUpdater.hpp"
#include "Core/Update.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <sstream>
#include <thread>

#if defined(_WIN32)
// For GetProcessMemoryInfo / GetProcessTimes on the dashboard tiles. psapi.h
// needs windows.h first; both are kept out of the shared headers so the engine
// still compiles on a non-Windows host.
#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#    include <psapi.h>
#endif

#include "Bot/BotConnection.hpp"
#include "Bot/BotEvents.hpp"
#include "Bot/BotManager.hpp"
#include "Bot/BotState.hpp"
#include "Bot/BanwaveConnectionManager.hpp"
#include "Bot/TelemetryCollector.hpp"
#include "Core/CrashHandler.hpp"
#include "Core/DiscordConstants.hpp"
#include "Core/License.hpp"
#include "Core/LicenseEndpoint.hpp"
#include "Core/Logger.hpp"
#include "Core/SecurityIntegrity.hpp"
#include "Core/Update.hpp"
#include "Core/Version.hpp"
#include "Game/Net/GrowtopiaLogin.hpp"
#include "Network/LicenseService.hpp"
#include "Network/NetworkUtils.hpp"
#include "Scripting/LuaManager.hpp"

namespace zephyr::core {

using core::Status;

namespace {
constexpr const char* kSubsystem = "app";

/// Working set and CPU time for this process, for the dashboard tiles. Windows
/// only: the engine half runs on this platform, and a portable reading would be
/// a second implementation nothing uses.
#if defined(_WIN32)
struct ProcessUsage {
    double memoryMb = 0.0;
    /// Process CPU time in seconds across all cores, summed since launch. The
    /// dashboard turns this into a percentage against wall-clock uptime.
    double cpuSeconds = 0.0;
    bool valid = false;
};

ProcessUsage sampleProcessUsage() {
    ProcessUsage usage;
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                             sizeof(memory))) {
        usage.memoryMb = static_cast<double>(memory.WorkingSetSize) / (1024.0 * 1024.0);
        usage.valid = true;
    }
    FILETIME creation{};
    FILETIME exit{};
    FILETIME kernel{};
    FILETIME user{};
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
        auto toSeconds = [](const FILETIME& time) {
            ULARGE_INTEGER value{};
            value.LowPart = time.dwLowDateTime;
            value.HighPart = time.dwHighDateTime;
            // FILETIME is 100-nanosecond units.
            return static_cast<double>(value.QuadPart) / 1.0e7;
        };
        usage.cpuSeconds = toSeconds(kernel) + toSeconds(user);
    }
    return usage;
}
#endif

/// Human-readable byte count with one decimal, e.g. "12.3 MB". Kept local:
/// this is the only place in the engine that formats a byte total for display.
std::string humanBytes(uint64_t bytes) {
    const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[32];
    if (unit == 0) {
        std::snprintf(buffer, sizeof(buffer), "%llu B", static_cast<unsigned long long>(bytes));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.1f %s", value, units[unit]);
    }
    return buffer;
}
} // namespace

Application::Application() = default;
Application::~Application() {
    if (started_) {
        static_cast<void>(shutdown());
    }
}

Status Application::setupLogging() {
    Logger& logger = Logger::instance();
    LogLevel level = LogLevel::Info;
    static_cast<void>(parseLogLevel(context_.config.getString("logging.level", "info"), level));
#if defined(NDEBUG)
    // A release build floors the level at Info: the debug stream carries
    // license/auth internals (tokens, envelope bytes, handshake detail) and a
    // shipped binary must never emit them, however the config is set. Debug
    // builds keep the configurable level so a developer can see everything.
    // Anything *below* Info is clamped, not just Debug — with the floor now
    // read as "this severity and worse", a Trace setting would otherwise turn
    // into "emit everything" in a shipped binary.
    if (level < LogLevel::Info) {
        level = LogLevel::Info;
    }
#endif
    logger.setLevel(level);
    logger.start();

    if (context_.config.getBool("logging.file_logging", true)) {
        Status dirStatus = context_.storage.ensureDirectory(context_.storage.logsDir());
        if (dirStatus.isOk()) {
            const size_t maxBytes =
                static_cast<size_t>(context_.config.getInt("logging.max_file_bytes", 4194304));
            const size_t maxFiles = static_cast<size_t>(context_.config.getInt("logging.max_files", 5));
            logger.addSink(std::make_shared<FileLogSink>(context_.logPath(), maxBytes, maxFiles));
        }
    }
    if (!context_.config.getBool("logging.console_sink", true)) {
        logger.removeSink("console");
    }
    return Status::ok();
}

void Application::wireConfigListeners() {
    context_.config.setListener([this](std::string_view key, const JsonValue& value) {
        static_cast<void>(value);
        const std::string name(key);
        if (name.rfind("scripts.", 0) == 0 && context_.scripts != nullptr) {
            context_.scripts->applyConfig(context_.config);
        } else if (name == "logging.level") {
            LogLevel level = LogLevel::Info;
            static_cast<void>(parseLogLevel(context_.config.getString("logging.level", "info"), level));
#if defined(NDEBUG)
            // Same floor as setupLogging: a release build cannot be talked into
            // the debug stream after startup either.
            if (level < LogLevel::Info) {
                level = LogLevel::Info;
            }
#endif
            Logger::instance().setLevel(level);
        }
    });
}

Status Application::startup(const StartupOptions& options) {
    const auto startupStarted = std::chrono::steady_clock::now();
    if (started_) {
        return Error(ErrorCode::ALREADY_RUNNING, "application is already started");
    }
    options_ = options;

    // Tamper / debugger baseline. Evaluated once, before anything reads the
    // license, because the license gate and bot creation both consult it. A
    // Debug build (or ZEPHYR_DEV_BYPASS_GATE) relaxes it so a developer is not
    // locked out; Release does not.
#if !defined(NDEBUG)
    core::SecurityIntegrity::setDevelopmentRelaxed(std::getenv("ZEPHYR_DEV_BYPASS_GATE") != nullptr);
#endif
    core::SecurityIntegrity::evaluate();
    if (core::SecurityIntegrity::tampered()) {
        LUM_WARN(kSubsystem, "integrity check flagged this process (%s)",
                 core::SecurityIntegrity::reason().c_str());
    }

    // 0. Storage root override. Everything below derives paths from storage,
    // so this has to happen before the first path is consumed.
    if (!options.storageRoot.empty()) {
        context_.setStorageRoot(options.storageRoot);
        // And it has to reach the components that build their own Storage.
        // Without this, `--root` moved logging, config and items but left bots,
        // scripts, the license store and the config's own defaults on the
        // platform directory: two roots in one process, where a run against a
        // copy would read — and then rewrite — the real bots.json.
        Storage::setDefaultRoot(context_.storage.root());
        LUM_INFO(kSubsystem, "storage root override: %s", context_.storage.root().c_str());
    }

    // 0b. One-time adoption of the pre-rename profile. The root used to be
    // called `Sylphie`; without this an upgrade would start on an empty profile
    // and look like the app lost every saved bot. Runs before ensureLayout so
    // the directories it copies are the ones that get used, and skips an
    // explicit root (ZEPHYR_HOME / storageRoot) on purpose: those are somebody's
    // deliberate directory, not the user's profile.
    const Storage::LegacyProfileMigration migration = Storage::migrateLegacyProfile();

    // 1. Storage layout.
    Status status = context_.storage.ensureLayout();
    if (!status.isOk()) {
        LUM_FATAL(kSubsystem, "storage is unavailable: %s", status.error().toString().c_str());
        return status;
    }

    // 2. Configuration.
    const std::string configPath =
        options.configPath.empty() ? context_.configPath() : options.configPath;
    Status configStatus = context_.config.load(configPath);
    if (!configStatus.isOk()) {
        LUM_WARN(kSubsystem, "configuration could not be loaded (%s); continuing with defaults",
                 configStatus.error().toString().c_str());
    }
    if (!options.overrides.empty()) {
        static_cast<void>(context_.config.applyOverrides(options.overrides));
    }

    // 3. Logger, then the crash net. The handler writes its report into the
    // log directory, so it can only be installed once the root is known.
    setupLogging();
    core::CrashHandler::install(context_.storage.logsDir());
    // A crashed app must not leave every bot looking online until the server's
    // own timeout: the hook sends an ENet DISCONNECT on each live session from
    // the crash handler, before the report is written.
    core::CrashHandler::setEmergencyShutdown([] { bot::BotConnection::disconnectAllNow(); });
    LUM_INFO(kSubsystem, "Zephyr %s starting (root %s)", ZEPHYR_VERSION_STRING,
             context_.storage.root().c_str());
    // Which config file is live is a real question once a `config.json` beside
    // the executable can take over: the two files look alike, and an edit to the
    // one that is not in use changes nothing at all.
    LUM_INFO(kSubsystem, "configuration: %s", configPath.c_str());

    // The migration happens before any sink exists, so it is reported here,
    // where the log file it is writing to is the one it just renamed.
    if (migration.attempted) {
        if (migration.copied) {
            LUM_INFO(kSubsystem,
                     "profile migrated from %s to %s; the old folder is left in place as a backup",
                     migration.from.c_str(), migration.to.c_str());
        } else {
            LUM_WARN(kSubsystem, "profile migration from %s failed: %s", migration.from.c_str(),
                     migration.error.c_str());
        }
    }

    // 4. Network.
    status = net::initializeNetworking();
    if (!status.isOk()) {
        LUM_ERROR(kSubsystem, "networking initialisation failed: %s",
                  status.error().toString().c_str());
    }

    // 5. Game assets and the item database. The renderer reads the game's own
    // items.dat and sprite atlases, so both come from the same resolved install
    // and can never disagree about which one is in use.
    context_.refreshGameAssets();

    // 6. Licensing. The stored envelope is verified here, before anything
    // else looks at the license, so every entry point agrees: the GUI gate, a
    // headless run, --exec and a Lua script all see the same state. Nothing
    // goes to the network here on purpose, so a machine with no server still
    // starts and simply reports the license it already has.
    context_.restoreLicense();

    // Client identity overrides (PRD2 F-14). Applied once, here, before any
    // login can start: a protocol or version change is then a config edit rather
    // than a rebuild. The applied key list is logged so a typo'd key is visible
    // instead of silently doing nothing.
    const core::JsonValue overrides = context_.config.getValue("client.identity");
    if (overrides.isObject()) {
        game::GrowtopiaConstants identity;
        auto applied = game::applyIdentityOverrides(identity, overrides);
        if(context_.config.getBool("client.auto_update",true)) {
            const game::GrowtopiaConstants baseline;
            identity.protocol=std::max(identity.protocol,baseline.protocol);
            identity.redirectProtocol=std::max(identity.redirectProtocol,baseline.redirectProtocol);
            if(core::compareVersions(identity.gameVersion,baseline.gameVersion)<0) identity.gameVersion=baseline.gameVersion;
        }
        game::setGrowtopiaConstants(std::move(identity));
        if (applied.hasValue() && !applied.value().empty()) {
            std::string keys;
            for (const std::string& key : applied.value()) {
                if (!keys.empty()) {
                    keys += ", ";
                }
                keys += key;
            }
            LUM_INFO(kSubsystem, "client identity overridden from config: %s", keys.c_str());
        }
    } else {
        game::setGrowtopiaConstants({});
    }

    clientIdentitySubscription_ = context_.events.subscribeDeferred(EventType::ClientIdentityConfirmed,
        [this, configPath](const Event& event) {
            const auto& accepted = static_cast<const bot::ClientIdentityConfirmedEvent&>(event);
            const auto active = game::growtopiaConstants();
            // An older parallel login may finish after another bot discovered a newer version.
            if (accepted.gameVersion != active.gameVersion || accepted.protocol != active.protocol ||
                accepted.redirectProtocol != active.redirectProtocol) return;
            JsonValue identity = context_.config.getValue("client.identity");
            if (!identity.isObject()) identity = JsonValue::object();
            if (identity.getString("game_version", "") == accepted.gameVersion &&
                identity.getInt("protocol", 0) == accepted.protocol &&
                identity.getInt("redirect_protocol", 0) == accepted.redirectProtocol &&
                !context_.config.dirty()) return;
            identity.set("game_version", accepted.gameVersion);
            identity.set("protocol", static_cast<int64_t>(accepted.protocol));
            identity.set("redirect_protocol", static_cast<int64_t>(accepted.redirectProtocol));
            context_.config.set("client.identity", identity);
            const auto saved = context_.config.save(configPath);
            if (!saved.isOk()) {
                LUM_WARN(kSubsystem, "could not save confirmed client identity: %s", saved.error().toString().c_str());
            }
        });

    context_.features.setEdition(context_.config.getBool("general.development_mode", true)
                                     ? Edition::Development
                                     : context_.license.edition());

    // 7. Managers.
    context_.tasks.start();
    context_.createManagers();
    if(options.startBots && context_.clientIdentity && context_.config.getBool("client.auto_update",true))
        static_cast<void>(context_.tasks.submit([service=context_.clientIdentity]{static_cast<void>(service->refresh());}));
    wireConfigListeners();

    if (context_.scripts != nullptr) {
        context_.scripts->applyConfig(context_.config);
    }

    // 7b. Updater. Opt-in: without a manifest URL the checker stays disabled and
    // the app never contacts anything on its own.
    context_.updates.setManifestUrl(context_.config.getString("updates.manifest_url", {}));
    context_.updates.setMinimumInterval(
        static_cast<uint64_t>(context_.config.getInt("updates.minimum_interval_hours", 6)) * 3600);
    if (context_.config.getBool("updates.check_on_startup", false)) {
        const core::Status updateStatus = context_.updates.checkNow();
        if (!updateStatus.isOk()) {
            LUM_DEBUG(kSubsystem, "startup update check skipped: %s",
                      updateStatus.error().toString().c_str());
        }
    }

    // 8. Persisted state.
    if (context_.bots != nullptr) {
        static_cast<void>(context_.bots->load());
        context_.bots->startTicking();
    }
    if (options.loadScripts && context_.scripts != nullptr) {
        static_cast<void>(context_.scripts->scanScriptsDirectory());
    }

    // 9. Bots.
    // The saved bots are already restored by BotManager::load() above, so they are
    // in the table. They are deliberately NOT started here.
    //
    // Every launch is a login. Growtopia soft-blocks an account that logs in too
    // often, and a soft block retried hard enough becomes a 24 hour lock — which
    // is exactly what happened when opening the app four times in an hour ran
    // startAll() and the one saved bot logged in each time. Restarting the
    // application should never spend a login on its own.
    //
    // `bots.auto_start` brings the old behaviour back for a user who wants it.
    // The "Start all" button on the Bots page starts them whenever they like,
    // which is the deliberate way to spend a login.
    if (options.startBots && context_.bots != nullptr) {
        if (context_.config.getBool("bots.auto_start", false)) {
            LUM_INFO(kSubsystem, "bots.auto_start is on: starting %zu bot(s)",
                     context_.bots->count());
            static_cast<void>(context_.bots->startAll());
        } else {
            LUM_INFO(kSubsystem,
                     "%zu saved bot(s) loaded and NOT started; press Start (or Start all) to "
                     "connect. Set bots.auto_start to true to change this.",
                     context_.bots->count());
        }
    }

    context_.runtime.start();
    started_ = true;
    startDiscordPresence();
    LUM_INFO(kSubsystem, "startup complete in %llu ms",
             static_cast<unsigned long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - startupStarted).count()));
    return Status::ok();
}

void Application::pumpFor(std::chrono::milliseconds duration) {
    if (duration.count() <= 0) {
        context().tasks.drain();
        tick(0.0);
        return;
    }
    const auto deadline = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < deadline) {
        tick(0.016);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    // The task pool is drained last so a result produced on the last frame is
    // not left sitting in the queue when the caller looks for it.
    context().tasks.drain();
    tick(0.016);
}

void Application::tick(double deltaSeconds) {
    if (!started_) {
        return;
    }
    const auto frameStart = std::chrono::steady_clock::now();

    // Let commands advance the loop: a bot login is queued and its result only
    // exists once the loop has run, and the `wait` command needs somewhere to
    // put those frames.
    context().setPump([this](std::chrono::milliseconds duration) { pumpFor(duration); });

    // 1. Deliver queued events, including Lua callbacks, within the frame's budget.
    context_.events.drain(std::chrono::milliseconds(4));

    // 2. Subsystem ticks.
    if (context_.scripts != nullptr) {
        context_.scripts->tick(context_.runtime.uptimeMs());
    }
    if (context_.bots != nullptr) {
        // The bot manager runs its own tick thread; the UI only samples state.
    }

    // 3. The license heartbeat. Scheduled here, run on the task pool: it performs
    //    HTTP and must never sit on the frame thread.
    maybeHeartbeatLicense();

    // 3c. Global Banwave Monitor. Telemetry leaves on the task pool; the frame
    //     only decides whether a flush/poll is due and feeds the connection
    //     manager the latest cached status.
    updateBanwaveMonitor();

    // 3a. Integrity re-check, on a coarse cadence. A one-shot startup check is
    //     beaten by attaching a debugger afterwards, so the cheap signals are
    //     re-evaluated every ~10 s of uptime. Cheap: one debugger query and one
    //     module read.
    //
    //     The license verdict is recomputed on the same cadence, and for the
    //     same reason: `refresh()` re-derives `isActive()` from the independent
    //     facts rather than trusting the `status_` field, so a runtime patch
    //     that flipped that field is noticed here. Not per frame -- it hashes
    //     the machine fingerprint, which is not free.
    {
        const uint64_t now = context_.runtime.uptimeMs();
        if (now >= nextIntegrityCheckMs_) {
            core::SecurityIntegrity::recheck();
            nextIntegrityCheckMs_ = now + 10000;
        }
    }

    // 3b. Discord Rich Presence. Reads a snapshot and compares it to the last
    //     value sent, so an idle application does no work and sends nothing.
    updateDiscordPresence();

    // 4. Bookkeeping.
    context_.runtime.countFrame();
    context_.runtime.recordFrame(deltaSeconds * 1000.0);

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - frameStart);
    lastFrameMs_ = static_cast<uint64_t>(elapsed.count());
}

ShutdownReport Application::shutdown() {
    // First, so a queued background action (a bot login deferred to the task
    // pool) sees it and bails rather than firing during the drain below.
    context_.shuttingDown.store(true);
    ShutdownReport report;
    if (!started_) {
        return report;
    }
    report.uptimeMs = context_.runtime.uptimeMs();
    report.frames = context_.runtime.frameCount();
    Logger& logger = Logger::instance();
    LUM_INFO(kSubsystem, "shutting down (uptime %llu ms, %llu frames)",
             static_cast<unsigned long long>(report.uptimeMs),
             static_cast<unsigned long long>(report.frames));

    if (context_.scripts != nullptr) {
        static_cast<void>(context_.scripts->stopAll());
    }
    if (context_.bots != nullptr) {
        report.bots = context_.bots->count();
        // The ticker is a producer: stopping it before the drain is what makes
        // "nothing new is submitted after the join" true.
        context_.bots->stopTicking();
    }

    // Join the task pool BEFORE touching the bots.
    //
    // A bot login runs on this pool, and `Bot::start` drives the bot's whole
    // lifecycle for up to a minute (the dashboard's 3 s/15 s soft-limit retries
    // and the login gate's 60 s wait are both inside it). Stopping the bots first
    // -- as this did -- put `stopAll()` on the UI thread and the login on a worker
    // in the same object at the same time, which is a data race on `state_`,
    // `config_` and `session_`: a `std::string` torn between two threads. The
    // reports in `logs/zephyr-crash-*.txt` are that race: two 0xC0000005 in the
    // same build, both a few milliseconds after `bot N login failed in the
    // background` -- i.e. the first allocation after the join, on a corrupted heap.
    // The cost is that closing the window during a login waits for that login to
    // give up; that wait already happened at `tasks.shutdown()` a few lines below.
    context_.tasks.drain();
    context_.tasks.shutdown();

    if (context_.bots != nullptr) {
        static_cast<void>(context_.bots->stopAll());
    }

    // Stop the presence before the logger drains: it joins a worker thread, and
    // a worker that logs into a torn-down Logger is a use-after-free. Closing the
    // IPC pipe is also what clears the presence from the user's profile.
    if (presence_ != nullptr) {
        presence_->stop();
        presence_.reset();
    }

    context_.events.drain();
    context_.events.unsubscribe(clientIdentitySubscription_.id);
    const Status saved = context_.saveAll();
    if (!saved.isOk()) {
        report.errors.push_back(saved.error().toString());
    }

    context_.events.clearDeferred();
    context_.runtime.stop();
    logger.flush();
    report.logRecords = logger.stats().written;
    logger.shutdown();

    started_ = false;
    return report;
}

bool Application::running() const { return started_ && !context_.runtime.exitRequested(); }

void Application::startDiscordPresence() {
    // Presence is always on: the application id is compiled in, not a setting,
    // so it advertises Zephyr for every user and cannot be switched off. Discord
    // not running is normal and handled inside DiscordPresence (silent retry).
    presence_ = std::make_unique<DiscordPresence>();
    presence_->start(core::discord::kApplicationId);
}

void Application::updateDiscordPresence() {
    if (presence_ == nullptr) {
        return;
    }
    const Config& config = context_.config;

    PresenceActivity activity;
    activity.largeImageKey = core::discord::kLargeImageKey;
    // ASCII only, deliberately: this string crosses a source file into a narrow
    // literal and then onto Discord's UTF-8 payload. A typographic separator
    // needs the compiler to agree about the source encoding, and when it does
    // not it arrives as mojibake on the user's profile.
    activity.largeImageText = std::string(ZEPHYR_DISPLAY_NAME) + " v" + ZEPHYR_VERSION_STRING +
                              " (" + ZEPHYR_CHANNEL + ")";
    const auto links = context_.license.clientSettings();
    activity.buttons = {{{"Zephyr Discord", links.discordUrl.starts_with("https://")
                                         ? links.discordUrl : core::discord::kInviteUrl},
                         {"Zephyr Website", links.hubUrl.starts_with("https://")
                                         ? links.hubUrl : core::kHubUrl}}};

    if (context_.bots != nullptr) {
        // snapshots() is a copy under the manager's own lock, so no bot lock is
        // held while the presence thread does its IPC work.
        const std::vector<bot::BotSnapshot> bots = context_.bots->snapshots();
        size_t online = 0;
        for (const bot::BotSnapshot& snapshot : bots) {
            if (bot::isOnline(snapshot.state)) {
                ++online;
            }
        }
        activity.partyCurrent = static_cast<int32_t>(online);
        activity.partyMax = config.getBool("discord.show_party", true)
                                ? static_cast<int32_t>(bots.size())
                                : 0;

        if (online == 0) {
            activity.details = bots.empty() ? "No bots yet" : "No bots running";
            activity.state = "Idle";
        } else {
            activity.details = "Managing " + std::to_string(online) +
                               (online == 1 ? " bot" : " bots");
            // Deliberately no world name here. A presence is broadcast to anyone
            // who can see the profile, so naming the world a bot is standing in
            // tells a stranger which account is where; counts say the same thing
            // about how hard the user is running without that.
            activity.state = "Online";
        }
    } else {
        activity.details = "Ready";
    }

    presence_->setActivity(activity);
}

void Application::maybeHeartbeatLicense() {
    // A refused license is not re-checked: the app has stopped, and asking again
    // would only produce the same answer while the UI explains it.
    if (context_.licenseRefused()) {
        return;
    }
    if (!context_.license.isActive()) {
        nextHeartbeatMs_ = 0;
        return;
    }
    if (heartbeatInFlight_.load()) {
        return;
    }
    const uint64_t now = context_.runtime.uptimeMs();
    if (nextHeartbeatMs_ != 0 && now < nextHeartbeatMs_) {
        return;
    }

    const std::string server = context_.secrets.available()
                                   ? core::licenseServerUrl(context_.secrets)
                                   : core::defaultLicenseServer();
    heartbeatInFlight_.store(true);
    const core::Status scheduled = context_.tasks.submit([this, server] {
        net::LicenseService service(context_.license, context_.secrets, context_.http, server);
        const net::LicenseState state = service.heartbeat();

        if (state.active) {
            // Follow the server's cadence. A reply of zero would mean "check as
            // fast as you can", which is a denial of service with extra steps,
            // so the floor is the client's own default.
            const uint32_t wait =
                state.nextHeartbeatSeconds > 0 ? state.nextHeartbeatSeconds
                                               : net::LicenseService::kHeartbeatSeconds;
            nextHeartbeatMs_ = context_.runtime.uptimeMs() + wait * 1000u;
        } else if (state.reason == "network" || state.reason == "grace") {
            // Unreachable: try again next tick. The service is what decides when
            // the grace period has run out, so this arm only schedules.
            nextHeartbeatMs_ = context_.runtime.uptimeMs() +
                               net::LicenseService::kHeartbeatSeconds * 1000u;
        } else {
            // Recorded on the context, which is what the UI reads, so there is
            // one answer rather than two that can disagree.
            context_.noteLicenseRefused(state.reason + ": " + state.message);
            nextHeartbeatMs_ = 0;
            LUM_ERROR(kSubsystem, "license refused by the server: %s", state.message.c_str());
        }
        heartbeatInFlight_.store(false);
    });
    if (!scheduled.isOk()) {
        heartbeatInFlight_.store(false);
        nextHeartbeatMs_ = now + net::LicenseService::kHeartbeatSeconds * 1000u;
    }
}

namespace {

/// A random, anonymous per-install id. It is not derived from any device
/// signal: the backend only needs to count unique clients, and an identifier
/// that is stable across a reinstall is a fingerprint the PRD forbids.
std::string makeMonitorClientId() {
    std::random_device rd;
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (int i = 0; i < 32; ++i) {
        out.push_back(kHex[rd() & 0x0F]);
    }
    return out;
}

} // namespace

void Application::updateBanwaveMonitor() {
    bot::TelemetryCollector& telemetry = bot::TelemetryCollector::instance();

    bot::MonitorConfig config;
    config.enabled = context_.config.getBool("monitor.enabled", false);
    config.autoDisconnect = context_.config.getBool("monitor.auto_disconnect", false);
    config.autoReconnect = context_.config.getBool("monitor.auto_reconnect", false);
    config.minThreshold = context_.config.getDouble("monitor.min_threshold", 0.0);
    config.maxThreshold = context_.config.getDouble("monitor.max_threshold", 0.6);
    config.recoveryCooldownSeconds = static_cast<int>(
        context_.config.getInt("monitor.recovery_cooldown", 60));
    config.clientId = context_.config.getString("monitor.client_id", "");

    const uint64_t now = context_.runtime.uptimeMs();
    if (monitorServer_.empty()) {
        monitorServer_ = context_.secrets.available()
                             ? core::licenseServerUrl(context_.secrets)
                             : core::defaultLicenseServer();
    }
    if (config.enabled) {
        if (config.clientId.empty()) {
            config.clientId = makeMonitorClientId();
            context_.config.setString("monitor.client_id", config.clientId);
            static_cast<void>(context_.config.save(context_.configPath()));
        }
        // The secrets file and the machine fingerprint are not per-frame work:
        // refresh them on a coarse cadence, which is also what picks up a code
        // redeemed or a server overridden while the app runs.
        if (now >= nextMonitorRefreshMs_) {
            nextMonitorRefreshMs_ = now + 30000;
            monitorMachineId_ = core::LicenseManager::machineId();
            monitorServer_ = context_.secrets.available()
                                 ? core::licenseServerUrl(context_.secrets)
                                 : core::defaultLicenseServer();
            if (context_.license.isActive()) {
                const auto loaded =
                    context_.secrets.load(net::LicenseService::kCodeStorageKey);
                if (loaded.hasValue()) {
                    monitorCode_ = loaded.value();
                }
            }
        }
    }
    telemetry.configure(config, monitorCode_, monitorMachineId_, monitorServer_);

    // Per-bot connection state, read from the manager's snapshot so no bot lock
    // is held here. A suspended account is reported as such, and the connection
    // manager never reconnects one.
    if (context_.bots != nullptr) {
        for (const bot::BotSnapshot& snap : context_.bots->snapshots()) {
            telemetry.noteBotState(snap.id, bot::stateName(snap.state),
                                   snap.loginHoldKind == "banned");
        }
    }

    telemetry.tick(context_.tasks);

    if (context_.bots != nullptr) {
        bot::BanwaveConnectionManager::instance().tick(*context_.bots, config,
                                                       telemetry.status(), now);
    }
}

std::string Application::statusLine() const {
    std::ostringstream out;
    out << ZEPHYR_DISPLAY_NAME << ' ' << ZEPHYR_VERSION_STRING << " | ";
    if (context_.bots != nullptr) {
        const bot::ManagerStats stats = context_.bots->stats();
        out << "bots " << stats.online << '/' << stats.total << " | ";
    }
    if (context_.scripts != nullptr) {
        out << "scripts " << context_.scripts->runningCount() << '/' << context_.scripts->count()
            << " | ";
    }
    out << "up " << context_.runtime.uptimeSeconds() << "s";
    return out.str();
}

std::vector<std::pair<std::string, std::string>> Application::dashboardStats() const {
    std::vector<std::pair<std::string, std::string>> out;

    if (context_.bots != nullptr) {
        const bot::ManagerStats stats = context_.bots->stats();
        out.emplace_back("Bots", std::to_string(stats.online) + " / " + std::to_string(stats.total));
        out.emplace_back("In world", std::to_string(stats.inWorld));
        // The bytes every bot has pushed to the game servers. This is the
        // "out to Growtopia" number: it is the ENet wire total, not the web
        // login, and it only ever grows until the app is restarted.
        out.emplace_back("Sent", humanBytes(stats.bytesSentTotal));
    }

    // Process health, both realtime and both for THIS process only.
    //
    //   Memory — the working set, which is the RAM the operating system has
    //            actually committed to Zephyr. Sampled fresh every call, so it
    //            is live.
    //   CPU    — the delta of this process's own CPU time over the delta of
    //            wall-clock time between samples, NOT an average since launch.
    //            An average hides a spike for minutes; a delta shows it now,
    //            which is what a user watching for a busy bot actually wants.
    //            One fully busy core reads 100%, two 200%, and so on.
#if defined(_WIN32)
    {
        const ProcessUsage usage = sampleProcessUsage();
        if (usage.valid) {
            char memory[32];
            std::snprintf(memory, sizeof(memory), "%.0f MB", usage.memoryMb);
            out.emplace_back("Memory", memory);
        }

        const auto now = std::chrono::steady_clock::now();
        if (lastCpuSample_.time_since_epoch().count() != 0) {
            const double wallSeconds =
                std::chrono::duration<double>(now - lastCpuSample_).count();
            const double cpuDelta = usage.cpuSeconds - lastCpuSeconds_;
            // Windows updates process CPU time on a ~15.6ms scheduler tick, so a
            // per-frame delta is 0 on most frames and spikes on the rest — the
            // "0% blink" the display showed. The sample window is widened to at
            // least a third of a second so there is always something to divide,
            // and the result is smoothed so the number moves instead of jumping.
            constexpr double kMinWindowSeconds = 0.34;
            if (wallSeconds >= kMinWindowSeconds && cpuDelta >= 0.0) {
                const double instant = cpuDelta / wallSeconds * 100.0;
                // EMA with a heavy old-term: a burst still shows, but one
                // scheduler hiccup cannot make the tile flicker to 0.
                lastCpuPercent_ = lastCpuPercent_ * 0.6 + instant * 0.4;
                lastCpuSeconds_ = usage.cpuSeconds;
                lastCpuSample_ = now;
            }
        } else {
            // First call: no interval to divide by yet.
            lastCpuSeconds_ = usage.cpuSeconds;
            lastCpuSample_ = now;
        }
        char cpu[32];
        std::snprintf(cpu, sizeof(cpu), "%.0f%%", lastCpuPercent_);
        out.emplace_back("CPU", cpu);
    }
#endif

    return out;
}

} // namespace zephyr::core
