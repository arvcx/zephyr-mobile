import SwiftUI

@main
struct ZephyrApp: App {
    @StateObject private var model = AppModel()

    var body: some Scene {
        WindowGroup {
            RootView()
                .environmentObject(model)
                .preferredColorScheme(model.palette.light ? .light : .dark)
                .tint(model.palette.accentTint)
        }
    }
}
