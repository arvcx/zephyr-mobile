import CryptoKit
import Foundation
import Security

/// License activation against the existing license server, plus the stable
/// machine id the activation is bound to. Mirrors the desktop/Android rules:
/// machine id is a salted SHA-256 of one device signal, truncated to 32 hex
/// characters, so the raw signal never leaves the process.
enum LicenseService {
    static let defaultServer = "http://13.55.183.221"

    struct Activation {
        let envelope: String
        let licensee: String
        let edition: String
        let maxBots: Int
        let expiresAt: Int
    }

    enum Failure: Error, LocalizedError {
        case message(String)

        var errorDescription: String? {
            switch self {
            case .message(let text): return text
            }
        }
    }

    static var clientVersion: String {
        (Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String) ?? "1.0.0"
    }

    static func machineId() -> String {
        let material = "ios.vendor_id=\(vendorIdentifier());|sylphie.machineid.v1"
        let digest = SHA256.hash(data: Data(material.utf8))
            .map { String(format: "%02x", $0) }
            .joined()
        return String(digest.prefix(32))
    }

    static func activate(code: String, server: String = defaultServer) async throws -> Activation {
        let trimmed = code.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let url = URL(string: server + "/v1/activate?discord_approval=request") else {
            throw Failure.message("Invalid license server URL")
        }
        var request = URLRequest(url: url)
        request.httpMethod = "POST"
        request.timeoutInterval = 30
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        request.setValue("Zephyr-iOS/\(clientVersion)", forHTTPHeaderField: "User-Agent")
        let body: [String: Any] = [
            "code": trimmed,
            "machine_id": machineId(),
            "client": clientVersion,
        ]
        request.httpBody = try JSONSerialization.data(withJSONObject: body)

        let data: Data
        let response: URLResponse
        do {
            (data, response) = try await URLSession.shared.data(for: request)
        } catch {
            throw Failure.message("could not reach the license server")
        }
        let status = (response as? HTTPURLResponse)?.statusCode ?? 0
        guard let root = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else {
            throw Failure.message("license server sent a malformed reply (HTTP \(status))")
        }
        let ok = (root["ok"] as? Bool) ?? false
        if !ok || status >= 400 {
            let message = (root["message"] as? String) ?? "the license server refused this code"
            let reason = (root["reason"] as? String) ?? ""
            throw Failure.message(reason.isEmpty ? message : "\(message) (\(reason))")
        }
        guard let envelope = root["envelope"] as? [String: Any],
              let envelopeData = try? JSONSerialization.data(withJSONObject: envelope),
              let envelopeText = String(data: envelopeData, encoding: .utf8) else {
            throw Failure.message("license server sent no envelope")
        }
        let license = root["license"] as? [String: Any] ?? [:]
        return Activation(envelope: envelopeText,
                          licensee: license["licensee"] as? String ?? "",
                          edition: license["edition"] as? String ?? "",
                          maxBots: (license["max_bots"] as? NSNumber)?.intValue ?? 0,
                          expiresAt: (license["expires_at"] as? NSNumber)?.intValue ?? 0)
    }

    /// The decoded `payload` object inside a stored envelope, for display only.
    static func payload(_ envelope: String) -> [String: Any]? {
        guard let data = envelope.data(using: .utf8),
              let root = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
              let payloadText = root["payload"] as? String,
              let payloadData = Data(base64Encoded: payloadText),
              let payload = (try? JSONSerialization.jsonObject(with: payloadData)) as? [String: Any] else {
            return nil
        }
        return payload
    }

    /// A random UUID kept in the Keychain for this device+app. It stands in for
    /// the Android scoped id: stable across launches and reinstalls, gone only
    /// when the app is removed from the device.
    private static func vendorIdentifier() -> String {
        let account = "zephyr.ios.machine.v1"
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrAccount as String: account,
            kSecAttrAccessible as String: kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly,
            kSecReturnData as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne,
        ]
        var item: CFTypeRef?
        if SecItemCopyMatching(query as CFDictionary, &item) == errSecSuccess,
           let data = item as? Data,
           let text = String(data: data, encoding: .utf8),
           !text.isEmpty {
            return text
        }
        let generated = UUID().uuidString.lowercased()
        var add = query
        add[kSecValueData as String] = Data(generated.utf8)
        SecItemAdd(add as CFDictionary, nil)
        return generated
    }
}
