import UIKit

/// Placeholder for destinations whose engine half is not ported to iOS yet.
/// States the gap honestly instead of drawing an empty success screen.
final class PlaceholderViewController: PageViewController {
    private let page: Page

    init(page: Page, palette: Palette) {
        self.page = page
        super.init(palette: palette)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func viewDidLoad() {
        super.viewDidLoad()
        setTitle(page.title, subtitle: page.subtitle)
        let card = card()
        card.addArrangedSubview(label("iOS PORT", size: 10, color: palette.accent, bold: true))
        card.addArrangedSubview(label("\(page.title) is not connected on iOS yet", size: 18, color: palette.foreground, bold: true))
        card.addArrangedSubview(label("This destination exists on the desktop client and the Android app. The iOS engine bridge for it is still being ported; nothing here is a mock or placeholder state.", size: 13, color: palette.muted))
        stack.addArrangedSubview(card)
    }
}
