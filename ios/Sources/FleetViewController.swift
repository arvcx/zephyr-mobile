import UIKit

/// Bots and fleet list. Reads the encrypted vault; login and automation are
/// not connected on iOS yet, and the page says so rather than pretending.
final class BotsViewController: PageViewController {
    override init(palette: Palette) { super.init(palette: palette) }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        setTitle("Bots", subtitle: "Manage your fleet")
        let card = card()
        card.addArrangedSubview(label("Fleet storage", size: 18, color: palette.foreground, bold: true))
        do {
            let data = try VaultStore.shared.load()
            card.addArrangedSubview(label(data.bots.isEmpty
                ? "No bots saved on this device."
                : "\(data.bots.count) bot(s) saved. Login and automation are being ported to iOS.",
                size: 14, color: palette.muted))
        } catch {
            card.addArrangedSubview(label("Saved fleet data could not be opened: \(error.localizedDescription)", size: 14, color: palette.muted))
        }
        stack.addArrangedSubview(card)
    }
}

/// SOCKS5 proxy list, encrypted on device. Testing is not connected on iOS yet.
final class ProxyViewController: PageViewController {
    override init(palette: Palette) { super.init(palette: palette) }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        setTitle("Proxy", subtitle: "SOCKS5 connections")
        let card = card()
        card.addArrangedSubview(label("Proxy manager", size: 18, color: palette.foreground, bold: true))
        do {
            let data = try VaultStore.shared.load()
            card.addArrangedSubview(label(data.proxies.isEmpty
                ? "No proxies saved on this device."
                : "\(data.proxies.count) proxy entry(ies) saved. Testing and assignment are being ported to iOS.",
                size: 14, color: palette.muted))
        } catch {
            card.addArrangedSubview(label("Saved proxy data could not be opened.", size: 14, color: palette.muted))
        }
        stack.addArrangedSubview(card)
    }
}

/// Item database search. The bundled catalogue is a desktop asset; iOS states
/// the gap instead of showing an empty result list.
final class DatabaseViewController: PageViewController {
    override init(palette: Palette) { super.init(palette: palette) }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        setTitle("Database", subtitle: "Items and game data")
        let card = card()
        card.addArrangedSubview(label("Item catalogue", size: 18, color: palette.foreground, bold: true))
        card.addArrangedSubview(label("The item database ships with the desktop client. Bundling and searching it on iOS is part of the port; no catalogue is connected here yet.", size: 14, color: palette.muted))
        stack.addArrangedSubview(card)
    }
}
