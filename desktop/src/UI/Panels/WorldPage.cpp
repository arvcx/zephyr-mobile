#include "UI/Panels/WorldPage.hpp"
#include "UI/UIChrome.hpp"
#include "UI/PanelSettings.hpp"
#include "UI/UITheme.hpp"
#include "UI/UIWidgets.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include <imgui.h>

#include "Bot/BotManager.hpp"
#include "Bot/BotActions.hpp"
#include "Core/Application.hpp"
#include "Game/Text/ColorCodes.hpp"
#include "Game/World/WeatherType.hpp"
#include "UI/Render/EmbeddedAtlases.hpp"
#include "UI/UIIcons.hpp"

namespace zephyr::ui {

namespace {

/// Width of the inspector column, and the share of the page it may take when
/// the window is narrow. Both are read well at the minimum window size.
constexpr float kInspectorWidth = 320.0f;
constexpr float kInspectorMaxFraction = 0.42f;
constexpr float kMinInspectorWidth = 220.0f;
constexpr char kWrenchPopup[] = "##world_wrench";

/// True when the renderer can draw real sprites: either the disk asset root
/// holds atlases, or the executable carries the embedded set. The two are not the
/// same question as "is there an install", which is why the page asks this one
/// before it decides a world is block-only.
bool spritesAvailable(const AtlasTextures& atlas) {
    return atlas.assetRootUsable() || embeddedAtlasCount() > 0;
}

/// A short tag describing the sprite situation, so the toolbar never implies
/// the world is fully rendered when it is not.
const char* atlasStateLabel(const AtlasTextures& atlas) {
    if (!atlas.assetRootUsable()) {
        return embeddedAtlasCount() > 0 ? "built-in" : "no install";
    }
    if (atlas.queuedCount() > 0) {
        return "loading";
    }
    if (atlas.failedCount() > 0) {
        return "partial";
    }
    return "ready";
}

StatusKind atlasStateKind(const AtlasTextures& atlas) {
    if (!atlas.assetRootUsable()) {
        // No install on disk is only a problem when there is no embedded set to
        // fall back to. The built-in fallback is informational, not a success.
        return embeddedAtlasCount() > 0 ? StatusKind::Neutral : StatusKind::Error;
    }
    if (atlas.queuedCount() > 0) {
        return StatusKind::Running;
    }
    if (atlas.failedCount() > 0) {
        return StatusKind::Warning;
    }
    return StatusKind::Success;
}

} // namespace

void WorldPage::draw(PanelContext& context) {
    core::AppContext& app = *context.app;

    // One lookup, one bot: the selection is the same one the Bots page uses, so
    // switching bots there switches worlds here immediately.
    zephyr::bot::Bot* bot = nullptr;
    if (app.bots != nullptr && context.selectedBotId != 0) {
        bot = app.bots->find(context.selectedBotId);
    }

    if (beginPanelPage("world_page")) {
        // Ordered empty states, most fundamental first. Each names its real
        // reason rather than showing an empty frame.
        if (bot == nullptr) {
            if (app.bots == nullptr || app.bots->count() == 0) {
                emptyState("No bots", "Add a bot on the Bots page to see its world here.");
            } else {
                emptyState("No bot selected");
            }
            drawAssetStatus(context);
        } else {
            if (bot->hasWorld()) {
                if (beginToolbarRow("world_summary")) {
                    const game::World& world = bot->world().world();
                    const float availableWidth = ImGui::GetContentRegionAvail().x;
                    const std::string dimensions = std::to_string(world.width()) + " × " +
                                                   std::to_string(world.height());
                    const std::string players = countLabel(bot->players().size(), "player");
                    const game::Player* local = bot->localPlayer();
                    const std::string position = local == nullptr
                        ? std::string{}
                        : "Bot " + std::to_string(local->x) + ", " + std::to_string(local->y);
                    const float leaveWidth = ImGui::CalcTextSize(
                        icon::label(icon::SignOut, "Leave world")).x + space(5);
                    const float gap = ImGui::GetStyle().ItemSpacing.x;
                    const float metadataWidth = ImGui::CalcTextSize(dimensions.c_str()).x +
                                                ImGui::CalcTextSize(players.c_str()).x +
                                                ImGui::CalcTextSize(position.c_str()).x + gap * 4.0f;
                    const float nameWidth = std::max(1.0f,
                        availableWidth - metadataWidth - leaveWidth);
                    ImGui::AlignTextToFramePadding();
                    textEllipsized(icon::label(icon::World, bot->world().name().c_str()), nameWidth);
                    ImGui::SameLine();
                    mutedText(dimensions);
                    setTooltip("World size in tiles");
                    ImGui::SameLine();
                    mutedText(players);
                    if (!position.empty()) {
                        ImGui::SameLine();
                        mutedText(position);
                        setTooltip("The local player's tile");
                    }
                    ImGui::SameLine(ImGui::GetContentRegionMax().x - leaveWidth);
                    if (actionButton(icon::SignOut, "Leave world", true,
                                     "Leave the current world and stay connected", 0,
                                     leaveWidth, ButtonVariant::Quiet)) {
                        const auto left = bot->leaveWorld();
                        worldMenuStatus_.clear();
                        walkStatus_ = left.isOk() ? std::string{} : left.error().toString();
                        walkStatusKind_ = StatusKind::Warning;
                    }
                }
                endToolbarRow();
            }
            if (!bot->hasWorld()) {
                if (bot->state() == bot::BotState::Connected ||
                    bot->state() == bot::BotState::EnteringWorld) {
                    worldSelectMenu(*bot, worldMenuName_, worldMenuStatus_);
                } else {
                    emptyState("Bot is not in a world");
                }
                drawAssetStatus(context);
            } else {
                drawToolbar(context, *bot);
                ImGui::Separator();
                const float available = ImGui::GetContentRegionAvail().x;
                const float inspectorWidth =
                    std::clamp(available * kInspectorMaxFraction, kMinInspectorWidth, kInspectorWidth);
                const float mapWidth =
                    showInspector_
                        ? std::max(120.0f, available - inspectorWidth - 8.0f)
                        : available;

                ImGui::BeginChild("##world_map", ImVec2(mapWidth, 0.0f), ImGuiChildFlags_None);
                // Game look hides the engineering overlays; the canvas reads both
                // flags, but pinning showGrid off here means the same answer
                // whether the page or the canvas is asked.
                state_.gameLook = gameLook_;
                state_.dropScale = gameLook_ ? 0.52f : 1.0f;
                state_.showGrid = showGrid_ && !gameLook_;
                state_.showDrops = showDrops_;
                state_.showPlayers = showPlayers_;
                state_.showWalkable = showWalkable_;
                // Block mode is the user's choice, forced on only when there are
                // no sprites to draw at all -- neither on disk nor compiled in.
                // Forcing it on an empty cache was right before the atlases were
                // embedded; now it would hide the very sprites the exe carries.
                const bool noSprites =
                    context.atlas == nullptr || !spritesAvailable(*context.atlas);
                state_.flatBlocks = noSprites;
                // This page owns the click: the canvas publishes a tile and the
                // handler below walks the bot there. Declared every frame because
                // the bot detail page draws the same canvas read-only.
                state_.allowClick = true;
                // Holding the left button and moving pans the map instead of
                // walking: a drag that ends elsewhere must never also send the
                // bot there. The canvas splits the two by distance.
                state_.allowPan = true;
                // This page also owns the zoom: the wheel zooms the map, and the
                // bot detail picture explicitly turns the same field off.
                state_.allowZoom = true;
                // The world fills the width edge to edge; the height scrolls.
                state_.fillWidth = true;
                // Tiles stay readable, so a world bigger than the map scrolls
                // under the wheel rather than shrinking past legibility.
                state_.minTilePixels = kMinTilePixels;

                state_.rightClickedX = -1;
                if (context.atlas != nullptr) {
                    const size_t budget = static_cast<size_t>(std::max<int64_t>(
                        1, app.config.getInt("assets.atlas_load_budget", 2)));
                    WorldCanvas canvas;
                    canvas.draw(*bot, state_, *context.atlas, budget, context.performanceMode,
                                context.hideJammerBotNames);
                } else {
                    emptyState("Sprite cache unavailable");
                }

                // The gestures are not discoverable from a bare map: a click, a
                // drag and the wheel do three different things, so they are said
                // once, in a pill over the canvas corner. Bottom-right: the
                // canvas readout owns bottom-left, so a pill there would sit
                // on top of it. Drawn in game look too -- that is the default,
                // and hiding the only hint there would hide it always.
                {
                    const ImVec2 winPos = ImGui::GetWindowPos();
                    const ImVec2 winSize = ImGui::GetWindowSize();
                    const char* legend = "Left click: Walk  |  Right click: Wrench  |  Wheel: Zoom";
                    const ImVec2 text = ImGui::CalcTextSize(legend);
                    const ImVec2 pad(8.0f, 4.0f);
                    const ImVec2 pill(text.x + pad.x * 2.0f, text.y + pad.y * 2.0f);
                    const ImVec2 min(winPos.x + winSize.x - pill.x - 8.0f,
                                     winPos.y + winSize.y - pill.y - 8.0f);
                    const ImVec2 max(min.x + pill.x, min.y + pill.y);
                    const Palette p = palette();
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        min, max,
                        ImGui::ColorConvertFloat4ToU32(p.background),
                        activeTheme().rounding);
                    ImGui::GetWindowDrawList()->AddText(
                        ImVec2(min.x + pad.x, min.y + pad.y),
                        ImGui::ColorConvertFloat4ToU32(p.textPrimary),
                        legend);
                }

                ImGui::EndChild();

                // A left click on a tile is a "walk there" request, and it is the
                // only way to move a bot from this page. It goes through
                // Bot::walkPath, which remembers the destination and walks one
                // step per tick, so one click covers the whole route instead of
                // one tile. Punch/place/drop stay on the bot detail panel: those
                // change the world, and nothing here may do that.
                if (state_.rightClickedX >= 0) {
                    const auto sent = requestWrench(*bot, state_.rightClickedX, state_.rightClickedY);
                    if (!sent.isOk()) {
                        walkStatus_ = sent.error().toString();
                        walkStatusKind_ = StatusKind::Warning;
                    }
                }

                if (state_.clickedX >= 0) {
                    state_.selectedX = state_.clickedX;
                    state_.selectedY = state_.clickedY;
                    const core::Status status = bot->walkPath(state_.clickedX, state_.clickedY);
                    if (status.isOk()) {
                        walkStatus_.clear();
                    } else if (bot::pacedOut(status)) {
                        // A refusal sends nothing and loses nothing; the next
                        // click retries. Reporting it as an error would be a lie.
                        walkStatus_ = "walk queued behind the pacer";
                        walkStatusKind_ = StatusKind::Neutral;
                    } else {
                        walkStatus_ = "cannot walk there: " + std::string(status.error().message());
                        walkStatusKind_ = StatusKind::Error;
                    }
                }

                if (showInspector_) {
                    ImGui::SameLine();
                    if (ImGui::BeginChild("##world_inspector", ImVec2(inspectorWidth, 0.0f),
                                          ImGuiChildFlags_Borders)) {
                        drawInspector(*bot);
                    }
                    ImGui::EndChild();
                }
            }
        }
    }
    drawWrenchDialog(context, bot);
    endPanelPage();
}

