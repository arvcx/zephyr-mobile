#include "UI/Panels/ItemPanel.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UITheme.hpp"
#include "UI/UIIcons.hpp"
#include "UI/UINotify.hpp"
#include "UI/UIWidgets.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <imgui.h>

#include "Core/Application.hpp"
#include "UI/Components/DataTable.hpp"
#include "UI/Render/AtlasTextures.hpp"
#include "UI/Render/EmbeddedAtlases.hpp"

namespace zephyr::ui {

/// The selected item's sprite on a checkerboard that shows transparency.
/// The sprite comes from the same texture cache the world renderer uses
/// (context.atlas); when it is not resident yet the honest fallback is the
/// flat placeholder block carrying the real id.
static void drawItemSpecimen(AtlasTextures* atlas, const game::ItemDefinition* definition,
                             float size) {
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 origin{pos.x, pos.y};
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const Palette p = palette();
    // Checkerboard: two near-identical surfaces alternating, like every
    // product tile behind a transparent asset.
    constexpr int kCells = 4;
    const float cell = size / static_cast<float>(kCells);
    const ImU32 dark = ImGui::ColorConvertFloat4ToU32(
        ImVec4(p.surface.x, p.surface.y, p.surface.z, 1.0f));
    const ImU32 light = ImGui::ColorConvertFloat4ToU32(
        ImVec4(p.surfaceRaised.x, p.surfaceRaised.y, p.surfaceRaised.z, 1.0f));
    for (int y = 0; y < kCells; ++y) {
        for (int x = 0; x < kCells; ++x) {
            draw->AddRectFilled(ImVec2(origin.x + x * cell, origin.y + y * cell),
                                ImVec2(origin.x + (x + 1) * cell, origin.y + (y + 1) * cell),
                                ((x + y) % 2 == 0) ? light : dark);
        }
    }
    draw->AddRect(origin, ImVec2(origin.x + size, origin.y + size),
                  ImGui::ColorConvertFloat4ToU32(ImVec4(p.border.x, p.border.y, p.border.z, 1.0f)),
                  8.0f, 0, 1.0f);
    const float pad = cell * 0.5f;
    const ImVec2 spriteOrigin{origin.x + pad, origin.y + pad};
    const float spriteSize = size - pad * 2.0f;
    AtlasTextures::EntryState state = AtlasTextures::EntryState::Missing;
    const AtlasRef ref = atlas != nullptr ? atlas->acquireSprite(*definition, state) : AtlasRef{};
    if (ref.ready()) {
        // Nearest sampling, same callback pair the world canvas installs:
        // pixel art must not be filtered. The cache holds the sprite already
        // cropped, so the quad is the whole texture (UV 0..1).
        const ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
        if (platform.DrawCallback_SetSamplerNearest != nullptr) {
            draw->AddCallback(platform.DrawCallback_SetSamplerNearest);
        }
        draw->AddImage(ImTextureRef(ref.texture), spriteOrigin,
                       ImVec2(spriteOrigin.x + spriteSize, spriteOrigin.y + spriteSize),
                       ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f));
        if (platform.DrawCallback_SetSamplerLinear != nullptr) {
            draw->AddCallback(platform.DrawCallback_SetSamplerLinear);
        }
    } else {
        // Honest fallback when the sprite is not resident: a flat block
        // carrying the real id, so the tile never reads as empty.
        const uint32_t hash = static_cast<uint32_t>(definition->id) * 2654435761u;
        const float hue = static_cast<float>((hash >> 8) & 0xFF) / 255.0f;
        const float sector = hue * 6.0f;
        const int index = static_cast<int>(sector);
        const float fraction = sector - static_cast<float>(index);
        float rgb[3] = {0.55f, 0.55f * 0.65f, 0.0f};
        switch (index % 6) {
        case 0: rgb[0] = 0.55f; rgb[1] = 0.55f * (1.0f - 0.35f * fraction); break;
        case 1: rgb[0] = 0.55f * (1.0f - 0.35f * fraction); rgb[1] = 0.55f; break;
        case 2: rgb[1] = 0.55f; rgb[2] = 0.55f * (1.0f - 0.35f * fraction); break;
        case 3: rgb[1] = 0.55f * (1.0f - 0.35f * fraction); rgb[2] = 0.55f; break;
        case 4: rgb[0] = 0.55f * (1.0f - 0.35f * fraction); rgb[2] = 0.55f; break;
        default: rgb[0] = 0.55f; rgb[2] = 0.55f * (1.0f - 0.35f * fraction); break;
        }
        draw->AddRectFilled(spriteOrigin,
                            ImVec2(spriteOrigin.x + spriteSize, spriteOrigin.y + spriteSize),
                            ImGui::ColorConvertFloat4ToU32(ImVec4(rgb[0], rgb[1], rgb[2], 1.0f)));
        const std::string idText = std::to_string(definition->id);
        const ImVec2 textSize = ImGui::CalcTextSize(idText.c_str());
        draw->AddText(ImVec2(spriteOrigin.x + (spriteSize - textSize.x) * 0.5f,
                             spriteOrigin.y + (spriteSize - textSize.y) * 0.5f),
                      ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.9f)),
                      idText.c_str());
    }
    ImGui::Dummy(ImVec2(size, size));
}

