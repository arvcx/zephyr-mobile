#pragma once

// Inventory model.
//
// Layout: 20 hotbar slots, 180 backpack slots (20 per row) and 7 equipment
// slots. The server addresses the whole bag as one flat 200 slot array with the
// hotbar at indices 0..19, which is what setItem() uses.

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "Core/Error.hpp"
#include "Protocol/VariantList.hpp"

namespace zephyr::game {

using core::Error;
using core::ErrorCode;
using core::Status;

inline constexpr size_t kHotbarSlots = 20;
inline constexpr size_t kBackpackSlots = 180;
inline constexpr size_t kEquipmentSlots = 7;
inline constexpr size_t kTotalSlots = kHotbarSlots + kBackpackSlots;
inline constexpr uint16_t kEmptySlot = 0xFFFF;

class Inventory {
public:
    Inventory();

    void clear();
    [[nodiscard]] uint16_t itemAt(size_t slot) const;
    /// Stack size the server last reported for a slot, or zero for an empty slot.
    [[nodiscard]] uint32_t countAt(size_t slot) const;
    /// Places a single copy of an item, resetting the stack to one.
    [[nodiscard]] Status setItem(size_t slot, uint16_t itemId);

    /// Number of copies of an item across every bag slot, so a stack of 50 in
    /// one slot and the same item spread over two slots both add up correctly.
    [[nodiscard]] uint32_t countOf(uint16_t itemId) const;
    [[nodiscard]] bool has(uint16_t itemId) const;
    /// First slot holding the item, or kEmptySlot.
    [[nodiscard]] size_t firstSlotOf(uint16_t itemId) const;

    [[nodiscard]] size_t usedSlots() const;
    [[nodiscard]] size_t freeSlots() const;
    [[nodiscard]] bool isFull() const;
    /// Bumped on every mutation. A display that caches a filtered view of the
    /// bag can rebuild only when this moves instead of snapshotting every frame.
    [[nodiscard]] uint32_t version() const;

    /// One entry per distinct item id, with the total across every slot.
    ///
    /// This is the shape the reference clients keep (Mori's `Inventory` is a
    /// `HashMap<u16, InventoryItem>`): the wire's `SendInventoryState` carries no
    /// slot numbers, only a run of (id, amount) pairs, so "which slot" is not a
    /// fact the game ever sends. The flat 200-slot array here is a local
    /// addressing convenience for `setItem`/`applyUpdate`; a display that numbers
    /// slots is showing an invention. Iterating this instead keeps the UI honest.
    struct Entry {
        uint16_t id = 0;
        uint32_t count = 0;
    };
    [[nodiscard]] std::vector<Entry> entries() const;

    [[nodiscard]] uint16_t equipped(size_t slot) const;
    [[nodiscard]] Status equip(size_t slot, uint16_t itemId);

    /// Item in the client's hand (hotbar selection).
    [[nodiscard]] uint16_t selectedItem() const;
    void setSelectedItem(uint16_t itemId);
    void setSelectedSlot(size_t hotbarSlot);

    /// Serialises the current bag for the Lua inventory API.
    [[nodiscard]] protocol::VariantList toVariantList() const;

    /// Applies a server side inventory update (NotifyInventory / ItemUpdate).
    /// The count is the new stack size for the slot; a count of zero clears the
    /// slot, which is how the server sends a removal.
    void applyUpdate(size_t slot, uint16_t itemId, uint32_t count);
    /// Removes up to count copies across all stacks and reports whether the bag changed.
    [[nodiscard]] bool remove(uint16_t itemId, uint32_t count);

    [[nodiscard]] std::string describe() const;

private:
    mutable std::mutex mutex_;
    std::array<uint16_t, kTotalSlots> slots_{};
    std::array<uint32_t, kTotalSlots> counts_{};
    std::array<uint16_t, kEquipmentSlots> equipment_{};
    uint16_t selected_ = kEmptySlot;
    uint32_t version_ = 0;
};

} // namespace zephyr::game
