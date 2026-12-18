import SwiftUI

struct ConsoleView: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        NavigationStack {
            List {
                if model.log.isEmpty {
                    Section {
                        Text("Events will appear here as you add bots, test proxies and activate licences.")
                            .font(.footnote)
                            .foregroundStyle(model.palette.quiet)
                    }
                    .listRowBackground(model.palette.card)
                } else {
                    Section {
                        ForEach(model.log.reversed()) { entry in
                            LogRow(entry: entry)
                        }
                    } header: {
                        Text("\(model.log.count) event(s)")
                    }
                    .listRowBackground(model.palette.card)
                }
            }
            .zephyrList(model.palette)
            .navigationTitle("Console")
            .toolbar {
                ToolbarItem(placement: .navigationBarTrailing) {
                    Button("Clear") { model.clearLog() }
                        .disabled(model.log.isEmpty)
                }
            }
        }
    }
}

private struct LogRow: View {
    let entry: LogEntry
    @EnvironmentObject private var model: AppModel

    var body: some View {
        HStack(alignment: .top, spacing: 8) {
            Text(entry.level)
                .font(.caption2.weight(.bold))
                .foregroundStyle(levelColor)
                .frame(width: 44, alignment: .leading)
            VStack(alignment: .leading, spacing: 2) {
                Text(entry.message)
                    .font(.footnote)
                    .foregroundStyle(model.palette.ink)
                Text(entry.date.formatted(date: .omitted, time: .standard))
                    .font(.caption2)
                    .foregroundStyle(model.palette.quiet)
            }
        }
    }

    private var levelColor: Color {
        switch entry.level {
        case "WARN": return .orange
        case "ERROR": return .red
        default: return model.palette.accentTint
        }
    }
}
