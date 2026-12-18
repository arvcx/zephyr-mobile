import SwiftUI

struct DatabaseView: View {
    @EnvironmentObject private var model: AppModel
    @State private var query = ""
    @State private var results: [CatalogItem] = []

    var body: some View {
        NavigationStack {
            List {
                Section {
                    TextField("Search item name or ID", text: $query)
                        .textInputAutocapitalization(.never)
                        .autocorrectionDisabled()
                        .onChange(of: query) { newValue in
                            results = ItemCatalog.shared.search(newValue)
                        }
                }
                .listRowBackground(model.palette.card)

                if let error = ItemCatalog.shared.loadError {
                    Section {
                        Text(error).font(.footnote).foregroundStyle(.red)
                    }
                    .listRowBackground(model.palette.card)
                } else if query.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                    Section {
                        Text("\(ItemCatalog.shared.items.count) items in the bundled catalogue. Search by item name or exact ID.")
                            .font(.footnote)
                            .foregroundStyle(model.palette.quiet)
                    }
                    .listRowBackground(model.palette.card)
                } else {
                    Section {
                        if results.isEmpty {
                            Text("No items match '\(query)'.")
                                .font(.footnote)
                                .foregroundStyle(model.palette.quiet)
                        } else {
                            ForEach(results) { item in
                                ItemRow(item: item)
                            }
                        }
                    } header: {
                        Text("\(results.count) result(s)")
                    }
                    .listRowBackground(model.palette.card)
                }
            }
            .zephyrList(model.palette)
            .navigationTitle("Database")
        }
    }
}

private struct ItemRow: View {
    let item: CatalogItem
    @EnvironmentObject private var model: AppModel

    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(item.name)
                .font(.system(size: 15, weight: .semibold))
                .foregroundStyle(model.palette.ink)
                .lineLimit(1)
            Text("#\(item.id)  ·  \(item.kind)  ·  rarity \(item.rarity)")
                .font(.footnote)
                .foregroundStyle(model.palette.quiet)
                .lineLimit(1)
        }
        .padding(.vertical, 1)
    }
}
