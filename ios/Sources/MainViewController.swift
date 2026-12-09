import UIKit

/// Portrait root controller: a scrolling page column under a horizontal
/// destination bar, matching the Android shell's layout language (card
/// surfaces, 12 pt rounding, 48 pt touch targets) without copying its views.
final class MainViewController: UIViewController {
    private let navBar = UIScrollView()
    private let navStack = UIStackView()
    private let scroll = UIScrollView()
    private let content = UIStackView()
    private var pages: [UIViewController] = []
    private var selectedIndex = 0
    private var palette = Theme.palette(for: .dark)

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = palette.background
        navBar.translatesAutoresizingMaskIntoConstraints = false
        navBar.showsHorizontalScrollIndicator = false
        navStack.translatesAutoresizingMaskIntoConstraints = false
        navStack.axis = .horizontal
        navStack.spacing = 8
        navBar.addSubview(navStack)
        scroll.translatesAutoresizingMaskIntoConstraints = false
        scroll.showsVerticalScrollIndicator = false
        content.translatesAutoresizingMaskIntoConstraints = false
        content.axis = .vertical
        content.spacing = 12
        scroll.addSubview(content)
        view.addSubview(navBar)
        view.addSubview(scroll)
        NSLayoutConstraint.activate([
            navBar.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 12),
            navBar.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            navBar.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            navBar.heightAnchor.constraint(equalToConstant: 56),
            navStack.topAnchor.constraint(equalTo: navBar.contentLayoutGuide.topAnchor),
            navStack.bottomAnchor.constraint(equalTo: navBar.contentLayoutGuide.bottomAnchor),
            navStack.leadingAnchor.constraint(equalTo: navBar.contentLayoutGuide.leadingAnchor, constant: 16),
            navStack.trailingAnchor.constraint(equalTo: navBar.contentLayoutGuide.trailingAnchor, constant: -16),
            navStack.heightAnchor.constraint(equalTo: navBar.frameLayoutGuide.heightAnchor),
            scroll.topAnchor.constraint(equalTo: navBar.bottomAnchor, constant: 8),
            scroll.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            scroll.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            scroll.bottomAnchor.constraint(equalTo: view.bottomAnchor),
            content.topAnchor.constraint(equalTo: scroll.contentLayoutGuide.topAnchor, constant: 20),
            content.bottomAnchor.constraint(equalTo: scroll.contentLayoutGuide.bottomAnchor, constant: -24),
            content.leadingAnchor.constraint(equalTo: scroll.contentLayoutGuide.leadingAnchor, constant: 20),
            content.trailingAnchor.constraint(equalTo: scroll.contentLayoutGuide.trailingAnchor, constant: -20),
        ])
        rebuildPages()
        select(0)
    }

    private func rebuildPages() {
        pages = Page.allCases.map { makePage(for: $0) }
    }

    private func makePage(for page: Page) -> UIViewController {
        switch page {
        case .bots, .list: return BotsViewController(palette: palette)
        case .proxy: return ProxyViewController(palette: palette)
        case .database: return DatabaseViewController(palette: palette)
        case .settings: return SettingsViewController(palette: palette)
        default: return PlaceholderViewController(page: page, palette: palette)
        }
    }

    private func select(_ index: Int) {
        selectedIndex = index
        navStack.arrangedSubviews.forEach { $0.removeFromSuperview() }
        for (position, page) in Page.allCases.enumerated() {
            let button = DestinationButton(title: page.title, selected: position == index)
            button.addTarget(self, action: #selector(destinationTapped(_:)), for: .touchUpInside)
            button.tag = position
            navStack.addArrangedSubview(button)
        }
        content.arrangedSubviews.forEach { $0.removeFromSuperview() }
        let controller = pages[index]
        controller.view.translatesAutoresizingMaskIntoConstraints = false
        content.addArrangedSubview(controller.view)
        addChild(controller)
        NSLayoutConstraint.activate([
            controller.view.leadingAnchor.constraint(equalTo: content.leadingAnchor),
            controller.view.trailingAnchor.constraint(equalTo: content.trailingAnchor),
        ])
        controller.didMove(toParent: self)
        view.accessibilityElementsHidden = false
    }

    @objc private func destinationTapped(_ sender: UIButton) {
        guard sender.tag != selectedIndex else { return }
        select(sender.tag)
    }
}

final class DestinationButton: UIButton {
    init(title: String, selected: Bool) {
        super.init(frame: .zero)
        setTitle(title, for: .normal)
        titleLabel?.font = .systemFont(ofSize: 14, weight: selected ? .semibold : .regular)
        setContentHuggingPriority(.defaultLow, for: .horizontal)
        layer.cornerRadius = 12
        translatesAutoresizingMaskIntoConstraints = false
        heightAnchor.constraint(equalToConstant: 44).isActive = true
        apply(selected: selected)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    func apply(selected: Bool) {
        backgroundColor = selected ? UIColor.systemGray.withAlphaComponent(0.25) : .clear
        setTitleColor(selected ? .label : .secondaryLabel, for: .normal)
    }
}
