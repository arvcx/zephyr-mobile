#include "Game/Inventory/Inventory.hpp"

#include <algorithm>
#include <sstream>
#include <unordered_map>

namespace zephyr::game {

Inventory::Inventory() {
    slots_.fill(kEmptySlot);
    counts_.fill(0);
    equipment_.fill(kEmptySlot);
}

void Inventory::clear() {
    std::lock_guard lock(mutex_);
    slots_.fill(kEmptySlot);
    counts_.fill(0);
    equipment_.fill(kEmptySlot);
    selected_ = kEmptySlot;
    ++version_;
}

uint16_t Inventory::itemAt(size_t slot) const {
    std::lock_guard lock(mutex_);
    return slot < kTotalSlots ? slots_[slot] : kEmptySlot;
}

uint32_t Inventory::countAt(size_t slot) const {
    std::lock_guard lock(mutex_);
    return slot < kTotalSlots ? counts_[slot] : 0;
}

Status Inventory::setItem(size_t slot, uint16_t itemId) {
    if (slot >= kTotalSlots) {
        return Error(ErrorCode::INVENTORY_OUT_OF_RANGE, "inventory slot is out of range")
            .with("slot", std::to_string(slot))
            .with("slots", std::to_string(kTotalSlots));
    }
    std::lock_guard lock(mutex_);
    if (slots_[slot] == itemId) {
        return Status::ok();
    }
    slots_[slot] = itemId;
    counts_[slot] = itemId == kEmptySlot ? 0 : 1;
    ++version_;
    return Status::ok();
}

uint32_t Inventory::countOf(uint16_t itemId) const {
    if (itemId == kEmptySlot) {
        return 0;
    }
    std::lock_guard lock(mutex_);
    uint32_t count = 0;
    for (size_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i] == itemId) {
            count += counts_[i] > 0 ? counts_[i] : 1;
        }
    }
    return count;
}

bool Inventory::has(uint16_t itemId) const { return countOf(itemId) > 0; }

size_t Inventory::firstSlotOf(uint16_t itemId) const {
    std::lock_guard lock(mutex_);
    for (size_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i] == itemId) {
            return i;
        }
    }
    return kEmptySlot;
}

size_t Inventory::usedSlots() const {
    std::lock_guard lock(mutex_);
    size_t used = 0;
    for (const uint16_t slot : slots_) {
        if (slot != kEmptySlot) {
            ++used;
        }
    }
    return used;
}

size_t Inventory::freeSlots() const { return kTotalSlots - usedSlots(); }

bool Inventory::isFull() const { return freeSlots() == 0; }

uint32_t Inventory::version() const {
    std::lock_guard lock(mutex_);
    return version_;
}

std::vector<Inventory::Entry> Inventory::entries() const {
    std::lock_guard lock(mutex_);
    std::vector<Entry> out;
    std::unordered_map<uint16_t, size_t> indexById;
    for (size_t i = 0; i < slots_.size(); ++i) {
        const uint16_t id = slots_[i];
        if (id == kEmptySlot || id == 0) {
            continue;
        }
        const uint32_t count = counts_[i] > 0 ? counts_[i] : 1;
        const auto it = indexById.find(id);
        if (it == indexById.end()) {
            indexById.emplace(id, out.size());
            out.push_back(Entry{id, count});
        } else {
            out[it->second].count += count;
        }
    }
    return out;
}

uint16_t Inventory::equipped(size_t slot) const {
    std::lock_guard lock(mutex_);
    return slot < kEquipmentSlots ? equipment_[slot] : kEmptySlot;
}

Status Inventory::equip(size_t slot, uint16_t itemId) {
    if (slot >= kEquipmentSlots) {
        return Error(ErrorCode::INVENTORY_OUT_OF_RANGE, "equipment slot is out of range")
            .with("slot", std::to_string(slot));
    }
    std::lock_guard lock(mutex_);
    equipment_[slot] = itemId;
    ++version_;
    return Status::ok();
}

uint16_t Inventory::selectedItem() const {
    std::lock_guard lock(mutex_);
    return selected_;
}

void Inventory::setSelectedItem(uint16_t itemId) {
    std::lock_guard lock(mutex_);
    selected_ = itemId;
}

void Inventory::setSelectedSlot(size_t hotbarSlot) {
    if (hotbarSlot >= kHotbarSlots) {
        return;
    }
    std::lock_guard lock(mutex_);
    selected_ = slots_[hotbarSlot];
}

void Inventory::applyUpdate(size_t slot, uint16_t itemId, uint32_t count) {
    std::lock_guard lock(mutex_);
    if (slot >= kTotalSlots) {
        return;
    }
    // A count of zero is how the server says "this slot is empty now"; without
    // this the slot would keep a phantom item that the player cannot see.
    slots_[slot] = count == 0 ? kEmptySlot : itemId;
    counts_[slot] = count;
    if (selected_ == itemId && count == 0) {
        selected_ = kEmptySlot;
    }
    ++version_;
}

bool Inventory::remove(uint16_t itemId, uint32_t count) {
    if (itemId == kEmptySlot || count == 0) {
        return false;
    }
    std::lock_guard lock(mutex_);
    const uint32_t requested = count;
    for (size_t i = 0; i < slots_.size() && count > 0; ++i) {
        if (slots_[i] != itemId) {
            continue;
        }
        const uint32_t removed = std::min(count, counts_[i]);
        count -= removed;
        counts_[i] -= removed;
        if (counts_[i] == 0) {
            slots_[i] = kEmptySlot;
        }
    }
    if (count == requested) {
        return false;
    }
    if (selected_ == itemId && std::find(slots_.begin(), slots_.end(), itemId) == slots_.end()) {
        selected_ = kEmptySlot;
    }
    ++version_;
    return true;
}

protocol::VariantList Inventory::toVariantList() const {
    std::lock_guard lock(mutex_);
    protocol::VariantList list;
    for (size_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i] == kEmptySlot) {
            list.push_back(protocol::Variant(static_cast<int32_t>(0)));
        } else {
            list.push_back(protocol::Variant(static_cast<int32_t>(slots_[i])));
        }
    }
    return list;
}

std::string Inventory::describe() const {
    std::lock_guard lock(mutex_);
    std::ostringstream out;
    out << "slots used " << std::count_if(slots_.begin(), slots_.end(),
                                          [](uint16_t slot) { return slot != kEmptySlot; })
        << '/' << kTotalSlots;
    out << ", selected " << (selected_ == kEmptySlot ? std::string("none")
                                                     : std::to_string(selected_));
    return out.str();
}

} // namespace zephyr::game
