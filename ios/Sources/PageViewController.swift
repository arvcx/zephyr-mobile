import UIKit

/// Shared page scaffolding: a title, a subtitle and a card container, matching
/// the Android shell's card/padding language.
class PageViewController: UIViewController {
    let palette: Palette
    let scrollView = UIScrollView()
    let stack = UIStackView()
    let titleLabel = UILabel()
    let subtitleLabel = UILabel()

    init(palette: Palette) {
        self.palette = palette
        super.init(nibName: nil, bundle: nil)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .clear
        scrollView.translatesAutoresizingMaskIntoConstraints = false
        scrollView.showsVerticalScrollIndicator = false
        stack.translatesAutoresizingMaskIntoConstraints = false
        stack.axis = .vertical
        stack.spacing = 10
        scrollView.addSubview(stack)
        view.addSubview(scrollView)
        NSLayoutConstraint.activate([
            scrollView.topAnchor.constraint(equalTo: view.topAnchor),
            scrollView.bottomAnchor.constraint(equalTo: view.bottomAnchor),
            scrollView.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            scrollView.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            stack.topAnchor.constraint(equalTo: scrollView.contentLayoutGuide.topAnchor),
            stack.bottomAnchor.constraint(equalTo: scrollView.contentLayoutGuide.bottomAnchor, constant: -8),
            stack.leadingAnchor.constraint(equalTo: scrollView.contentLayoutGuide.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: scrollView.contentLayoutGuide.trailingAnchor),
            stack.widthAnchor.constraint(equalTo: scrollView.frameLayoutGuide.widthAnchor),
        ])
        titleLabel.font = .systemFont(ofSize: 26, weight: .bold)
        titleLabel.textColor = palette.foreground
        subtitleLabel.font = .systemFont(ofSize: 14)
        subtitleLabel.textColor = palette.muted
        stack.addArrangedSubview(titleLabel)
        stack.addArrangedSubview(subtitleLabel)
    }

    func setTitle(_ title: String, subtitle: String) {
        titleLabel.text = title
        subtitleLabel.text = subtitle
    }

    func card() -> UIStackView {
        let card = UIStackView()
        card.axis = .vertical
        card.spacing = 8
        card.translatesAutoresizingMaskIntoConstraints = false
        card.layoutMargins = UIEdgeInsets(top: 16, left: 16, bottom: 16, right: 16)
        card.isLayoutMarginsRelativeArrangement = true
        card.backgroundColor = palette.surface
        card.layer.cornerRadius = 16
        card.layer.borderWidth = 1
        card.layer.borderColor = palette.border.cgColor
        return card
    }

    func label(_ text: String, size: CGFloat = 14, color: UIColor, bold: Bool = false) -> UILabel {
        let label = UILabel()
        label.text = text
        label.font = .systemFont(ofSize: size, weight: bold ? .semibold : .regular)
        label.textColor = color
        label.numberOfLines = 0
        return label
    }

    func button(_ title: String, primary: Bool = false, action: UIAction) -> UIButton {
        let button = UIButton(type: .system)
        button.setTitle(title, for: .normal)
        button.titleLabel?.font = .systemFont(ofSize: 14, weight: .semibold)
        button.addAction(action, for: .touchUpInside)
        button.translatesAutoresizingMaskIntoConstraints = false
        button.heightAnchor.constraint(equalToConstant: 48).isActive = true
        button.layer.cornerRadius = 12
        if primary {
            button.backgroundColor = palette.accent
            button.setTitleColor(palette.light ? .white : .black, for: .normal)
        } else {
            button.backgroundColor = palette.surface
            button.setTitleColor(palette.foreground, for: .normal)
            button.layer.borderWidth = 1
            button.layer.borderColor = palette.border.cgColor
        }
        return button
    }

    func field(_ placeholder: String, secure: Bool = false, numeric: Bool = false) -> UITextField {
        let field = UITextField()
        field.placeholder = placeholder
        field.translatesAutoresizingMaskIntoConstraints = false
        field.heightAnchor.constraint(equalToConstant: 48).isActive = true
        field.layer.cornerRadius = 10
        field.leftView = UIView(frame: CGRect(x: 0, y: 0, width: 12, height: 1))
        field.leftViewMode = .always
        field.backgroundColor = palette.background
        field.textColor = palette.foreground
        field.font = .systemFont(ofSize: 16)
        field.borderStyle = .none
        field.layer.borderWidth = 1
        field.layer.borderColor = palette.border.cgColor
        if secure {
            field.isSecureTextEntry = true
            field.autocorrectionType = .no
            field.autocapitalizationType = .none
        }
        if numeric { field.keyboardType = .numberPad }
        return field
    }
}
