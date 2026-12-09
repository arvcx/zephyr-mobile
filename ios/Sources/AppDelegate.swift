import UIKit

@main
final class AppDelegate: UIResponder, UIApplicationDelegate {
    var window: UIWindow?

    func application(_ application: UIApplication,
                     didFinishLaunchingWithOptions launchOptions: [UIApplication.LaunchOptionsKey: Any]?) -> Bool {
        let window = UIWindow(frame: UIScreen.main.bounds)
        let saved = UserDefaults.standard.string(forKey: "zephyr.ios.theme").flatMap(ThemeName.init(rawValue:))
        window.rootViewController = MainViewController()
        window.tintColor = Theme.palette(for: saved ?? .dark).accent
        window.makeKeyAndVisible()
        self.window = window
        return true
    }
}
