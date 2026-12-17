#include "Core/AppContext.hpp"

#include <filesystem>
#include <system_error>

#include "Bot/BotManager.hpp"
#include "Core/LicenseEndpoint.hpp"
#include "Core/Logger.hpp"
#include "Core/ClientIdentityUpdater.hpp"
#include "Network/LicenseService.hpp"
#include "Scripting/LuaManager.hpp"

namespace zephyr::core {

namespace {
constexpr const char* kSubsystem = "core.app";
} // namespace

AppContext::AppContext(std::string root)
    : storage(std::move(root)), tasks(0), secrets(storage.path("config/secrets.json")) {}


void AppContext::setStorageRoot(std::string root) {
    storage.setRoot(std::move(root));
    secrets.setPath(storage.path("config/secrets.json"));
}

std::string AppContext::configPath() const {
    // The settings file is `config.json` beside the executable, and it is
    // always there: the layout this app ships in is exe + items.dat +
    // scripts/ + config.json, and a user who edits that file has to be able to
    // find it. It holds the settings and nothing else -- the app version, the
    // licence server and the other internal values are compiled in.
    //
    // A profile that already has one (an older build wrote
    // <root>/config/zephyr.json) is moved beside the executable rather than
    // left to compete with it: two files that both claim to be the settings
    // is how an edit goes missing.
    const std::string exeDir = Storage::executableDirectory();
    if (!exeDir.empty()) {
        std::error_code error;
        const std::filesystem::path beside = std::filesystem::path(exeDir) / "config.json";
        if (std::filesystem::is_regular_file(beside, error)) {
            return beside.string();
        }
        error.clear();
        const std::filesystem::path profile =
            std::filesystem::path(storage.path("config/zephyr.json"));
        if (std::filesystem::is_regular_file(profile, error)) {
            // The old profile is the user's settings: carry them over instead
            // of starting from the defaults.
            std::string carried;
            if (storage.readFile(profile.string(), carried).isOk()) {
                if (storage.writeFileAtomic(beside.string(), carried).isOk()) {
                    return beside.string();
                }
            }
        } else {
            // Fresh machine: write the settings file with every setting at its
            // default, so the file beside the executable is the whole truth
            // from the first start.
            if (storage.writeFileAtomic(beside.string(), freshInstallConfigText()).isOk()) {
                return beside.string();
            }
        }
    }
    // An executable directory that cannot be written (a read-only install)
    // still leaves the app working: the profile path holds the settings.
    return storage.path("config/zephyr.json");
}

std::string AppContext::logPath() const {
    return storage.path("logs/" + config.getString("logging.file_name", "zephyr.log"));
}

void AppContext::createManagers() {
    std::string profileUrl=core::licenseServerUrl(secrets);
    while(!profileUrl.empty() && profileUrl.back()=='/') profileUrl.pop_back();
    clientIdentity=std::make_shared<ClientIdentityUpdater>(config,configPath(),profileUrl+"/v1/client-profile");
    if(!config.getString("client.profile_cache",{}).empty()) {
        const auto restored=clientIdentity->restore();
        if(!restored.isOk()) LUM_WARN(kSubsystem,"cached compatibility profile rejected: %s",restored.error().toString().c_str());
    }
    bots = std::make_shared<bot::BotManager>(&events, &config, &items);
    bots->setIdentityRefresh([service=clientIdentity](bool force) {
        const auto result=service->refresh(force);
        if(!result.isOk()) LUM_DEBUG("client.identity","profile unavailable; retaining known identity: %s",result.error().toString().c_str());
    });
    bots->setFeatures(&features);
    bots->setLicense(&license);
    bots->setSecureStorage(&secrets);
    bots->setTaskManager(&tasks);
    // Before any bot is created: a bot that names no proxy draws one from the
    // pool at construction time, so an empty pool would mean twenty bots all
    // went direct (PRD2 F-23).
    static_cast<void>(bots->loadProxyPool());

    // Periodic proxy health check (PRD2 §7.6). Off unless the pool has something
    // to check; the interval is floored at 5 s inside the setter.
    scripts = std::make_unique<scripting::LuaManager>(&events, &config, &tasks, &http, bots.get(),
                                                 &storage);
    scripts->setItemDatabase(&items);
    scripts->attachToBus();
}

Status AppContext::saveAll() const {
    Status result = config.save(configPath());
    if (bots != nullptr) {
        const Status botsStatus = bots->save();
        if (!botsStatus.isOk() && result.isOk()) {
            result = botsStatus;
        }
    }
    return result;
}

void AppContext::noteLicenseRefused(std::string reason) {
    {
        const std::lock_guard lock(licenseReasonMutex_);
        licenseRefusalReason_ = std::move(reason);
    }
    licenseRefused_.store(true);
}

void AppContext::restoreLicense() {
    const std::string server = core::licenseServerUrl(secrets);
    net::LicenseService service(license, secrets, http, server);
    const net::LicenseState state = service.restoreStored();
    // A license refused at startup is a lock, not a soft state: there is nothing
    // to verify offline if the server already said no.
    if (!state.active && state.reason != "none" && state.reason != "network") {
        noteLicenseRefused(state.reason + ": " + state.message);
    }
    if (state.active) {
        LUM_INFO("app.license", "license verified: %s (%s, max %d bot(s))", state.licensee.c_str(),
                 state.edition.c_str(), state.maxBots);
    } else {
        LUM_INFO("app.license", "no usable license on this PC: %s", state.reason.c_str());
    }
}

void AppContext::loadItems() {
    // The asset root wins when it has a real items.dat: it is the game's own
    // catalogue, 16k records, where the bundled fallback is a short list. Only
    // if neither is readable does the built-in catalogue get used, so an absent
    // game install degrades to fewer item names rather than to a crash.
    const std::string bundled = storage.path("data/items.dat");
    const std::string preferred = !assets.itemsPath.empty() ? assets.itemsPath : bundled;

    Status status = Error(ErrorCode::CONFIG_LOAD_FAILED, "no items.dat was found");
    if (storage.exists(preferred)) {
        status = items.loadFromFile(preferred);
        if (!status.isOk()) {
            LUM_WARN(kSubsystem, "items.dat could not be read (%s); trying the next source",
                     status.error().toString().c_str());
        }
    }
    if (!status.isOk() && preferred != bundled && storage.exists(bundled)) {
        // The configured install had a broken file; the bundled one is still
        // better than nothing, so it is tried before giving up.
        status = items.loadFromFile(bundled);
    }
    if (!items.loaded()) {
        items.loadBuiltIn();
    }
    assets.itemCount = items.loaded() ? items.size() : 0;

    LUM_INFO(kSubsystem, "item database ready: %zu item(s) from %s (v%u)", items.size(),
             items.source().c_str(), static_cast<unsigned>(items.version()));
}

void AppContext::refreshGameAssets() {
    // An explicit path is always honoured. Auto-detection only runs when
    // nothing is configured and the switch is on, so a user can either pin one
    // install or turn discovery off entirely.
    const std::string configured = config.getString("assets.game_asset_root", {});
    const bool autoDetect = config.getBool("assets.auto_detect", true);
    if (!configured.empty()) {
        assets = game::probeAssetRoot(configured);
    } else if (autoDetect) {
        assets = game::resolveAssetRoot();
    } else {
        assets = game::AssetProbe{};
    }

    // The downloaded sprite set (first-run, into the storage root's `cache`
    // directory) is preferred over anything auto-detected: it is the set the app
    // is shipped to use, and a user who also has a Growtopia install should still
    // get the curated files the downloader put there. items.dat is taken from the
    // cache too when it is present (the downloader/operator may ship it), but the
    // normal resolution still wins when it found one, because a real install's
    // items.dat is authoritative.
    const std::string cacheDir = storage.path("cache");
    if (!cacheDir.empty()) {
        const game::AssetProbe local = game::probeAssetRoot(cacheDir);
        if (local.hasAtlases()) {
            if (assets.itemsPath.empty()) {
                assets.itemsPath = local.itemsPath;
            }
            assets.atlasDir = local.atlasDir;
            assets.atlasCount = local.atlasCount;
            assets.root = local.root;
        }
    }

    if (assets.root.empty() && !configured.empty()) {
        // The configured path does not hold game data. Keep the path anyway so
        // the UI can name what was tried instead of silently falling back.
        assets.root = configured;
    }
    if (assets.root.empty()) {
        LUM_WARN(kSubsystem,
                 "no Growtopia install found: the world renderer will draw item id blocks "
                 "until assets.game_asset_root points at a directory with cache/items.dat");
    } else {
        LUM_INFO(kSubsystem, "game assets: root %s, items.dat %s, %zu atlas file(s) in %s",
                 assets.root.c_str(), assets.itemsPath.empty() ? "(none)" : assets.itemsPath.c_str(),
                 assets.atlasCount, assets.atlasDir.empty() ? "(none)" : assets.atlasDir.c_str());
    }
    loadItems();
}

} // namespace zephyr::core
