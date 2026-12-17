import UIKit

/// Appearance presets plus the license status line. Theme choice persists in
/// UserDefaults; the license itself is not activatable on iOS yet.
final class SettingsViewController: PageViewController {
    private let defaultsKey = "zephyr.ios.theme"

    override init(palette: Palette) {
        super.init(palette: palette)
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        setTitle("Settings", subtitle: "Make Zephyr yours")

        let appearance = card()
        appearance.addArrangedSubview(label("Appearance", size: 18, color: palette.foreground, bold: true))
        appearance.addArrangedSubview(label("Choose a Zephyr theme", size: 13, color: palette.muted))
        let saved = UserDefaults.standard.string(forKey: defaultsKey).flatMap(ThemeName.init(rawValue:)) ?? .dark
        for row in stride(from: 0, to: ThemeName.allCases.count, by: 3) {
            let line = UIStackView()
            line.axis = .horizontal
            line.distribution = .fillEqually
            line.spacing = 6
            for name in ThemeName.allCases.dropFirst(row).prefix(3) {
                let button = UIButton(type: .system)
                button.setTitle(name.rawValue + (name == saved ? " ✓" : ""), for: .normal)
                button.titleLabel?.font = .systemFont(ofSize: 13, weight: name == saved ? .semibold : .regular)
                button.setTitleColor(name == saved ? palette.foreground : palette.muted, for: .normal)
                button.layer.cornerRadius = 10
                button.layer.borderWidth = 1
                button.layer.borderColor = (name == saved ? Theme.palette(for: name).accent : palette.border).cgColor
                button.translatesAutoresizingMaskIntoConstraints = false
                button.heightAnchor.constraint(equalToConstant: 48).isActive = true
                button.addAction(UIAction { [weak self] _ in
                    UserDefaults.standard.set(name.rawValue, forKey: self?.defaultsKey ?? "zephyr.ios.theme")
                }, for: .touchUpInside)
                line.addArrangedSubview(button)
            }
            appearance.addArrangedSubview(line)
        }
        stack.addArrangedSubview(appearance)

        let license = card()
        license.addArrangedSubview(label("License", size: 18, color: palette.foreground, bold: true))
        license.addArrangedSubview(label("License activation runs on the desktop client and the Android app. The iOS bridge is still being ported.", size: 13, color: palette.muted))
        stack.addArrangedSubview(license)

        let about = card()
        about.addArrangedSubview(label("About this build", size: 18, color: palette.foreground, bold: true))
        about.addArrangedSubview(label("Zephyr for iOS · engine port in progress", size: 13, color: palette.muted))
        stack.addArrangedSubview(about)
    }
}