core::Status WorldPage::requestWrench(zephyr::bot::Bot& bot, int32_t x, int32_t y, bool approach) {
    if (wrenchUntil_ != 0.0 || wrenchDialog_.sequence != 0) {
        return core::Status::ok();
    }
    const auto& world = bot.world().world();
    uint16_t itemId = 0;
    const uint64_t generation = bot.worldGeneration();
    {
        const auto lock = world.readGuard();
        if (const auto* tile = world.tile(x, y)) {
            itemId = tile->foreground != 0 ? tile->foreground : tile->background;
            if (itemId != 0 && !tile->isWrenchable(bot.items())) {
                return core::Error(core::ErrorCode::INVALID_ARGUMENT, "This block cannot be wrenched.");
            }
        }
    }
    if (itemId == 0) {
        return core::Status::ok();
    }
    const auto baseline = bot.lastDialog().sequence;
    const auto denialBaseline = bot.lastWrenchDenial().sequence;
    const auto sent = bot.wrench(x, y, approach);
    if (!sent.isOk()) {
        return sent;
    }
    wrenchX_ = x;
    wrenchY_ = y;
    wrenchPlayerNetId_ = 0;
    wrenchItemId_ = itemId;
    openWrenchDialog(bot, generation, baseline, denialBaseline);
    return sent;
}

