import SwiftUI

struct BotsView: View {
    @EnvironmentObject private var model: AppModel
    @State private var showNew = false

    var body: some View {
        NavigationStack {
            List {
                if let error = model.vaultError {
                    Section {
                        Label(error, systemImage: "exclamationmark.triangle.fill")
                            .font(.footnote)
                            .foregroundStyle(.red)
                    }
                    .listRowBackground(model.palette.card)
                }
                Section {
                    if model.vault.bots.isEmpty {
                        VStack(alignment: .leading, spacing: 6) {
                            Text("No bots yet").font(.headline).foregroundStyle(model.palette.ink)
                            Text("Tap + to add your first account. Credentials stay in the encrypted vault on this device.")
                                .font(.subheadline).foregroundStyle(model.palette.quiet)
                        }
                        .padding(.vertical, 6)
                    } else {
                        ForEach(model.vault.bots) { bot in
                            NavigationLink {
                                BotEditorView(bot: bot)
                            } label: {
                                BotRow(bot: bot, proxyName: proxyName(for: bot))
                            }
                        }
                        .onDelete { offsets in
                            for index in offsets {
                                model.deleteBot(id: model.vault.bots[index].id)
                            }
                        }
                    }
                } header: {
                    Text(model.vault.bots.isEmpty ? "Fleet" : "\(model.vault.bots.count) bot(s) · swipe to delete")
                }
                .listRowBackground(model.palette.card)
            }
            .zephyrList(model.palette)
            .navigationTitle("Bots")
            .navigationDestination(isPresented: $showNew) { BotEditorView(bot: nil) }
            .toolbar {
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button { showNew = true } label: { Image(systemName: "plus") }
                        .accessibilityLabel("Add bot")
                }
            }
        }
    }

    private func proxyName(for bot: VaultData.Bot) -> String? {
        guard let id = bot.proxyId else { return nil }
        return model.vault.proxies.first(where: { $0.id == id })?.name
    }
}

private struct BotRow: View {
    let bot: VaultData.Bot
    let proxyName: String?
    @EnvironmentObject private var model: AppModel

    var body: some View {
        HStack(spacing: 12) {
            ZStack {
                Circle().fill(model.palette.accentTint.opacity(0.18))
                Text(bot.loginType == "growid" ? "G" : "T")
                    .font(.system(size: 15, weight: .semibold))
                    .foregroundStyle(model.palette.accentTint)
            }
            .frame(width: 38, height: 38)
            VStack(alignment: .leading, spacing: 2) {
                Text(bot.name)
                    .font(.system(size: 16, weight: .semibold))
                    .foregroundStyle(model.palette.ink)
                    .lineLimit(1)
                Text(subtitle)
                    .font(.footnote)
                    .foregroundStyle(model.palette.quiet)
                    .lineLimit(1)
            }
        }
        .padding(.vertical, 2)
    }

    private var subtitle: String {
        var parts: [String] = [bot.loginType == "growid" ? "GrowID" : "ltoken", proxyName ?? "Direct"]
        if bot.autoCollect { parts.append("Auto Collect \(bot.collectRange)") }
        return parts.joined(separator: "  ·  ")
    }
}

struct BotEditorView: View {
    @EnvironmentObject private var model: AppModel
    @Environment(\.dismiss) private var dismiss

    private let original: VaultData.Bot?
    @State private var name: String
    @State private var loginType: String
    @State private var loginId: String
    @State private var secret: String
    @State private var proxyId: String?
    @State private var autoCollect: Bool
    @State private var collectRange: Int
    @State private var ignoreGems: Bool
    @State private var ignoreEssences: Bool
    @State private var showSecret = false
    @State private var errorMessage: String?
    @State private var confirmDelete = false

