import SwiftUI

struct ProxyView: View {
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
                    if model.vault.proxies.isEmpty {
                        VStack(alignment: .leading, spacing: 6) {
                            Text("No proxies yet").font(.headline).foregroundStyle(model.palette.ink)
                            Text("Add a SOCKS5 proxy and assign it to a bot. Passwords stay in the encrypted vault.")
                                .font(.subheadline).foregroundStyle(model.palette.quiet)
                        }
                        .padding(.vertical, 6)
                    } else {
                        ForEach(model.vault.proxies) { proxy in
                            NavigationLink {
                                ProxyEditorView(proxy: proxy)
                            } label: {
                                ProxyRow(proxy: proxy)
                            }
                        }
                        .onDelete { offsets in
                            for index in offsets {
                                model.deleteProxy(id: model.vault.proxies[index].id)
                            }
                        }
                    }
                } header: {
                    Text(model.vault.proxies.isEmpty ? "SOCKS5" : "\(model.vault.proxies.count) proxy(ies) · swipe to delete")
                }
                .listRowBackground(model.palette.card)
            }
            .zephyrList(model.palette)
            .navigationTitle("Proxy")
            .navigationDestination(isPresented: $showNew) { ProxyEditorView(proxy: nil) }
            .toolbar {
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button { showNew = true } label: { Image(systemName: "plus") }
                        .accessibilityLabel("Add proxy")
                }
            }
        }
    }
}

private struct ProxyRow: View {
    let proxy: VaultData.Proxy
    @EnvironmentObject private var model: AppModel

    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(proxy.name)
                .font(.system(size: 16, weight: .semibold))
                .foregroundStyle(model.palette.ink)
                .lineLimit(1)
            Text("\(proxy.host):\(proxy.port)" + (proxy.username.isEmpty ? "" : "  ·  \(proxy.username)"))
                .font(.footnote)
                .foregroundStyle(model.palette.quiet)
                .lineLimit(1)
        }
        .padding(.vertical, 2)
    }
}

struct ProxyEditorView: View {
    @EnvironmentObject private var model: AppModel
    @Environment(\.dismiss) private var dismiss

    private let original: VaultData.Proxy?
    @State private var name: String
    @State private var host: String
    @State private var port: String
    @State private var username: String
    @State private var password: String
    @State private var errorMessage: String?
    @State private var testing = false
    @State private var testResult: String?
    @State private var confirmDelete = false

    init(proxy: VaultData.Proxy?) {
        original = proxy
        _name = State(initialValue: proxy?.name ?? "")
        _host = State(initialValue: proxy?.host ?? "")
        _port = State(initialValue: proxy.map { String($0.port) } ?? "1080")
        _username = State(initialValue: proxy?.username ?? "")
        _password = State(initialValue: proxy?.password ?? "")
    }

    var body: some View {
        Form {
            Section("Proxy") {
                TextField("Name", text: $name)
                TextField("Host", text: $host)
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
                    .keyboardType(.URL)
                TextField("Port", text: $port)
                    .keyboardType(.numberPad)
            }
            .listRowBackground(model.palette.card)

            Section("Authentication (optional)") {
                TextField("Username", text: $username)
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
                SecureField("Password", text: $password)
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
            }
            .listRowBackground(model.palette.card)

            Section {
                Button {
                    runTest()
                } label: {
                    HStack(spacing: 8) {
                        if testing { ProgressView() }
                        Text(testing ? "Testing…" : "Test connection")
                    }
                }
                .disabled(testing)
                if let testResult {
                    Text(testResult).font(.footnote).foregroundStyle(model.palette.quiet)
                }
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
                    Button("Delete proxy", role: .destructive) { confirmDelete = true }
                }
                .listRowBackground(model.palette.card)
            }
        }
        .zephyrList(model.palette)
        .navigationTitle(original == nil ? "New proxy" : "Edit proxy")
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            ToolbarItem(placement: .navigationBarTrailing) {
                Button("Save") { save() }
            }
        }
        .confirmationDialog("Delete this proxy?", isPresented: $confirmDelete, titleVisibility: .visible) {
            Button("Delete", role: .destructive) {
                if let original { model.deleteProxy(id: original.id) }
                dismiss()
            }
        }
    }

    private func parsedPort() -> Int? {
        Int(port.trimmingCharacters(in: .whitespacesAndNewlines))
    }

    private func runTest() {
        let targetHost = host.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !targetHost.isEmpty, let targetPort = parsedPort(), (1...65535).contains(targetPort) else {
            testResult = "Enter a host and a port in 1–65535 first."
            return
        }
        testing = true
        testResult = nil
        Task {
            let started = Date()
            let ok = await ProxyTester.test(host: targetHost, port: targetPort)
            let elapsed = Int(Date().timeIntervalSince(started) * 1000)
            testing = false
            testResult = ok ? "TCP reachable in \(elapsed) ms" : "No TCP answer within 5 s"
            model.appendLog("Proxy \(targetHost):\(targetPort) test: \(ok ? "reachable" : "unreachable")")
        }
    }

    private func save() {
        let trimmedName = name.trimmingCharacters(in: .whitespacesAndNewlines)
        let trimmedHost = host.trimmingCharacters(in: .whitespacesAndNewlines)
        let trimmedUser = username.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmedName.isEmpty else { errorMessage = "Give the proxy a name."; return }
        guard !trimmedHost.isEmpty else { errorMessage = "Enter the host."; return }
        guard !trimmedHost.contains(where: { $0.isWhitespace || $0 == "/" }) else {
            errorMessage = "The host cannot contain spaces or '/'."
            return
        }
        guard let portValue = parsedPort(), (1...65535).contains(portValue) else {
            errorMessage = "Port must be between 1 and 65535."
            return
        }
        if trimmedUser.isEmpty && !password.isEmpty {
            errorMessage = "Add a username or clear the password."
            return
        }
        var proxy = original ?? VaultData.Proxy(id: VaultStore.newID(), name: "", host: "",
                                                 port: 1080, username: "", password: "")
        proxy.name = trimmedName
        proxy.host = trimmedHost
        proxy.port = portValue
        proxy.username = trimmedUser
        proxy.password = password
        model.upsertProxy(proxy)
        dismiss()
    }
}
