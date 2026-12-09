import Foundation
import Crypto
import Security

/// App-private, Keychain-backed vault for the iOS front end. Mirrors
/// android/app/src/main/java/com/zephyr/mobile/VaultStore.kt: the fleet is
/// encrypted with an AES-GCM key held in the Keychain (ThisDeviceOnly,
/// after-first-unlock), written atomically, and a missing or corrupt key never
/// overwrites existing data.
struct VaultData: Codable, Equatable {
    struct Bot: Codable, Equatable {
        var id: String
        var name: String
        var loginType: String
        var loginId: String
        var secret: String
        var proxyId: String?
        var rid: String = ""
        var mac: String = ""
        var wk: String = ""
        var autoCollect: Bool = false
        var collectRange: Int = 5
        var ignoreGems: Bool = false
        var ignoreEssences: Bool = false
        var collectBlacklist: [Int] = []
    }
    struct Proxy: Codable, Equatable {
        var id: String
        var name: String
        var host: String
        var port: Int
        var username: String
        var password: String
    }
    struct License: Codable, Equatable {
        var code: String
        var serverUrl: String
        var envelope: String
    }
    var bots: [Bot] = []
    var proxies: [Proxy] = []
    var license: License?
}

enum VaultError: Error, LocalizedError {
    case keyUnavailable
    case corrupt
    case tooLarge

    var errorDescription: String? {
        switch self {
        case .keyUnavailable: return "Vault key is unavailable"
        case .corrupt: return "Vault data could not be read"
        case .tooLarge: return "Fleet data is too large"
        }
    }
}

final class VaultStore {
    static let shared = VaultStore()
    private let filename = "fleet.v1"
    private let keyAlias = "zephyr.fleet.v1.ios"
    private let magic: [UInt8] = [0x5a, 0x46, 0x4c, 0x01]
    private let nonceLength = 12
    private let tagLength = 16

    private var fileURL: URL {
        let base = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        return base.appendingPathComponent(filename)
    }

    // MARK: - Key

    private func keyQuery() -> [String: Any] {
        [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrAccount as String: keyAlias,
            kSecAttrAccessible as String: kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly,
            kSecReturnData as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne,
        ]
    }

    private func readKey() -> SymmetricKey? {
        var item: CFTypeRef?
        let status = SecItemCopyMatching(keyQuery() as CFDictionary, &item)
        guard status == errSecSuccess, let data = item as? Data, data.count == 32 else { return nil }
        return SymmetricKey(data: data)
    }

    private func loadKey() throws -> SymmetricKey {
        if let existing = readKey() { return existing }
        var status = SecItemCopyMatching(keyQuery() as CFDictionary, &nil)
        // errSecSuccess with no data means a corrupt record; treat as unavailable.
        guard status == errSecItemNotFound else { throw VaultError.keyUnavailable }
        let key = SymmetricKey(size: .bits256)
        let keyData = key.withUnsafeBytes { Data($0) }
        var add = keyQuery()
        add[kSecValueData as String] = keyData
        status = SecItemAdd(add as CFDictionary, nil)
        guard status == errSecSuccess else {
            if status == errSecDuplicateItem, let existing = readKey() { return existing }
            throw VaultError.keyUnavailable
        }
        return key
    }

    // MARK: - Load / save

    func load() throws -> VaultData {
        guard FileManager.default.fileExists(atPath: fileURL.path) else { return VaultData() }
        let data: Data
        do { data = try Data(contentsOf: fileURL) } catch { throw VaultError.corrupt }
        guard data.count > magic.count + nonceLength + tagLength,
              Array(data.prefix(magic.count)) == magic else { throw VaultError.corrupt }
        let nonceBytes = data.subdata(in: magic.count..<(magic.count + nonceLength))
        let sealed = data.subdata(in: (magic.count + nonceLength)..<data.count)
        let key = try loadKey()
        let plain: Data
        do {
            let box = try AES.GCM.SealedBox(nonce: AES.GCM.Nonce(data: nonceBytes),
                                            ciphertext: sealed.dropLast(tagLength),
                                            tag: AES.GCM.Tag(sealed.suffix(tagLength)))
            plain = try AES.GCM.open(box, using: key)
        } catch { throw VaultError.corrupt }
        let decoder = JSONDecoder()
        guard let decoded = try? decoder.decode(VaultData.self, from: plain) else { throw VaultError.corrupt }
        try VaultStore.validate(decoded)
        return decoded
    }