    init(bot: VaultData.Bot?) {
        original = bot
        _name = State(initialValue: bot?.name ?? "")
        _loginType = State(initialValue: bot?.loginType ?? "growid")
        _loginId = State(initialValue: bot?.loginId ?? "")
        _secret = State(initialValue: bot?.secret ?? "")
        _proxyId = State(initialValue: bot?.proxyId)
        _autoCollect = State(initialValue: bot?.autoCollect ?? false)
        _collectRange = State(initialValue: bot?.collectRange ?? 5)
        _ignoreGems = State(initialValue: bot?.ignoreGems ?? false)
        _ignoreEssences = State(initialValue: bot?.ignoreEssences ?? false)
    }

    var body: some View {
        Form {
            Section("Identity") {
                TextField("Name", text: $name)
                Picker("Login type", selection: $loginType) {
                    Text("GrowID").tag("growid")
                    Text("ltoken").tag("ltoken")
                }
                .pickerStyle(.segmented)
            }
            .listRowBackground(model.palette.card)

            Section("Credentials") {
                if loginType == "growid" {
                    TextField("Grow ID", text: $loginId)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                }
                HStack {
                    Group {
                        if showSecret {
                            TextField(loginType == "growid" ? "Password" : "ltoken", text: $secret)
                        } else {
                            SecureField(loginType == "growid" ? "Password" : "ltoken", text: $secret)
                        }
                    }
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
                    Button(showSecret ? "Hide" : "Show") { showSecret.toggle() }
                        .font(.footnote.weight(.semibold))
                        .buttonStyle(.borderless)
                }
            }
            .listRowBackground(model.palette.card)

            Section("Proxy") {
                Picker("Route", selection: $proxyId) {
                    Text("Direct").tag(String?.none)
                    ForEach(model.vault.proxies) { proxy in
                        Text(proxy.name).tag(String?.some(proxy.id))
                    }
                }
            }
            .listRowBackground(model.palette.card)

            Section("Auto Collect") {
                Toggle("Auto Collect", isOn: $autoCollect)
                Stepper("Range: \(collectRange)", value: $collectRange, in: 1...25)
                Toggle("Ignore gems", isOn: $ignoreGems)
                Toggle("Ignore essences", isOn: $ignoreEssences)
            }
            .listRowBackground(model.palette.card)

            if let errorMessage {
                Section {
                    Text(errorMessage).font(.footnote).foregroundStyle(.red)
                }
                .listRowBackground(model.palette.card)
            }
            if original != nil {
                Section {
                    Button("Delete bot", role: .destructive) { confirmDelete = true }
                }
                .listRowBackground(model.palette.card)
            }
        }
        .zephyrList(model.palette)
        .navigationTitle(original == nil ? "New bot" : "Edit bot")
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            ToolbarItem(placement: .navigationBarTrailing) {
                Button("Save") { save() }
            }
        }
        .confirmationDialog("Delete this bot?", isPresented: $confirmDelete, titleVisibility: .visible) {
            Button("Delete", role: .destructive) {
                if let original { model.deleteBot(id: original.id) }
                dismiss()
            }
        }
    }

    private func save() {
        let trimmedName = name.trimmingCharacters(in: .whitespacesAndNewlines)
        let trimmedLogin = loginId.trimmingCharacters(in: .whitespacesAndNewlines)
        let trimmedSecret = secret.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmedName.isEmpty { errorMessage = "Give the bot a name."; return }
        if loginType == "growid" && trimmedLogin.isEmpty { errorMessage = "Enter the Grow ID."; return }
        if trimmedSecret.isEmpty {
            errorMessage = loginType == "growid" ? "Enter the password." : "Paste the ltoken."
            return
        }
        var bot = original ?? VaultData.Bot(id: VaultStore.newID(), name: "", loginType: "growid",
                                             loginId: "", secret: "")
        bot.name = trimmedName
        bot.loginType = loginType
        bot.loginId = trimmedLogin
        bot.secret = trimmedSecret
        bot.proxyId = proxyId
        bot.autoCollect = autoCollect
        bot.collectRange = collectRange
        bot.ignoreGems = ignoreGems
        bot.ignoreEssences = ignoreEssences
        model.upsertBot(bot)
        dismiss()
    }
}