core::Status WorldPage::requestPlayerWrench(zephyr::bot::Bot& bot, int32_t netId) {
    if (wrenchUntil_ != 0.0 || wrenchDialog_.sequence != 0) return core::Status::ok();
    if (!bot.hasWorld() || netId <= 0 || bot.players().find(netId) == nullptr) {
        return core::Error(core::ErrorCode::PLAYER_NOT_FOUND, "The player is no longer in this world.");
    }
    const auto generation = bot.worldGeneration();
    const auto baseline = bot.lastDialog().sequence;
    const auto denialBaseline = bot.lastWrenchDenial().sequence;
    const auto sent = bot.wrenchPlayer(static_cast<uint32_t>(netId));
    if (!sent.isOk()) return sent;

    wrenchPlayerNetId_ = netId;
    wrenchItemId_ = 0;
    openWrenchDialog(bot, generation, baseline, denialBaseline);
    return sent;
}

void WorldPage::openWrenchDialog(const zephyr::bot::Bot& bot, uint64_t generation,
                                 uint64_t sequence, uint64_t denialSequence) {
    wrenchBotId_ = bot.id();
    wrenchWorld_ = bot.world().name();
    wrenchWorldGeneration_ = generation;
    wrenchSequence_ = sequence;
    pendingWrenchReply_.reset();
    wrenchDenialSequence_ = denialSequence;
    wrenchUntil_ = ImGui::GetTime() + 5.0;
    waitingForFollowup_ = false;
    wrenchStatus_.clear();
    ImGui::OpenPopup(kWrenchPopup);
}