void ItemPanel::drawAssets(PanelContext& context) {
    core::AppContext& app = *context.app;

    const size_t onDisk = app.assets.atlasCount;
    const size_t embedded = embeddedAtlasCount();
    if (onDisk == 0 && embedded == 0) {
        coloredText("Sprite atlases unavailable. Previews show item IDs.", StatusKind::Warning,
                    true);
    } else {
        if (ImGui::GetContentRegionAvail().x >= space(125)) ImGui::SameLine(0.0f, space(4));
        mutedText(std::to_string(onDisk) + " sprite atlases cached, " +
                  std::to_string(embedded) + " built in");
    }
}

void ItemPanel::draw(PanelContext& context) {
    core::AppContext& app = *context.app;
    beginPanelPage("items");

    const auto drawCatalogueStatus = [&] {
        textEllipsized(countLabel(app.items.size(), "item") + " from " + app.items.source(),
                       ImGui::GetContentRegionAvail().x * 0.57f, StatusKind::Idle);
        drawAssets(context);
    };
    if (!app.items.loaded()) {
        drawCatalogueStatus();
        emptyState("Item database unavailable", "Place data/items.dat in the storage data directory.");
        endPanelPage();
        return;
    }

    // The specimen's sprite is decoded off the render path: acquireSprite only
    // queues it. Without a pump here it stays Pending forever and the detail
    // pane shows the placeholder block (WorldPage pumps inside its canvas
    // draw; this page has no canvas, so it pumps itself).
    if (context.atlas != nullptr) {
        const size_t budget =
            static_cast<size_t>(std::max<int64_t>(1, app.config.getInt("assets.atlas_load_budget", 2)));
        context.atlas->pump(budget);
    }

    const float filterWidth = ImGui::GetContentRegionAvail().x;
    const float previewWidth = toggleSwitchWidth("Preview first result");
    const bool filtersFit = filterWidth >= space(156);
    searchInput("items_query", query_, "Search by name or ID");
    if (filtersFit) ImGui::SameLine();
    ImGui::SetNextItemWidth(space(35));
    // The combo's labels and the enum it filters by are built from the SAME list,
    // and the selection is the enum itself, not a shifted index. The old code did
    // `static_cast<ItemCategory>(category_ - 1)`, which assumed index 1 is enum
    // value 1 and so on — but categories() returns them in encounter order, so
    // the label "Seed" could sit at index 2 while the filter ran on enum value 1
    // (Block). That is what made filtering look like it returned the wrong items.
    //
    // The list is cached: `categories()` walks all 16,000+ records, which costs
    // about 11 ms per call in a Debug build, and it cannot change while the
    // catalogue behind it stays the same. Opening this page used to pay that on
    // every frame, which is why it felt heavy.
    refreshCategories(app.items);
    std::vector<std::string> categories;
    categories.reserve(categories_.size() + 1);
    categories.emplace_back("All");
    for (const zephyr::game::ItemCategory category : categories_) {
        categories.push_back(zephyr::game::toString(category));
    }
    std::string categoryText = categories[static_cast<size_t>(
        std::clamp(category_, 0, static_cast<int>(categories.size()) - 1))];
    const bool CategoryVisible = ImGui::BeginCombo("##category", categoryText.c_str());
    if (CategoryVisible) {
        for (size_t i = 0; i < categories.size(); ++i) {
            if (ImGui::Selectable(categories[i].c_str(), static_cast<int>(i) == category_)) {
                category_ = static_cast<int>(i);
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    // The real flag word is 16 bits wide; these are the bits the game itself
    // documents, so the filter only offers what can actually be read.
    const char* kFlags[] = {"Any", "Returnable", "Public", "Holiday", "Untradeable"};
    ImGui::SetNextItemWidth(space(30));
    ImGui::Combo("##flag", &flag_, kFlags, 5);
    if (filtersFit && filterWidth >= space(158) + previewWidth) ImGui::SameLine();
    toggleSwitch("items_follow_search", "Preview first result", followSearch_, previewWidth);

    ImGui::Spacing();
    drawCatalogueStatus();
    ImGui::Separator();

    // Both halves share one height: the list scrolls inside it (ScrollY on the
    // table below) and the detail pane scrolls inside it too, so at 1100x700
    // neither side clips and the page itself does not need to scroll.
    const float splitHeight = std::max(
        1.0f, ImGui::GetContentRegionAvail().y - ImGui::GetStyle().CellPadding.y * 2.0f);

    // List + detail.
    const bool splitVisible = ImGui::BeginTable("##itemsplit", 2, ImGuiTableFlags_SizingStretchProp);
    if (splitVisible) {
        // The list keeps a share, not a fixed 260: on the 720px minimum that left
        // the detail pane at roughly a third of the page and clipped long values.
        ImGui::TableSetupColumn(
            "##list", ImGuiTableColumnFlags_WidthFixed,
            std::min(280.0f, ImGui::GetContentRegionAvail().x * 0.42f));
        ImGui::TableSetupColumn("##detail", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableNextColumn();

        // The item list through the shared table, so it gets the same fixed
        // columns, header sorting and ellipsising as every other list.
        //
        // The list scrolls inside its own table with an explicit height (the
        // same shape Proxy/Fleet use): the outer split table has no ScrollY,
        // so it can never hit the clipped early-out of BeginTableEx, while
        // DataTable::begin/end own the EndTable pairing for the inner table.
        DataTable table("##itemlist",
                        {{"ID", 60.0f, false, true, true, false},
                         {"Name", 0.0f, true, true, false, false}},
                        ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollY);

        // Filter and sort *before* begin(). The header click that changed the
        // order happened on the previous frame, so reading sortedColumn() now is
        // what makes this frame's rows come out in the order the user asked for.
        //
        // The filter output is cached against (query, category, flag): a query
        // search lowercases a name for every record it scans, and redoing that
        // on every frame made typing the expensive part of this page.
        refreshMatches(app.items, categories_);
        std::vector<uint32_t> matches = matches_;

        // D-11: sorting by clicking the header, columns fixed. Sorted here on
        // the id sequence rather than inside search(), because the search order
        // is the database's relevance answer and reordering it inside search()
        // would throw that away for every column that is not the sort key.
        if (table.sortedColumn() >= 0) {
            const zephyr::game::ItemDatabase& items = app.items;
            const bool byName = table.sortedColumn() == 1;
            const bool ascending = table.ascending();
            std::stable_sort(matches.begin(), matches.end(), [&](uint32_t a, uint32_t b) {
                if (!byName) {
                    return ascending ? a < b : a > b;
                }
                const zephyr::game::ItemDefinition* left = items.find(a);
                const zephyr::game::ItemDefinition* right = items.find(b);
                // A missing definition sorts last in either direction: an id the
                // database does not resolve has no name to compare, and burying
                // it is better than flipping the whole order around it.
                if (left == nullptr || right == nullptr) {
                    return left != nullptr;
                }
                const int compared = _stricmp(left->name.c_str(), right->name.c_str());
                return ascending ? compared < 0 : compared > 0;
            });
        }

        if (followSearch_) {
            selectedItem_ = matches.empty() ? -1 : static_cast<int>(matches.front());
        }

        if (table.begin(ImVec2(0.0f, splitHeight))) {
            for (const uint32_t id : matches) {
                ImGui::PushID(static_cast<int>(id));
                if (table.nextRow()) {
                    // Resolved only for visible rows: with a scrollable list
                    // most rows are off screen, and find() per row per frame
                    // is the cost ScrollY exists to skip.
                    const zephyr::game::ItemDefinition* definition = app.items.find(id);
                    table.textCell(0, std::to_string(id), StatusKind::Idle);

                    const float nameWidth = table.nextColumn(1);
                    // D-8: a long name is ellipsised with the full name on hover.
                    // The Selectable spans the column, and its label is what the
                    // ellipsis has to fit into.
                    const std::string full = definition != nullptr ? definition->name : "?";
                    const std::string shown = ellipsize(full, nameWidth);
                    if (ImGui::Selectable(shown.c_str(), selectedItem_ == static_cast<int>(id),
                                          ImGuiSelectableFlags_None,
                                          ImVec2(nameWidth, 0.0f))) {
                        selectedItem_ = static_cast<int>(id);
                        followSearch_ = false;
                        // A click copies the id: it is the value a script, a
                        // bots.json or a preset needs, and retyping it from the
                        // id column is where a wrong id comes from.
                        const std::string idText = std::to_string(id);
                        ImGui::SetClipboardText(idText.c_str());
                        notify(full + " (ID " + idText + ") copied", StatusKind::Success);
                    }
                    if (ImGui::IsItemHovered()) {
                        setTooltip(full + " · click to copy ID " + std::to_string(id));
                    }
                }
                ImGui::PopID();
            }
        }
        table.end();

        ImGui::TableNextColumn();
        const zephyr::game::ItemDefinition* definition =
            selectedItem_ < 0 ? nullptr : app.items.find(static_cast<uint32_t>(selectedItem_));
        // The detail pane fills its cell (the old 480px cap left an unused
        // block on the right at 1100x700) and shares the split height, so it
        // scrolls inside itself instead of pushing the page taller.
        const bool detailVisible = ImGui::BeginChild(
            "##item_detail", ImVec2(ImGui::GetContentRegionAvail().x, splitHeight),
            ImGuiChildFlags_AlwaysUseWindowPadding);
        if (detailVisible && definition == nullptr) {
            emptyState("Select an item");
        } else if (detailVisible) {
            const bool wearable =
                definition->category == zephyr::game::ItemCategory::Clothing ||
                definition->category == zephyr::game::ItemCategory::Tool;
            const bool block = definition->category == zephyr::game::ItemCategory::Block ||
                               definition->category == zephyr::game::ItemCategory::Platform ||
                               definition->category == zephyr::game::ItemCategory::Ladder;

            // One hero component: sprite on the left, name + ID + Copy ID +
            // classification on its right. The metadata groups follow directly
            // below it with normal spacing, so the pane reads as one block
            // instead of a floating tile over a distant table.
            drawItemSpecimen(context.atlas, definition, space(20));
            ImGui::SameLine();
            ImGui::BeginGroup();
            {
                TextStyleScope title(TextStyle::H2);
                textEllipsized(definition->name, ImGui::GetContentRegionAvail().x);
            }
            mutedText("ID #" + std::to_string(definition->id));
            const std::string_view category = zephyr::game::toString(definition->category);
            const std::string_view type = definition->typeName();
            badge(std::string(category));
            if (type != category) {
                ImGui::SameLine();
                badge(std::string(type));
            }
            if (actionButton(icon::Copy, "Copy ID", true,
                             ("Copy " + std::to_string(definition->id)).c_str(),
                             0, 0.0f, ButtonVariant::Quiet)) {
                const std::string idText = std::to_string(definition->id);
                ImGui::SetClipboardText(idText.c_str());
                notify(definition->name + " (ID " + idText + ") copied", StatusKind::Success);
            }
            ImGui::EndGroup();
            // The description is real item data (the trailing string of the
            // items.dat record), not filler: some records carry "No info."
            // here. It belongs with the item, directly under its identity,
            // and only when the record actually has one.
            if (!definition->description.empty()) {
                mutedText(definition->description, true);
                ImGui::Dummy(ImVec2(0.0f, space(1)));
            }
            // Every record field is shown, grouped by what it describes.
            // Values are raw (no invented units for grow time or drop chance)
            // and propertyRow ellipsises with a tooltip, so a long texture
            // file never clips.
            char hexBuf[32];
            const auto hexColor = [&](uint32_t rgb) {
                std::snprintf(hexBuf, sizeof(hexBuf), "#%06X", rgb);
                return std::string(hexBuf);
            };
            // Group bodies as lambdas so the same rows serve both the
            // two-column layout (wide pane) and the single-column fallback.
            const auto drawGeneral = [&]() {
                formSection("General");
                propertyRow("category", zephyr::game::toString(definition->category));
                propertyRow("type", definition->typeName());
                propertyRow("wearable", wearable ? "yes" : "no");
                propertyRow("block", block ? "yes" : "no");
                propertyRow("seed", definition->isSeedItem() ? "yes" : "no");
                propertyRow("tradeable",
                            definition->hasFlag(zephyr::game::itemFlags::kUntradeable) ? "no" : "yes");
                if (wearable && definition->clothingType != zephyr::game::clothingSlot::kNone) {
                    propertyRow("slot", zephyr::game::clothingSlot::name(definition->clothingType));
                }
            };
            const auto drawGameplay = [&]() {
                formSection("Gameplay");
                propertyRow("block health", std::to_string(definition->blockHealth));
                propertyRow("collision type", std::to_string(definition->collisionType));
                propertyRow("grow time", std::to_string(definition->growTime));
                propertyRow("rarity", std::to_string(definition->rarity));
                propertyRow("drop chance / hit reset",
                            std::to_string(definition->dropChanceOrHitReset));
                propertyRow("material", std::to_string(definition->material));
            };
            const auto drawSprite = [&]() {
                formSection("Sprite");
                propertyRow("texture file",
                            definition->textureFile.empty() ? "-" : definition->textureFile);
                propertyRow("texture position", std::to_string(definition->textureX) + ", " +
                                                    std::to_string(definition->textureY));
                propertyRow("render type", definition->renderName());
                propertyRow("seed sprites", std::to_string(definition->seedBaseSprite) + " / " +
                                                std::to_string(definition->seedOverlaySprite));
                propertyRow("tree sprites", std::to_string(definition->treeBaseSprite) + " / " +
                                                std::to_string(definition->treeOverlaySprite));
                propertyRow("base color", hexColor(definition->baseColor.toRgb()));
                propertyRow("overlay color", hexColor(definition->overlayColor.toRgb()));
            };
            const auto drawTechnical = [&]() {
                formSection("Technical");
                std::snprintf(hexBuf, sizeof(hexBuf), "0x%04X", definition->flags);
                propertyRow("flags", hexBuf);
                propertyRow("returnable",
                            definition->hasFlag(zephyr::game::itemFlags::kReturnable) ? "yes" : "no");
                propertyRow("public",
                            definition->hasFlag(zephyr::game::itemFlags::kPublic) ? "yes" : "no");
                propertyRow("holiday",
                            definition->hasFlag(zephyr::game::itemFlags::kHoliday) ? "yes" : "no");
                propertyRow("untradeable",
                            definition->hasFlag(zephyr::game::itemFlags::kUntradeable) ? "yes" : "no");
                propertyRow("action type", std::to_string(definition->actionType));
                propertyRow("source version", std::to_string(definition->sourceVersion));
            };
            // Two columns only when each cell still leaves a propertyRow
            // readable (label + value); the split-list width is untouched,
            // so the name column keeps its minimum either way.
            const float metadataWidth = ImGui::GetContentRegionAvail().x;
            if (metadataWidth >= space(120) &&
                ImGui::BeginTable("##item_meta", 2, ImGuiTableFlags_SizingStretchSame,
                                  ImVec2(metadataWidth, 0.0f))) {
                ImGui::TableNextColumn();
                drawGeneral();
                drawGameplay();
                ImGui::TableNextColumn();
                drawSprite();
                drawTechnical();
                ImGui::EndTable();
            } else {
                drawGeneral();
                drawGameplay();
                drawSprite();
                drawTechnical();
            }
        }
        ImGui::EndChild();
        // Only when BeginTable() returned true; a false return means no table was
        // pushed. See DataTable::begin().
        ImGui::EndTable();
    }

    endPanelPage();
}

void ItemPanel::refreshCategories(const zephyr::game::ItemDatabase& items) {
    if (categoriesForSize_ == items.size() && categoriesForSource_ == items.source()) {
        return;
    }
    categories_ = items.categories();
    categoriesForSize_ = items.size();
    categoriesForSource_ = items.source();
    // A different catalogue can also change every id the filters return.
    ++catalogueGeneration_;
}

void ItemPanel::refreshMatches(const zephyr::game::ItemDatabase& items,
                               const std::vector<zephyr::game::ItemCategory>& categories) {
    if (matchesForGeneration_ == catalogueGeneration_ && matchesForQuery_ == query_ &&
        matchesForCategory_ == category_ && matchesForFlag_ == flag_) {
        return;
    }
    matchesForGeneration_ = catalogueGeneration_;
    matchesForQuery_ = query_;
    matchesForCategory_ = category_;
    matchesForFlag_ = flag_;

    // The list is a picker, not a browser: the cap keeps an empty query (which
    // matches every record) from building a 16,000-row vector the table then
    // sorts and walks each frame, and the list scrolls inside its own table
    // so the cap is never the visible limit on one screen. The filters are
    // applied *before* the window: the old order asked search() for fifteen
    // name matches and only then removed the ones without the flag, so a flag
    // filter usually returned an empty list while matches existed further down.
    constexpr size_t kItemListLimit = 500;
    const zephyr::game::ItemCategory category =
        (category_ > 0 && category_ <= static_cast<int>(categories.size()))
            ? categories[static_cast<size_t>(category_ - 1)]
            : zephyr::game::ItemCategory::Unknown;
    const auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    const bool numericQuery =
        !query_.empty() &&
        std::all_of(query_.begin(), query_.end(),
                    [](unsigned char c) { return std::isdigit(c) != 0; });
    const std::string needle = lower(query_);
    static const uint16_t kFlagValues[] = {zephyr::game::itemFlags::kReturnable,
                                           zephyr::game::itemFlags::kPublic,
                                           zephyr::game::itemFlags::kHoliday,
                                           zephyr::game::itemFlags::kUntradeable};
    std::vector<uint32_t> found;
    found.reserve(kItemListLimit);
    for (const uint32_t id : items.ids()) {
        const zephyr::game::ItemDefinition* definition = items.find(id);
        if (definition == nullptr) {
            continue;
        }
        if (category != zephyr::game::ItemCategory::Unknown &&
            definition->category != category) {
            continue;
        }
        if (flag_ > 0 && flag_ <= 4 && !definition->hasFlag(kFlagValues[flag_ - 1])) {
            continue;
        }
        if (!query_.empty()) {
            if (numericQuery) {
                // An id prefix, so "2" finds 2, 20..29, 200..; copying an id from
                // the detail pane and pasting it here is the intended path.
                if (std::to_string(id).rfind(query_, 0) != 0) {
                    continue;
                }
            } else if (lower(definition->name).find(needle) == std::string::npos) {
                continue;
            }
        }
        found.push_back(id);
        if (found.size() >= kItemListLimit) {
            break;
        }
    }
    matches_ = std::move(found);
}

} // namespace zephyr::ui
