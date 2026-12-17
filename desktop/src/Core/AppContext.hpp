#pragma once

// Dependency container.
//
// Managers never look up globals: they receive an AppContext that owns every
// shared service. The UI talks to the same context, which is what keeps the
// dependency direction one way (UI → managers → engine).

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include "Core/Config.hpp"
#include "Core/Error.hpp"
#include "Core/EventBus.hpp"
#include "Core/Features.hpp"
#include "Core/License.hpp"
#include "Core/Update.hpp"
#include "Core/Logger.hpp"
#include "Core/Runtime.hpp"
#include "Core/Storage.hpp"
#include "Core/TaskManager.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "Game/Render/AssetLocator.hpp"
#include "Network/HttpClient.hpp"

namespace zephyr::bot {
class BotManager;
}
namespace zephyr::scripting {
class LuaManager;
}

namespace zephyr::core {
class ClientIdentityUpdater;

struct AppContext {
    // Owned core services.
    Storage storage;
    Config config;
    EventBus events;
    Runtime runtime;
    TaskManager tasks;
    SecureStorage secrets;
    game::ItemDatabase items;
    FeatureFlags features;
    LicenseManager license;
    net::HttpClient http;
    // Declared after the services it borrows so the member order matches the
    // initialisation order.
    UpdateChecker updates{&tasks, &http, &events};
    std::shared_ptr<ClientIdentityUpdater> clientIdentity;

    // Managers, created during Application::startup.
    // `bots` is shared rather than uniquely owned so a queued bot action (a
    // background login) can hold a reference past the point the window closes:
    // the task pool is drained and joined before the context is destroyed, and
    // the shared pointer keeps the manager alive for that whole window.
    std::shared_ptr<bot::BotManager> bots;
    std::unique_ptr<scripting::LuaManager> scripts;

    explicit AppContext(std::string root = Storage::defaultRoot());

    /// Re-points storage (and everything derived from it) at a new root.
    /// Must run before the first read or write.
    void setStorageRoot(std::string root);

    /// The settings file: `config.json` beside the executable. It is always
    /// there (created on the first start, carrying an older profile's settings
    /// across when there is one), and it is read and written through this one
    /// accessor, so an edit in it is the one the app saves back. A directory
    /// that cannot be written falls back to `<root>/config/zephyr.json`.
    [[nodiscard]] std::string configPath() const;
    [[nodiscard]] std::string logPath() const;

    /// Wires the managers together. Called by Application.
    void createManagers();

    /// Set by Application so a command can advance the frame loop. Without a
    /// window there is nothing else driving it, and an asynchronous result
    /// (a bot login, an update check) only exists once the loop has run.
    using PumpFn = std::function<void(std::chrono::milliseconds)>;
    void setPump(PumpFn pump) { pump_ = std::move(pump); }
    /// Advances the frame loop. A no-op before Application sets the pump, which
    /// is the case in tests that drive the context directly.
    void pumpFor(std::chrono::milliseconds duration) const {
        if (pump_) {
            pump_(duration);
        }
    }

    /// Re-runs the asset root search and reloads items.dat from whatever it
    /// finds. Called at startup and whenever the setting changes, so the
    /// renderer and the item database always agree on which install is in use.
    void refreshGameAssets();

    /// Saves every persistent artefact (config, bots, proxy state).
    Status saveAll() const;

    /// Where the game's own files were found. Empty when nothing usable was
    /// located, which the UI reports rather than hiding.
    game::AssetProbe assets;
    PumpFn pump_;

    /// Verifies the license envelope held in SecureStorage and leaves the
    /// manager in whatever state that envelope deserves. Called once during
    /// startup so every entry point sees the same answer; performs no network
    /// I/O, because a machine with no license server must still start.
    void restoreLicense();

    /// Records that a heartbeat refused the license.
    ///
    /// On the context rather than on Application because the UI holds an
    /// AppContext and nothing else, and it has to be able to ask "is this app
    /// locked?" without reaching back through the frame loop.
    ///
    /// The format is `reason: message`, with the separator named here because
    /// the UI has to split it again and a bare ":" would be ambiguous against a
    /// message that contains one.
    static constexpr std::string_view kRefusalSeparator = ": ";

    void noteLicenseRefused(std::string reason);

    /// True when the application has begun shutting down and a queued background
    /// action (a bot login) should no longer fire. Set by Application as the
    /// first step of shutdown, read by the task-pool workers that run the
    /// bounded work the UI deferred to them.
    std::atomic<bool> shuttingDown{false};

    /// True when a heartbeat refused the license and the app has locked itself.
    [[nodiscard]] bool licenseRefused() const noexcept { return licenseRefused_.load(); }
    /// The server's own message, for the gate.
    [[nodiscard]] std::string licenseRefusalReason() const {
        // The mutex is genuinely written by the heartbeat task, so the const
        // cast here reflects that rather than papering over a missing lock.
        std::lock_guard lock(const_cast<std::mutex&>(licenseReasonMutex_));
        return licenseRefusalReason_;
    }

private:
    /// True once a heartbeat has refused; cleared when one is accepted again.
    std::atomic<bool> licenseRefused_{false};
    std::mutex licenseReasonMutex_;
    std::string licenseRefusalReason_;

private:
    void loadItems();
};

} // namespace zephyr::core
