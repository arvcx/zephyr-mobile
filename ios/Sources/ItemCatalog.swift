import Foundation

struct CatalogItem: Identifiable {
    let id: UInt32
    let name: String
    let rarity: UInt16
    let actionType: UInt8
    let description: String

    /// Readable category for the record's action type (matches the desktop
    /// `itemType::name` table at Game/Items/ItemDatabase.cpp).
    var kind: String {
        switch actionType {
        case 0: return "Fist"
        case 1: return "Wrench"
        case 2: return "Door"
        case 3: return "Lock"
        case 8: return "Consumable"
        case 0x11: return "Foreground block"
        case 0x12: return "Background block"
        case 0x13: return "Seed"
        case 0x14: return "Clothing"
        default: return "Type \(actionType)"
        }
    }
}

/// The bundled items.dat (retail v26/v27 layout, the same file the desktop
/// client and the Android app ship). Parsed once, on first use.
final class ItemCatalog {
    static let shared = ItemCatalog()

    private(set) var items: [CatalogItem] = []
    private(set) var loadError: String?

    private init() {
        guard let url = Bundle.main.url(forResource: "items", withExtension: "dat") else {
            loadError = "items.dat is not bundled in this build"
            return
        }
        do {
            let data = try Data(contentsOf: url)
            items = try ItemCatalog.parse([UInt8](data))
        } catch {
            loadError = "items.dat could not be parsed"
        }
    }

    /// Name substring search, or an ID / ID-prefix match when the query is a
    /// number. Bounded so the list stays responsive while typing.
    func search(_ query: String, limit: Int = 200) -> [CatalogItem] {
        let q = query.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        guard !q.isEmpty else { return [] }
        if let number = UInt32(q) {
            let capped = items.filter { $0.id == number || String($0.id).hasPrefix(q) }
            return Array(capped.prefix(limit))
        }
        let capped = items.filter { $0.name.lowercased().contains(q) }
        return Array(capped.prefix(limit))
    }

    private enum CatalogError: Error {
        case truncated
        case unsupported
    }

    private struct Reader {
        let bytes: [UInt8]
        var pos = 0

        mutating func u8() throws -> UInt8 {
            guard pos < bytes.count else { throw CatalogError.truncated }
            defer { pos += 1 }
            return bytes[pos]
        }

        mutating func u16() throws -> UInt16 {
            let low = UInt16(try u8())
            let high = UInt16(try u8())
            return low | (high << 8)
        }

        mutating func u32() throws -> UInt32 {
            let low = UInt32(try u16())
            let high = UInt32(try u16())
            return low | (high << 16)
        }

        mutating func skip(_ count: Int) throws {
            guard count >= 0, pos + count <= bytes.count else { throw CatalogError.truncated }
            pos += count
        }

        mutating func gameString() throws -> String {
            let length = Int(try u16())
            guard length <= 4096, pos + length <= bytes.count else { throw CatalogError.truncated }
            let slice = bytes[pos..<(pos + length)]
            pos += length
            return String(decoding: slice, as: UTF8.self)
        }

        mutating func encryptedName(id: UInt32, key: [UInt8]) throws -> String {
            let length = Int(try u16())
            guard length <= 4096, pos + length <= bytes.count else { throw CatalogError.truncated }
            let start = Int(id % 16)
            var out = [UInt8]()
            out.reserveCapacity(length)
            for i in 0..<length {
                out.append(bytes[pos + i] ^ key[(start + i) % key.count])
            }
            pos += length
            return String(decoding: out, as: UTF8.self)
        }
    }

    private static func parse(_ bytes: [UInt8]) throws -> [CatalogItem] {
        // Same layout the desktop ItemDatabase.cpp consumes: the v26 file in
        // the repo is 16 304 records and the cursor lands on the last byte.
        let nameKey = Array("PBG892FXX982ABC*".utf8)
        var reader = Reader(bytes: bytes)
        let version = try reader.u16()
        let count = Int(try reader.u32())
        guard version >= 25, version <= 32, count <= (1 << 20) else { throw CatalogError.unsupported }

        var parsed: [CatalogItem] = []
        parsed.reserveCapacity(count)
        for _ in 0..<count {
            let id = try reader.u32()
            try reader.skip(2)                 // flags
            let actionType = try reader.u8()
            try reader.u8()                    // material
            let name = try reader.encryptedName(id: id, key: nameKey)
            _ = try reader.gameString()        // texture file
            try reader.skip(4 + 1 + 4)         // texture hash, visual effect, cooking ingredient
            try reader.skip(3)                 // textureX, textureY, renderType
            try reader.skip(3)                 // stripey, collisionType, blockHealth
            try reader.skip(4)                 // dropChanceOrHitReset
            try reader.skip(1)                 // clothingType
            let rarity = try reader.u16()
            try reader.skip(1)                 // max stack
            _ = try reader.gameString()        // audio path
            try reader.skip(8)                 // audio hash, audio volume
            _ = try reader.gameString()        // pet name
            _ = try reader.gameString()        // pet prefix
            _ = try reader.gameString()        // pet suffix
            _ = try reader.gameString()        // pet ability
            try reader.skip(4)                 // four sprite bytes
            try reader.skip(8)                 // baseColor, overlayColor
            try reader.skip(4)                 // ingredient
            try reader.skip(4)                 // growTime
            try reader.skip(2)                 // unused
            try reader.skip(2)                 // is rayman
            _ = try reader.gameString()        // extra options
            _ = try reader.gameString()        // second texture path
            _ = try reader.gameString()        // extra option 2
            try reader.skip(80)
            if version >= 11 { _ = try reader.gameString() }
            if version >= 12 { try reader.skip(13) }
            if version >= 13 { try reader.skip(4) }
            if version >= 14 { try reader.skip(4) }
            if version >= 15 {
                try reader.skip(25)
                _ = try reader.gameString()
            }
            if version >= 16 { _ = try reader.gameString() }
            if version >= 17 { try reader.skip(4) }
            if version >= 18 { try reader.skip(4) }
            if version >= 19 { try reader.skip(9) }
            if version >= 21 { try reader.skip(2) }
            var description = ""
            if version >= 22 { description = try reader.gameString() }
            if version >= 23 { try reader.skip(4) }
            if version >= 24 { try reader.skip(1) }
            if version >= 25 {
                _ = try reader.gameString()
                try reader.skip(4)
            }
            if version >= 26 { try reader.skip(1) }
            if version >= 27 { _ = try reader.gameString() }
            parsed.append(CatalogItem(id: id, name: name, rarity: rarity,
                                      actionType: actionType, description: description))
        }
        return parsed
    }
}
