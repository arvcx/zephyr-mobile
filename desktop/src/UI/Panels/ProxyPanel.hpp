#pragma once

// Proxy panel: SOCKS5 outbound pool (PRD2 §7.6).
//
// This replaced the old listener/MITM/hosts tab entirely. The app does not run
// a local proxy any more; it *uses* upstream SOCKS5 proxies, one per bot, and
// this page is where that pool is managed, checked and assigned.
//
// What the page shows, and why each column exists:
//   * Password -- the stored secret for the entry, read from SecureStorage (once
//             per entry, not per frame). It is never in the pool file.
//   * Region -- from an on-demand geo lookup, cached in the pool file. Third
//             party data, so never refreshed on a timer.
//   * Socks5 -- did the SOCKS5 handshake answer. "Is the proxy alive."
//   * HTTP  -- did an HTTPS request through the proxy actually return.
//   * UDP   -- did it grant a UDP ASSOCIATE. A proxy can pass TCP and fail this,
//             and a proxy that fails it cannot carry Growtopia at all, so it is
//             tagged "No UDP" and cannot be assigned.
//   * GT    -- on-demand ENet reachability to the game server through the relay.
//   * Latency, Count (bots using it), Last check.

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <imgui.h>

#include "Bot/ProxyHealth.hpp"
#include "Bot/ProxyPool.hpp"
#include "Bot/BotManager.hpp"
#include "UI/PanelContext.hpp"

namespace zephyr::ui {

class ProxyPanel {
public:
    void draw(PanelContext& context, ImTextureID flags);

private:
    void drawTable(core::AppContext& app, ImTextureID flags);
    void drawPoolSettings(core::AppContext& app);
    void drawAdd(core::AppContext& app);

    /// Imports host:port[:user[:password]] lines, stores the passwords and saves
    /// the pool. `message` is one sentence for the modal or the toast; returns
    /// false when the parse itself failed.
    bool importPoolText(core::AppContext& app, const std::string& text, std::string& message);
    /// Imports the .txt files the UI manager routed to this page this frame.
    void importDroppedFiles(PanelContext& context);
    /// The elevated-Release fallback for a drop (Windows blocks Explorer drops
    /// across integrity levels), and a discoverable alternative in Debug.
    void importFileDialog(core::AppContext& app);

    /// Starts a worker check; fast mode checks SOCKS5/UDP association only.
    /// Full mode also opens a diagnostic game session, so it
    /// must not run on the frame thread.
    void startGtProbe(core::AppContext& app, const bot::ProxyEntry& entry, const std::string& password, bool fast = true);

    /// Records a finished `checkProxy` outcome and, when the web legs passed,
    /// runs the ENet ServerHello leg. Runs on a worker thread (single test or
    /// bulk Test All); the pool and probe writes it makes are mutex-guarded.
    void finishGtProbe(bot::BotManager& manager, const bot::ProxyEntry& entry,
                       const bot::ProxyCheckOutcome& health, const std::string& password);

    /// Kicks off the geo lookup for one entry. Async: it resolves a name and
    /// makes an HTTPS request, so it must not run on the frame thread. The
    /// result goes into the pool and is saved by the frame that notices it.
    void startCountryLookup(core::AppContext& app, const bot::ProxyEntry& entry);

    /// Runs the lookup for every entry that does not have a country yet. Entries
    /// already looked up are left alone: the value cannot change, and each
    /// lookup ships the address to a third party.
    void lookupMissingCountries(core::AppContext& app);

    /// Removes every checked entry matching one bulk rule (dead, or
    /// shadowbanned) and saves. Never removes an unprobed entry: unknown is
    /// not dead. Bots keep their setProxy config; their next connect fails
    /// closed (F-24), visible on the Session card.
    void removeMatching(core::AppContext& app, bool shadowbanned);

    /// The stored password for an entry, loaded from SecureStorage on first use
    /// and cached. Reading the OS keyring once per row per frame is a keyring
    /// read per frame, and the value cannot change except through this page.
    [[nodiscard]] std::string passwordFor(core::AppContext& app, const bot::ProxyEntry& entry);

    // Add / import scratch state.
    std::string newHost_;
    std::string quickEntry_;
    std::string newPort_;
    std::string newUser_;
    std::string newPassword_;
    bool showImport_ = false;
    std::string importMessage_;

    /// credential key -> password. Cleared when an entry is added or imported,
    /// because a new password for the same key must not be shadowed by the old.
    std::unordered_map<std::string, std::string> passwords_;
    /// Pool filter and password reveal. The password column shows a placeholder
    /// by default: a proxy password on screen is a credential a screenshot keeps.
    std::string poolFilter_;
    bool showPasswords_ = false;
    /// Set once the panel has read its settings from the configuration file.
    bool settingsSeeded_ = false;
    /// Remove is destructive and asks first. The pending entry is kept by key so
    /// the dialog can name it and the pool can find it after a re-import.
    bool confirmRemoveOpen_ = false;
    bool removeSelectedRequested_ = false;
    std::unordered_set<std::string> selectedProxies_;
    std::vector<bot::ProxyEntry> pendingRemove_;

    // Per-row probe state, keyed by host:port. A vector so the panel does not
    // grow a map it would have to prune; the pool is small.
    struct RowProbe {
        std::string key;
        bool pending = false;
        bool done = false;
        bool reachable = false;
        std::string detail;
    };
    std::vector<RowProbe> probes_;
    mutable std::mutex probeMutex_;

    /// host:port of the entries whose country lookup is still running, plus why
    /// the last one failed. Kept apart from `probes_` because the two are
    /// different questions with different progress.
    std::vector<std::string> geoPending_;
    mutable std::mutex geoMutex_;
    std::atomic<bool> geoDirty_{false};
    std::atomic<int> geoFailed_{0};
    std::string geoMessage_;

    /// Runs the full GT probe for every entry that is not already testing.
    /// One press, same ceiling as pressing Test in every row.
    void testAll(core::AppContext& app, bool fast = true);
    void finishQuickProbe(bot::BotManager& manager, const bot::ProxyEntry& entry,
                          const bot::ProxyCheckOutcome& health, const std::string& password);
    /// True while this entry's probe is still running.
    [[nodiscard]] bool isTesting(const std::string& key) const;
    /// How many entries are currently testing (Test All's disabled state).
    [[nodiscard]] size_t testingCount() const;
    [[nodiscard]] RowProbe* probeFor(const std::string& key);
    void setProbe(const std::string& key, bool pending, bool done, bool reachable,
                  const std::string& detail);
    [[nodiscard]] bool geoInFlight(const std::string& key) const;
};

} // namespace zephyr::ui