void WorldPage::drawWrenchDialog(PanelContext& context, zephyr::bot::Bot* bot) {
    if (wrenchUntil_ == 0.0 && wrenchDialog_.sequence == 0 && wrenchStatus_.empty()) return;
    const auto* viewport = ImGui::GetWindowViewport();
    const float width = std::min(textSize(TextStyle::Body) * 48.0f, viewport->WorkSize.x * 0.84f);
    const float height = std::max(1.0f, viewport->WorkSize.y - space(8));
    // The pending dialog grows when the server replies. Reapply the pivot using
    // the current size so the expanded form stays inside the viewport.
    ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0), ImVec2(width, height));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(space(6), space(5)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(space(3), space(2)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, space(2));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(17, 77, 87, 238));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(117, 202, 196, 255));
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, IM_COL32(6, 22, 29, 150));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(11, 53, 61, 155));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, IM_COL32(101, 172, 170, 255));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, IM_COL32(136, 204, 197, 255));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, IM_COL32(169, 230, 219, 255));
    const bool open = ImGui::BeginPopupModal(kWrenchPopup, nullptr,
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
    if (!open) {
        ImGui::PopStyleColor(7);
        ImGui::PopStyleVar(4);
        wrenchUntil_ = 0.0;
        waitingForFollowup_ = false;
        wrenchDialog_ = {};
        pendingWrenchReply_.reset();
        wrenchStatus_.clear();
        return;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(space(3), space(1)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, space(1));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(245, 252, 249, 255));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(12, 52, 64, 255));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(28, 80, 90, 255));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(37, 96, 103, 255));
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(19, 60, 70, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(33, 87, 95, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(12, 48, 57, 255));
    ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32(19, 60, 70, 255));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, IM_COL32(33, 87, 95, 255));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, IM_COL32(12, 48, 57, 255));
    ImGui::PushStyleColor(ImGuiCol_Separator, IM_COL32(117, 202, 196, 130));
    ImGui::PushStyleColor(ImGuiCol_CheckMark, IM_COL32(173, 231, 122, 255));

    auto* frame = ImGui::GetWindowDrawList();
    const bool sameWorld = bot != nullptr && bot->id() == wrenchBotId_ && bot->hasWorld() &&
                           bot->worldGeneration() == wrenchWorldGeneration_ &&
                           bot->world().name() == wrenchWorld_;
    bool dialogIsCurrent = false;
    bool followupTimedOut = false;
    if (!sameWorld) {
        wrenchUntil_ = 0.0;
        waitingForFollowup_ = false;
        wrenchDialog_ = {};
        pendingWrenchReply_.reset();
        wrenchStatus_ = "The bot left the world.";
    } else {
        const auto latest = bot->lastDialog();
        if (pendingWrenchReply_ && latest.sequence != wrenchDialog_.sequence) {
            pendingWrenchReply_.reset();
            wrenchStatus_ = "The server replaced this dialog before the reply was sent.";
        }
        const bool waiting = wrenchUntil_ > ImGui::GetTime();
        if (latest.sequence > wrenchSequence_ && (waiting || wrenchDialog_.sequence != 0)) {
            wrenchSequence_ = latest.sequence;
            const auto coordinateMatches = [&](const char* key, int32_t value) {
                const auto entry = std::find_if(latest.embedded.begin(), latest.embedded.end(),
                    [&](const auto& field) { return field.first == key; });
                return entry == latest.embedded.end() || entry->second == std::to_string(value);
            };
            const auto isNetId = [](const auto& field) {
                return field.first == "netID" || field.first == "netid" || field.first == "netId";
            };
            const bool hasNetId = std::any_of(latest.embedded.begin(), latest.embedded.end(), isNetId);
            const auto playerId = std::to_string(wrenchPlayerNetId_);
            const bool netIdsMatch = std::all_of(latest.embedded.begin(), latest.embedded.end(),
                [&](const auto& field) { return !isNetId(field) || field.second == playerId; });
            // Follow-ups may omit the target fields of the original wrench menu.
            const bool targetMatches = wrenchPlayerNetId_ > 0
                ? (hasNetId || waitingForFollowup_) && netIdsMatch
                : !hasNetId && coordinateMatches("tilex", wrenchX_) && coordinateMatches("tiley", wrenchY_) &&
                    coordinateMatches("x", wrenchX_) && coordinateMatches("y", wrenchY_);
            const bool matches = targetMatches && latest.name != "drop_item" &&
                latest.name != "trash_item" && (waitingForFollowup_ || latest.name != "acceptaccess");
            if (matches) {
                wrenchDialog_ = latest;
                wrenchStatus_.clear();
                wrenchUntil_ = 0.0;
                waitingForFollowup_ = false;
                ImGui::SetScrollY(0.0f);
            }
        }
        if (wrenchUntil_ > 0.0) {
            const auto denial = bot->lastWrenchDenial();
            if (denial.sequence != wrenchDenialSequence_) {
                wrenchUntil_ = 0.0;
                waitingForFollowup_ = false;
                wrenchStatus_ = denial.text;
            }
        }
        if (wrenchUntil_ > 0.0 && ImGui::GetTime() >= wrenchUntil_) {
            wrenchUntil_ = 0.0;
            followupTimedOut = waitingForFollowup_;
            if (!followupTimedOut) {
                wrenchStatus_ = wrenchPlayerNetId_ > 0 ? "No player wrench menu received."
                                                      : "No dialog received from this tile.";
            }
            waitingForFollowup_ = false;
        }
        dialogIsCurrent = wrenchDialog_.sequence != 0 && latest.sequence == wrenchDialog_.sequence &&
                   !wrenchDialog_.name.empty();
    }

    const auto close = [&] {
        pendingWrenchReply_.reset();
        wrenchUntil_ = 0.0;
        waitingForFollowup_ = false;
        wrenchDialog_ = {};
        wrenchStatus_.clear();
        ImGui::CloseCurrentPopup();
    };
    const bool hasDialog = wrenchDialog_.sequence != 0;
    const bool canReply = dialogIsCurrent && !pendingWrenchReply_;
    const auto drawIcon = [&](uint16_t itemId, float size) {
        const auto* items = bot != nullptr ? bot->items() : nullptr;
        if (context.atlas != nullptr && items != nullptr && itemId != 0) {
            auto state = AtlasTextures::EntryState::Missing;
            const auto sprite = context.atlas->acquireSprite(*items, itemId, state);
            if (sprite.ready()) {
                const auto& platform = ImGui::GetPlatformIO();
                if (platform.DrawCallback_SetSamplerNearest) frame->AddCallback(platform.DrawCallback_SetSamplerNearest);
                ImGui::Image(ImTextureRef(sprite.texture), ImVec2(size, size));
                if (platform.DrawCallback_SetSamplerLinear) frame->AddCallback(platform.DrawCallback_SetSamplerLinear);
                return true;
            }
        }
        return false;
    };
    {
        const uint16_t itemId = wrenchDialog_.iconItemId != 0 ? wrenchDialog_.iconItemId : wrenchItemId_;
        const auto* items = bot != nullptr ? bot->items() : nullptr;
        const TextStyleScope heading(TextStyle::Display);
        if (drawIcon(itemId, ImGui::GetTextLineHeight())) {
            ImGui::SameLine();
        }
        const auto* item = items != nullptr ? items->find(itemId) : nullptr;
        const std::string title = !wrenchDialog_.title.empty() ? wrenchDialog_.title
                                  : item != nullptr ? item->name
                                  : wrenchPlayerNetId_ > 0 ? "Player wrench menu" : "Wrench";
        growtopiaText(title, IM_COL32(207, 255, 237, 255));
    }
    ImGui::Separator();

    const auto dialogButton = [](const std::string& label, bool cancel, bool large = true) {
        const TextStyleScope buttonText(large ? TextStyle::H2 : TextStyle::Body);
        const ImVec2 buttonSize(0.0f, std::max(space(9), ImGui::GetFrameHeight()));
        if (cancel) return ImGui::Button(label.c_str(), buttonSize);
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(173, 231, 122, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(199, 247, 155, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(147, 205, 100, 255));
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(22, 44, 33, 255));
        const bool clicked = ImGui::Button(label.c_str(), buttonSize);
        ImGui::PopStyleColor(4);
        return clicked;
    };

    if (hasDialog) {
        ImGui::PushID(static_cast<int>(wrenchDialog_.sequence));
        const uint32_t rgb = game::colorCodeRgb(wrenchDialog_.defaultColor).value_or(0xF5FCF9);
        const ImU32 bodyColor = IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255);
        const auto drawInput = [&](zephyr::bot::DialogRequest::Field& input) {
            const TextStyleScope body(TextStyle::H2);
            const auto label = game::colorStripped(input.placeholder);
            if (input.playerPicker) {
                const auto id = label + "##" + input.callback;
                const auto players = bot != nullptr ? bot->players().snapshot()
                                                    : std::vector<const game::Player*>{};
                const auto selected = std::find_if(players.begin(), players.end(), [&](const auto* player) {
                    return player != nullptr && std::to_string(player->netId) == input.value;
                });
                const std::string preview = selected == players.end() ? label : game::colorStripped((*selected)->name);
                if (ImGui::BeginCombo(id.c_str(), preview.c_str())) {
                    if (ImGui::Selectable("None", input.value.empty())) input.value.clear();
                    for (const auto* player : players) {
                        if (player == nullptr || player->netId <= 0) continue;
                        const auto netId = std::to_string(player->netId);
                        const auto name = game::colorStripped(player->name) + "##" + netId;
                        if (ImGui::Selectable(name.c_str(), input.value == netId)) input.value = netId;
                    }
                    ImGui::EndCombo();
                }
                return;
            }
            const float shortWidth = ImGui::GetFontSize() *
                (2.5f + 0.6f * std::min<uint16_t>(input.maxLength, 12));
            const bool inlineField = input.maxLength > 0 && input.maxLength <= 12;
            if (!label.empty()) {
                const float avail = ImGui::GetContentRegionAvail().x;
                growtopiaText(input.placeholder, bodyColor);
                if (inlineField && ImGui::CalcTextSize(label.c_str()).x + shortWidth +
                                       ImGui::GetStyle().ItemSpacing.x <= avail) {
                    ImGui::SameLine();
                }
            }
            ImGuiInputTextFlags flags = input.password ? ImGuiInputTextFlags_Password : 0;
            if (input.callback == "buyamount") flags |= ImGuiInputTextFlags_CharsDecimal;
            if (textField(input.callback, input.value, {}, flags,
                          inlineField ? shortWidth : ImGui::GetContentRegionAvail().x) &&
                input.maxLength != 0 && input.value.size() > input.maxLength) {
                size_t end = input.maxLength;
                while ((static_cast<unsigned char>(input.value[end]) & 0xC0) == 0x80) --end;
                input.value.resize(end);
            }
        };
        const auto drawCheckbox = [](zephyr::bot::DialogRequest::Checkbox& check) {
            const auto label = game::colorStripped(check.label) + "##" + check.callback;
            ImGui::Checkbox(label.c_str(), &check.checked);
        };
        const auto drawAction = [&](const zephyr::bot::DialogRequest::Button& button, size_t i,
                                    bool large = true) {
            const auto label = game::colorStripped(button.label) + "##" + std::to_string(i);
            if (!dialogButton(label, false, large)) return;
            std::string fields;
            const auto add = [&](std::string_view key, std::string_view value, bool embedded = false) {
                if (key.empty() || key.find_first_of("|\r\n") != std::string_view::npos ||
                    value.find_first_of("|\r\n") != std::string_view::npos) return false;
                fields += std::string(key) + '|' + std::string(value) + (embedded ? "|\n" : "\n");
                return true;
            };
            bool valid = true;
            for (const auto& [key, value] : wrenchDialog_.embedded) valid &= add(key, value, true);
            const auto& choice = button.legacy ? button.label : button.id;
            if (!button.id.empty()) valid &= add("buttonClicked", choice);
            for (const auto& input : wrenchDialog_.inputs) {
                if (!input.playerPicker || !input.value.empty()) valid &= add(input.callback, input.value);
            }
            for (const auto& check : wrenchDialog_.checkboxes) valid &= add(check.callback, check.checked ? "1" : "0");
            if (!valid) {
                wrenchStatus_ = "Dialog fields cannot contain line breaks or |.";
                return;
            }
            pendingWrenchReply_ = std::move(fields);
        };
        using Row = zephyr::bot::DialogRequest::Row;
        bool completed = false;
        for (const auto& row : wrenchDialog_.rows) {
            if (wrenchDialog_.sequence == 0) break;
            switch (row.kind) {
            case Row::Kind::Text: {
                const TextStyleScope body(row.large ? TextStyle::H1 : TextStyle::H2);
                if (drawIcon(row.icon, ImGui::GetTextLineHeight())) ImGui::SameLine();
                growtopiaText(row.text, bodyColor);
                break;
            }
            case Row::Kind::Spacer:
                ImGui::Dummy(ImVec2(0.0f, space(row.large ? 4 : 2)));
                break;
            case Row::Kind::Input:
                ImGui::BeginDisabled(!canReply);
                drawInput(wrenchDialog_.inputs[row.index]);
                ImGui::EndDisabled();
                break;
            case Row::Kind::Checkbox:
                ImGui::BeginDisabled(!canReply);
                drawCheckbox(wrenchDialog_.checkboxes[row.index]);
                ImGui::EndDisabled();
                break;
            case Row::Kind::Button:
                ImGui::BeginDisabled(!canReply);
                if (drawIcon(row.icon, space(7))) ImGui::SameLine();
                drawAction(wrenchDialog_.buttons[row.index], row.index, row.large);
                ImGui::EndDisabled();
                break;
            }
        }
        if (wrenchDialog_.rows.empty()) {
            if (!wrenchDialog_.displayText.empty()) {
                const TextStyleScope body(TextStyle::H2);
                growtopiaText(wrenchDialog_.displayText, bodyColor);
            }
            ImGui::BeginDisabled(!canReply);
            for (auto& input : wrenchDialog_.inputs) drawInput(input);
            for (auto& check : wrenchDialog_.checkboxes) drawCheckbox(check);
            ImGui::EndDisabled();
        }
        ImGui::Spacing();
        const std::string cancel = game::colorStripped(wrenchDialog_.cancelLabel);
        const bool showClose = !cancel.empty() || wrenchDialog_.quickExit ||
                               wrenchDialog_.buttons.empty() || !canReply;
        bool haveFooterButton = false;
        if (!completed && wrenchDialog_.sequence != 0 && showClose) {
            completed = dialogButton(cancel.empty() ? "Close##cancel" : cancel + "##cancel", true);
            haveFooterButton = true;
        }
        const auto& buttons = wrenchDialog_.buttons;
        ImGui::BeginDisabled(!canReply);
        for (size_t i = 0; i < buttons.size() && !completed && wrenchDialog_.sequence != 0; ++i) {
            if (!buttons[i].footer && !wrenchDialog_.rows.empty()) continue;
            const float remaining = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x -
                                    ImGui::GetItemRectMax().x;
            {
                const TextStyleScope buttonText(TextStyle::H2);
                const float need = ImGui::CalcTextSize(game::colorStripped(buttons[i].label).c_str()).x +
                                   2 * ImGui::GetStyle().FramePadding.x + ImGui::GetStyle().ItemSpacing.x;
                if (haveFooterButton && need <= remaining) ImGui::SameLine();
            }
            drawAction(buttons[i], i);
            haveFooterButton = true;
        }
        ImGui::EndDisabled();
        ImGui::PopID();
        if (completed) close();
        if (!dialogIsCurrent && hasDialog) ImGui::TextUnformatted("This dialog is no longer active.");
    }
    if (wrenchUntil_ > 0.0) {
        ImGui::TextUnformatted("Waiting for server dialog...");
    }
    if (!wrenchStatus_.empty()) growtopiaText(wrenchStatus_, IM_COL32(255, 214, 136, 255));
    if (followupTimedOut || (!hasDialog && dialogButton("Close##wrench_dialog", true)) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) close();
    if (dialogIsCurrent && pendingWrenchReply_) {
        const auto denialBaseline = bot->lastWrenchDenial().sequence;
        const auto sent = bot->replyToWrenchDialog(wrenchDialog_.sequence, *pendingWrenchReply_);
        if (bot::pacedOut(sent)) {
            wrenchStatus_ = "Waiting for the next tile action...";
        } else {
            pendingWrenchReply_.reset();
            if (sent.isOk()) {
                wrenchSequence_ = wrenchDialog_.sequence;
                wrenchDialog_.sequence = 0;
                wrenchDenialSequence_ = denialBaseline;
                wrenchUntil_ = ImGui::GetTime() + 5.0;
                waitingForFollowup_ = true;
                wrenchStatus_.clear();
                ImGui::SetScrollY(0.0f);
            } else {
                wrenchStatus_ = sent.error().toString();
            }
        }
    }
    ImGui::PopStyleColor(12);
    ImGui::PopStyleVar(3);
    ImGui::EndPopup();
    ImGui::PopStyleColor(7);
    ImGui::PopStyleVar(4);
}

