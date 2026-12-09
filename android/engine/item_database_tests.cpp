#include "Game/Items/ItemDatabase.hpp"
#include <algorithm>
#include <cassert>
#include <iostream>
int main(int argc, char** argv) {
    assert(argc == 2);
    zephyr::game::ItemDatabase db;
    const auto loaded = db.loadFromFile(argv[1]);
    assert(loaded.isOk() && db.version() == 26 && db.size() > 10000);
    const auto* seed = db.find(3);
    assert(seed && seed->isSeedItem());
    const auto matches = db.search("dirt seed", zephyr::game::ItemCategory::Unknown, 50);
    assert(std::find(matches.begin(), matches.end(), 3) != matches.end());
    assert(db.search("item-name-that-cannot-exist-zzzz", zephyr::game::ItemCategory::Unknown, 50).empty());
    assert(db.search("seed", zephyr::game::ItemCategory::Unknown, 10).size() <= 10);
    std::cout << "Item database lookup passed\n";
}