    func save(_ data: VaultData) throws {
        try VaultStore.validate(data)
        let encoder = JSONEncoder()
        let plain = try encoder.encode(data)
        guard plain.count <= 1024 * 1024 - 32 else { throw VaultError.tooLarge }
        let key = try loadKey()
        let sealed = try AES.GCM.seal(plain, using: key)
        var output = Data(magic)
        output.append(sealed.nonce)
        output.append(sealed.ciphertext + sealed.tag)
        try output.write(to: fileURL, options: [.atomic, .completeProtection])
    }

    static func validate(_ data: VaultData) throws {
        guard data.bots.count <= 1000, data.proxies.count <= 1000 else { throw VaultError.corrupt }
        let botIDs = Set(data.bots.map { $0.id })
        guard botIDs.count == data.bots.count else { throw VaultError.corrupt }
        let proxyIDs = Set(data.proxies.map { $0.id })
        guard proxyIDs.count == data.proxies.count else { throw VaultError.corrupt }
        if let license = data.license {
            guard !license.code.trimmingCharacters(in: .whitespaces).isEmpty, license.code.count <= 256,
                  license.serverUrl.hasPrefix("https://"), license.serverUrl.count <= 2048,
                  !license.envelope.trimmingCharacters(in: .whitespaces).isEmpty,
                  license.envelope.count <= 131072 else { throw VaultError.corrupt }
        }
        for proxy in data.proxies {
            guard !proxy.id.trimmingCharacters(in: .whitespaces).isEmpty,
                  !proxy.name.trimmingCharacters(in: .whitespaces).isEmpty, proxy.name.count <= 128,
                  !proxy.host.trimmingCharacters(in: .whitespaces).isEmpty, proxy.host.count <= 253,
                  !proxy.host.contains(where: { $0.isWhitespace || $0 == "/" }),
                  (1...65535).contains(proxy.port),
                  proxy.username.utf8.count <= 255, proxy.password.utf8.count <= 255,
                  !proxy.username.isEmpty || proxy.password.isEmpty else { throw VaultError.corrupt }
        }
        for bot in data.bots {
            guard !bot.id.trimmingCharacters(in: .whitespaces).isEmpty,
                  !bot.name.trimmingCharacters(in: .whitespaces).isEmpty, bot.name.count <= 128,
                  bot.loginType == "growid" || bot.loginType == "ltoken",
                  bot.loginType != "growid" || !bot.loginId.trimmingCharacters(in: .whitespaces).isEmpty,
                  !bot.secret.trimmingCharacters(in: .whitespaces).isEmpty, bot.secret.count <= 8192,
                  bot.proxyId == nil || proxyIDs.contains(bot.proxyId!),
                  bot.collectBlacklist.count <= 256,
                  bot.collectBlacklist.allSatisfy({ (1...65535).contains($0) }),
                  Set(bot.collectBlacklist).count == bot.collectBlacklist.count,
                  (1...25).contains(bot.collectRange) else { throw VaultError.corrupt }
            let identity = [bot.rid, bot.mac, bot.wk]
            guard identity.allSatisfy({ $0.isEmpty }) || identity.allSatisfy({ !$0.isEmpty }),
                  bot.rid.count <= 64, bot.mac.count <= 32, bot.wk.count <= 128 else {
                throw VaultError.corrupt
            }
        }
    }

    static func newID() -> String { UUID().uuidString }
}
