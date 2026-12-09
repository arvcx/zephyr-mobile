#pragma once

// Wearable slots.
//
// One table, shared by the item database (which records the slot an item goes
// into) and the player model (which records what a character is wearing). The
// numbering is the one the game itself uses.
//
// The same ten positions are named two ways upstream: the item's clothing type
// calls 7 a mask and 8 a necklace, while the avatar payload calls the same two
// fields `clothing7` and `clothing8` (a head slot and a charm slot). The
// garment names are used here because they are the ones a player recognises.

#include <cstddef>
#include <cstdint>

namespace zephyr::game {

namespace clothingSlot {
inline constexpr size_t kHair = 0;
inline constexpr size_t kShirt = 1;
inline constexpr size_t kPants = 2;
inline constexpr size_t kFeet = 3;
inline constexpr size_t kFace = 4;
inline constexpr size_t kHand = 5;
inline constexpr size_t kBack = 6;
inline constexpr size_t kMask = 7;
inline constexpr size_t kNecklace = 8;
inline constexpr size_t kAnces = 9;
inline constexpr size_t kCount = 10;
inline constexpr uint8_t kNone = 10;

/// Human readable slot name, for the panels and tooltips.
[[nodiscard]] const char* name(size_t slot) noexcept;
} // namespace clothingSlot

} // namespace zephyr::game
