import UIKit

/// Eight navigation destinations, matching the desktop page list in
/// android/app/src/main/java/com/zephyr/mobile/MainActivity.kt and the
/// desktop top navigation. Order and titles are the parity contract.
enum Page: Int, CaseIterable {
    case bots, list, executor, console, world, proxy, database, settings

    var title: String {
        switch self {
        case .bots: return "Bots"
        case .list: return "List"
        case .executor: return "Executor"
        case .console: return "Console"
        case .world: return "World"
        case .proxy: return "Proxy"
        case .database: return "Database"
        case .settings: return "Settings"
        }
    }

    var subtitle: String {
        switch self {
        case .bots: return "Manage your fleet"
        case .list: return "Fleet overview"
        case .executor: return "Lua scripting"
        case .console: return "Events and messages"
        case .world: return "World viewer"
        case .proxy: return "SOCKS5 connections"
        case .database: return "Items and game data"
        case .settings: return "Make Zephyr yours"
        }
    }
}

/// Six appearance presets, the same set the desktop client and the Android
/// shell expose. Colours are resolved by Theme.palette(for:).
enum ThemeName: String, CaseIterable, Codable {
    case dark = "Dark"
    case light = "Light"
    case blue = "Blue"
    case red = "Red"
    case purple = "Purple"
    case green = "Green"
}

struct Palette {
    let accent: UIColor
    let background: UIColor
    let surface: UIColor
    let foreground: UIColor
    let muted: UIColor
    let border: UIColor
    let light: Bool
}

enum Theme {
    static func palette(for name: ThemeName) -> Palette {
        switch name {
        case .light:
            return Palette(accent: UIColor(red: 0.25, green: 0.41, blue: 0.68, alpha: 1),
                           background: UIColor(red: 0.957, green: 0.961, blue: 0.969, alpha: 1),
                           surface: .white,
                           foreground: UIColor(red: 0.114, green: 0.125, blue: 0.153, alpha: 1),
                           muted: UIColor(red: 0.384, green: 0.416, blue: 0.471, alpha: 1),
                           border: UIColor(red: 0.867, green: 0.878, blue: 0.902, alpha: 1),
                           light: true)
        case .dark:
            return Palette(accent: UIColor(red: 0.667, green: 0.710, blue: 0.792, alpha: 1),
                           background: UIColor(red: 0.063, green: 0.067, blue: 0.078, alpha: 1),
                           surface: UIColor(red: 0.102, green: 0.110, blue: 0.129, alpha: 1),
                           foreground: UIColor(red: 0.945, green: 0.949, blue: 0.961, alpha: 1),
                           muted: UIColor(red: 0.627, green: 0.655, blue: 0.706, alpha: 1),
                           border: UIColor(red: 0.188, green: 0.204, blue: 0.239, alpha: 1),
                           light: false)
        case .blue:
            return palette(accent: UIColor(red: 0.365, green: 0.616, blue: 1.0, alpha: 1), light: false)
        case .red:
            return palette(accent: UIColor(red: 0.898, green: 0.459, blue: 0.471, alpha: 1), light: false)
        case .purple:
            return palette(accent: UIColor(red: 0.706, green: 0.588, blue: 0.937, alpha: 1), light: false)
        case .green:
            return palette(accent: UIColor(red: 0.459, green: 0.741, blue: 0.604, alpha: 1), light: false)
        }
    }

    private static func palette(accent: UIColor, light: Bool) -> Palette {
        Palette(accent: accent,
                background: UIColor(red: 0.063, green: 0.067, blue: 0.078, alpha: 1),
                surface: UIColor(red: 0.102, green: 0.110, blue: 0.129, alpha: 1),
                foreground: UIColor(red: 0.945, green: 0.949, blue: 0.961, alpha: 1),
                muted: UIColor(red: 0.627, green: 0.655, blue: 0.706, alpha: 1),
                border: UIColor(red: 0.188, green: 0.204, blue: 0.239, alpha: 1),
                light: light)
    }
}
