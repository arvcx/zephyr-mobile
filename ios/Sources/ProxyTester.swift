import Foundation
import Network

/// A plain TCP reachability probe for a proxy endpoint (what the desktop
/// panel's TCP column and the Android Test button check first). It does not
/// speak SOCKS5; it only proves something accepts a connection at host:port.
enum ProxyTester {
    static func test(host: String, port: Int, timeout: TimeInterval = 5) async -> Bool {
        guard let nwPort = NWEndpoint.Port(rawValue: UInt16(clamping: port)) else { return false }
        return await withCheckedContinuation { (continuation: CheckedContinuation<Bool, Never>) in
            let connection = NWConnection(host: NWEndpoint.Host(host), port: nwPort, using: .tcp)
            let queue = DispatchQueue(label: "zephyr.proxy.test")
            var settled = false
            func finish(_ ok: Bool) {
                if settled { return }
                settled = true
                connection.cancel()
                continuation.resume(returning: ok)
            }
            connection.stateUpdateHandler = { state in
                switch state {
                case .ready:
                    finish(true)
                case .failed, .waiting, .cancelled:
                    finish(false)
                default:
                    break
                }
            }
            connection.start(queue: queue)
            queue.asyncAfter(deadline: .now() + timeout) { finish(false) }
        }
    }
}
