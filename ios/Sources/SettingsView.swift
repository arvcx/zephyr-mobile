import SwiftUI

struct SettingsView: View {
    @EnvironmentObject private var model: AppModel
    @State private var code = ""

    var body: some View {
        NavigationStack {
            Form {
                Section("Appearance") {
                    ForEach(ThemeName.allCases, id: \.self) { name in
                        Button {
                            model.setTheme(name)
                        } label: {
                            HStack(spacing: 10) {
                                Circle()
                                    .fill(Color(uiColor: Theme.palette(for: name).accent))
                                    .frame(width: 18, height: 18)
                                Text(name.rawValue).foregroundStyle(model.palette.ink)
                                Spacer()
                                if model.themeName == name {
                                    Image(systemName: "checkmark")
                                        .foregroundStyle(model.palette.accentTint)
                                }
                            }
                        }
                    }
                }
                .listRowBackground(model.palette.card)

                Section("License") {
                    if let license = model.vault.license {
                        LabeledContent("Status", value: "Active")
                        if let payload = model.licensePayload {
                            if let licensee = payload["licensee"] as? String, !licensee.isEmpty {
                                LabeledContent("Licensee", value: licensee)
                            }
                            if let edition = payload["edition"] as? String, !edition.isEmpty {
                                LabeledContent("Edition", value: edition)
                            }
                            if let maxBots = payload["max_bots"] as? NSNumber, maxBots.intValue > 0 {
                                LabeledContent("Max bots", value: "\(maxBots.intValue)")
                            }
                            if let expires = payload["expires_at"] as? NSNumber, expires.intValue > 0 {
                                LabeledContent("Expires", value: Date(timeIntervalSince1970: TimeInterval(expires.intValue))
                                    .formatted(date: .abbreviated, time: .omitted))
                            }
                        }
                        Text("Code: \(license.code)")
                            .font(.caption)
                            .foregroundStyle(model.palette.quiet)
                        Button("Sign out", role: .destructive) { model.signOutLicense() }
                    } else {
                        TextField("License code", text: $code)
                            .textInputAutocapitalization(.never)
                            .autocorrectionDisabled()
                        Button {
                            Task { await model.activateLicense(code: code) }
                        } label: {
                            HStack(spacing: 8) {
                                if model.licenseBusy { ProgressView() }
                                Text(model.licenseBusy ? "Activating…" : "Activate")
                            }
                        }
                        .disabled(model.licenseBusy || code.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                    }
                    if let notice = model.licenseNotice {
                        Text(notice).font(.footnote).foregroundStyle(model.palette.quiet)
                    }
                }
                .listRowBackground(model.palette.card)

                Section("About") {
                    LabeledContent("Version", value: appVersion)
                    LabeledContent("Bots", value: "\(model.vault.bots.count)")
                    LabeledContent("Proxies", value: "\(model.vault.proxies.count)")
                    LabeledContent("Catalogue", value: "\(ItemCatalog.shared.items.count) items")
                }
                .listRowBackground(model.palette.card)
            }
            .zephyrList(model.palette)
            .navigationTitle("Settings")
        }
    }

    private var appVersion: String {
        let short = Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "1.0"
        let build = Bundle.main.object(forInfoDictionaryKey: "CFBundleVersion") as? String ?? "1"
        return "\(short) (\(build))"
    }
}
