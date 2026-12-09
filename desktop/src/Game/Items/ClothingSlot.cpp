#include "Game/Items/ClothingSlot.hpp"

namespace zephyr::game {

const char* clothingSlot::name(size_t slot) noexcept {
    switch (slot) {
    case kHair: return "Hair";
    case kShirt: return "Shirt";
    case kPants: return "Pants";
    case kFeet: return "Feet";
    case kFace: return "Face";
    case kHand: return "Hand";
    case kBack: return "Back";
    case kMask: return "Mask";
    case kNecklace: return "Necklace";
    case kAnces: return "Ances";
    default: break;
    }
    return "None";
}

} // namespace zephyr::game