void WorldPage::drawToolbar(PanelContext& context, zephyr::bot::Bot& bot) {
    const game::World& world = bot.world().world();

    if (beginToolbarRow("world_toolbar")) {
        // Whether a click may break the block in the way. Off by default: the
        // bot would punch the wall in front of it, and a bot that keeps
        // punching a tile the server refuses to break is what the anti-cheat
        // reads as an attack -- it cost the owner an account.
        bool dig = bot.digThroughBlocks();
        if (toggleSwitch("world_dig_through", "Dig through blocks", dig,
                         toggleSwitchWidth("Dig through blocks"))) {
            bot.setDigThroughBlocks(dig);
            if (context.app != nullptr && context.app->bots != nullptr) {
                static_cast<void>(context.app->bots->save());
            }
        }
        setTooltip("Let a click break the block that is in the way. Off by default: "
                   "the bot punches the wall, and a bot that keeps punching a tile the "
                   "server ignores is what the anti-cheat reads as an attack.");

        // Warp belongs where the world is looked at. Its destination is still the
        // user's; the bot detail strip carries the same verb for a fixed page.
        if (warpBotId_ != bot.id()) {
            warpBotId_ = bot.id();
            warpWorld_ = bot.config().world;
        }
        ImGui::SameLine(0.0f, space(4));
        textField("world_warp_target", warpWorld_, "World to enter", 0, space(40));
        ImGui::SameLine();
        if (actionButton(icon::World, "Warp", !warpWorld_.empty(), "Enter this world", 0, 0.0f,
                         ButtonVariant::Primary)) {
            const core::Status status = bot.warp(warpWorld_, true);
            walkStatus_ = status.isOk() ? "warp requested to " + warpWorld_
                                        : status.error().toString();
            walkStatusKind_ = status.isOk() ? StatusKind::Success : StatusKind::Warning;
        }

        // One View menu instead of a row of checkboxes that vanished when the
        // window was too narrow: a hidden control is worse than a nested one.
        const ImGuiStyle& style = ImGui::GetStyle();
        const float right = ImGui::GetContentRegionMax().x;
        const std::string viewLabel = icon::label(icon::CaretDown, "View");
        const float menuWidth =
            ImGui::CalcTextSize(viewLabel.c_str()).x + style.FramePadding.x * 2.0f + 10.0f;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), right - menuWidth));
        if (ImGui::Button(viewLabel.c_str(), ImVec2(menuWidth, 0.0f))) {
            ImGui::OpenPopup("##world_view_menu");
        }
        if (ImGui::BeginPopup("##world_view_menu", ImGuiWindowFlags_NoMove)) {
            // First: it changes what the other entries mean. Grid has nothing to
            // draw while this is on, so it is disabled rather than silently
            // overridden by the page.
            ImGui::Checkbox("Game look", &gameLook_);
            setTooltip("Draw the map the way the game client does: black backdrop, the world's "
                       "weather behind the tiles, and no grid or coordinate readout");
            ImGui::BeginDisabled(gameLook_);
            ImGui::Checkbox("Grid", &showGrid_);
            if (gameLook_) {
                ImGui::SameLine();
                ImGui::TextDisabled("(hidden)");
            }
            ImGui::EndDisabled();
            ImGui::Checkbox("Players", &showPlayers_);
            ImGui::Checkbox("Drops", &showDrops_);
            ImGui::Checkbox("Walkable", &showWalkable_);
            if (context.app != nullptr &&
                ImGui::Checkbox("Simplified world rendering", &context.performanceMode)) {
                persistBool(*context.app, "appearance.performance_mode", context.performanceMode);
            }
            ImGui::Separator();
            ImGui::Checkbox("Tile inspector", &showInspector_);
            ImGui::Separator();
            // The world blob names its weather, and that is what decides the sky
            // the game look paints -- or why it paints nothing. An id above the
            // client's own enum still prints, as "weather 91".
            {
                const uint16_t weather =
                    world.currentWeather() != 0 ? world.currentWeather() : world.baseWeather();
                ImGui::TextDisabled("weather  %s", game::weatherTypeName(weather).c_str());
                setTooltip("weather id " + std::to_string(weather) +
                           " from the world file (base " + std::to_string(world.baseWeather()) +
                           "); the backdrop is a tint, not the retail renderer's own art");
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Fit / recentre")) {
                state_.panX = 0.0f;
                state_.panY = 0.0f;
                state_.zoomFactor = 1.0f;
            }
            ImGui::EndPopup();
        }
    }
    endToolbarRow();

    // The outcome of the last click-to-walk, when there was one. A successful
    // request says nothing at all: the bot visibly moves, and a line per click
    // would be noise.
    if (!walkStatus_.empty()) {
        coloredText(walkStatus_, walkStatusKind_);
    }

    // Diagnostics, only when there is something true to report.
    if (context.atlas != nullptr) {
        const AtlasTextures& atlas = *context.atlas;
        if (!spritesAvailable(atlas)) {
            coloredText(std::string("no sprite atlases available; tiles are drawn as blocks "
                                    "carrying their real item id. Set the install directory in the "
                                    "Database page's Game assets section."),
                         StatusKind::Warning);
        } else {
            badge(atlasStateLabel(atlas), atlasStateKind(atlas));
            ImGui::SameLine();
            mutedText(std::to_string(atlas.residentCount()) + " atlases resident, " +
                      std::to_string(atlas.queuedCount()) + " queued");
            const std::vector<std::string> missing = atlas.failures();
            if (!missing.empty()) {
                ImGui::SameLine();
                coloredText(std::to_string(missing.size()) + " unreadable", StatusKind::Warning);
                if (ImGui::IsItemHovered()) {
                    setTooltip("missing: " + [&missing] {
                        std::string joined;
                        for (const std::string& name : missing) {
                            if (!joined.empty()) {
                                joined += ", ";
                            }
                            joined += name;
                        }
                        return joined;
                    }());
                }
            }
        }
    }
}

