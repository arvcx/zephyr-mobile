#pragma once

// Item panel: search, category filter, id filter and property filter.
//
// Both the category list and the filtered id list are cached on the panel: the
// database has 16,000+ records, `categories()` is a walk over all of them, and
// `search()` lowercases a name per record it scans. Recomputing either on every
// frame made opening this page cost about 12 ms a frame in a Debug build; the
// cache is what makes the page idle at the cost of drawing one screenful of rows.

#include <cstdint>
#include <string>
#include <vector>

#include "Game/Items/ItemDatabase.hpp"
#include "UI/PanelContext.hpp"

namespace zephyr::ui {

class ItemPanel {
public:
    void draw(PanelContext& context);

private:
    void drawAssets(PanelContext& context);
    /// Rebuilds `categories_` when the catalogue behind it changed (a new
    /// items.dat, or the text-catalogue fallback replacing it).
    void refreshCategories(const zephyr::game::ItemDatabase& items);
    /// Rebuilds `matches_` when the query, category or flag filter changed.
    void refreshMatches(const zephyr::game::ItemDatabase& items,
                        const std::vector<zephyr::game::ItemCategory>& categories);

    std::string query_;
    int category_ = 0;
    int flag_ = 0;
    int selectedItem_ = 0;
    bool followSearch_ = false;

    /// Cached `items.categories()` and the catalogue identity it was built for.
    std::vector<zephyr::game::ItemCategory> categories_;
    size_t categoriesForSize_ = 0;
    std::string categoriesForSource_;
    /// Bumped when the catalogue is rebuilt, so cached filter output cannot
    /// outlive the ids it was built from.
    uint32_t catalogueGeneration_ = 0;

    /// Cached filter output (ids, before the table's own sort) and the inputs.
    std::vector<uint32_t> matches_;
    std::string matchesForQuery_;
    int matchesForCategory_ = -1;
    int matchesForFlag_ = -1;
    uint32_t matchesForGeneration_ = 0;
};

} // namespace zephyr::ui
