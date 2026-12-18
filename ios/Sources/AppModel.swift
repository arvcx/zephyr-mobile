import Foundation
import SwiftUI

extension VaultData.Bot: Identifiable {}
extension VaultData.Proxy: Identifiable {}

struct LogEntry: Identifiable {
    let id = UUID()
    let date: Date
    let level: String
    let message: String
}

/// The app's single source of truth: the encrypted vault, the active theme and
/// the in-memory event log. Every view observes this object; every mutation
/// goes through it and is written back to VaultStore immediately.
final class AppModel: ObservableObject {
    @Published var vault = VaultData()
    @Published var log: [LogEntry] = []
    @Published var themeName: ThemeName = .dark
    @Published var vaultError: String?
    @Published var licenseBusy = false
    @Published var licenseNotice: String?

    private let store = VaultStore.shared
    private let themeKey = "zephyr.ios.theme"

    init() {
        if let saved = UserDefaults.standard.string(forKey: themeKey),
           let parsed = ThemeName(rawValue: saved) {
            themeName = parsed
        }
        do {
            vault = try store.load()
        } catch {
            vaultError = error.localizedDescription
        }
        appendLog("Vault loaded · \(vault.bots.count) bot(s), \(vault.proxies.count) proxy(ies)")
    }

    var palette: Palette { Theme.palette(for: themeName) }

    /// The decoded license payload, when a license is stored and readable.
    var licensePayload: [String: Any]? {
        guard let license = vault.license else { return nil }
        return LicenseService.payload(license.envelope)
    }

    func setTheme(_ name: ThemeName) {
        themeName = name
        UserDefaults.standard.set(name.rawValue, forKey: themeKey)
        appendLog("Theme set to \(name.rawValue)")
    }

    func appendLog(_ message: String, level: String = "INFO") {
        log.append(LogEntry(date: Date(), level: level, message: message))
        if log.count > 500 {
            log.removeFirst(log.count - 500)
        }
    }

    func clearLog() {
        log.removeAll()
    }

    private func persist() {
        do {
            try store.save(vault)
            vaultError = nil
        } catch {
            vaultError = error.localizedDescription
            appendLog("Vault save failed: \(error.localizedDescription)", level: "ERROR")
        }
    }

    func upsertBot(_ bot: VaultData.Bot) {
        if let index = vault.bots.firstIndex(where: { $0.id == bot.id }) {
            vault.bots[index] = bot
            appendLog("Updated bot '\(bot.name)'")
        } else {
            vault.bots.append(bot)
            appendLog("Added bot '\(bot.name)'")
        }
        persist()
    }

    func deleteBot(id: String) {
        guard let index = vault.bots.firstIndex(where: { $0.id == id }) else { return }
        let name = vault.bots[index].name
        vault.bots.remove(at: index)
        appendLog("Removed bot '\(name)'")
        persist()
    }

    func upsertProxy(_ proxy: VaultData.Proxy) {
        if let index = vault.proxies.firstIndex(where: { $0.id == proxy.id }) {
            vault.proxies[index] = proxy
            appendLog("Updated proxy '\(proxy.name)'")
        } else {
            vault.proxies.append(proxy)
            appendLog("Added proxy '\(proxy.name)'")
        }
        persist()
    }

    func deleteProxy(id: String) {
        guard let index = vault.proxies.firstIndex(where: { $0.id == id }) else { return }
        let name = vault.proxies[index].name
        vault.proxies.remove(at: index)
        // A bot that pointed at this proxy falls back to direct; leaving the
        // dangling id would fail the vault's own validation on the next save.
        for botIndex in vault.bots.indices where vault.bots[botIndex].proxyId == id {
            vault.bots[botIndex].proxyId = nil
        }
        appendLog("Removed proxy '\(name)'")
        persist()
    }

    @MainActor
    func activateLicense(code: String) async {
        licenseBusy = true
        licenseNotice = nil
        defer { licenseBusy = false }
        do {
            let reply = try await LicenseService.activate(code: code)
            vault.license = VaultData.License(code: code.trimmingCharacters(in: .whitespacesAndNewlines),
                                              serverUrl: LicenseService.defaultServer,
                                              envelope: reply.envelope)
            persist()
            let who = reply.licensee.isEmpty ? "license" : reply.licensee
            licenseNotice = reply.edition.isEmpty ? "Activated: \(who)" : "Activated: \(who) · \(reply.edition)"
            appendLog("License activated for \(who)")
        } catch {
            licenseNotice = "Activation failed: \(error.localizedDescription)"
            appendLog("License activation failed: \(error.localizedDescription)", level: "WARN")
        }
    }

    func signOutLicense() {
        vault.license = nil
        licenseNotice = nil
        appendLog("Signed out; license removed from this device")
        persist()
    }
}