void WorldPage::drawInspector(zephyr::bot::Bot& bot) {
    const game::World& world = bot.world().world();
    const game::ItemDatabase* items = world.items();

    // The hovered tile while the pointer is over the map, otherwise the one
    // that was clicked. Both are real coordinates; neither is ever invented.
    int32_t x = state_.hoverX;
    int32_t y = state_.hoverY;
    bool hovered = world.inBounds(x, y);

    if (!hovered) {
        x = state_.selectedX;
        y = state_.selectedY;
    }

    if (!world.inBounds(x, y)) {
        emptyState("No tile selected");
        return;
    }

    const game::Tile* tile = world.tile(x, y);
    if (tile == nullptr) {
        mutedText("That tile is outside the world");
        return;
    }

    sectionHeader(std::string(hovered ? "Hovering " : "Tile ") + std::to_string(x) + ", " +
                   std::to_string(y));
    const auto itemRow = [&](const char* label, uint16_t id) {
        if (id == 0) {
            return;
        }
        const std::string name = items != nullptr ? items->nameOf(id) : std::string();
        propertyRow(label, "#" + std::to_string(id) + (name.empty() ? "" : "  " + name));
    };
    itemRow("background", tile->background);
    itemRow("foreground", tile->foreground);
    if (tile->hasExtra()) {
        propertyRow("object", std::string(tile->extraName()));
        if (tile->objectData != 0) {
            propertyRow("object data", std::to_string(tile->objectData));
        }
    }
    static const char* kHexDigits = "0123456789ABCDEF";
    std::string flagHex;
    for (int shift = 12; shift >= 0; shift -= 4) {
        flagHex.push_back(kHexDigits[(tile->flags >> shift) & 0xF]);
    }
    propertyRow("flags", "0x" + flagHex);
    if (tile->hasParent()) {
        propertyRow("parent tile", std::to_string(tile->parent));
    }
    if (tile->isFlippedX()) {
        propertyRow("mirrored", "yes");
    }
    propertyRow("walkable", bot.world().isWalkable(x, y) ? "yes" : "no");
    if (tile->isSign() && !tile->signText.empty()) {
        propertyRow("sign", tile->signText);
    }
    if (tile->isSeed()) {
        propertyRow("seed age", std::to_string(tile->seedAge));
    }

    const std::vector<int32_t> occupants = bot.players().playersAt(x, y);
    if (!occupants.empty()) {
        ImGui::Separator();
        sectionHeader("Players here");
        for (const int32_t netId : occupants) {
            const game::Player* player = bot.players().find(netId);
            if (player != nullptr) {
                ImGui::TextUnformatted(player->name.c_str());
                setTooltip(player->name);
                ImGui::SameLine();
                mutedText("#" + std::to_string(netId));
            }
        }
    }

    // Anything actually on the floor of this tile, from the dropped item list.
    const std::vector<game::DroppedItem> drops = world.droppedItems();
    bool anyDrop = false;
    for (const game::DroppedItem& drop : drops) {
        if (drop.tileX() == x && drop.tileY() == y) {
            if (!anyDrop) {
                ImGui::Separator();
                sectionHeader("Dropped here");
                anyDrop = true;
            }
            const std::string name = items != nullptr ? items->nameOf(drop.itemId) : std::string();
            propertyRow("#" + std::to_string(drop.itemId) + " x" + std::to_string(drop.count),
                        name);
        }
    }
}

void WorldPage::drawAssetStatus(PanelContext& context) {
    if (context.atlas == nullptr || context.app == nullptr) {
        return;
    }
    const game::AssetProbe& assets = context.app->assets;
    if (!assets.root.empty() && assets.itemsPath.empty()) {
        coloredText("No items.dat under " + assets.root +
                        "; item names and sprites are unavailable",
                    StatusKind::Warning);
    } else if (assets.root.empty()) {
        const std::vector<std::string> tried = game::candidateAssetRoots();
        std::string first;
        for (const std::string& path : tried) {
            if (!first.empty()) {
                first += ", ";
            }
            first += path;
        }
        if (!first.empty()) {
            mutedText("Searched: " + first);
        }
    }
}

} // namespace zephyr::ui
