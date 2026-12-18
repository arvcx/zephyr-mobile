import SwiftUI

struct RootView: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        TabView {
            BotsView()
                .tabItem { Label("Bots", systemImage: "person.2.fill") }
            ProxyView()
                .tabItem { Label("Proxy", systemImage: "network") }
            DatabaseView()
                .tabItem { Label("Database", systemImage: "square.grid.2x2.fill") }
            ConsoleView()
                .tabItem { Label("Console", systemImage: "terminal.fill") }
            SettingsView()
                .tabItem { Label("Settings", systemImage: "gearshape.fill") }
        }
        .tint(model.palette.accentTint)
    }
}
