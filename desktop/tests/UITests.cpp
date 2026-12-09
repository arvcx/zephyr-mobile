#include "TestHarness.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <array>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <chrono>

#include <imgui.h>
#include <imgui_internal.h>
#include <enet/enet.h>

#include <algorithm>
#include <cmath>
#include <vector>
#include <zlib.h>

#include "UI/UIChrome.hpp"
#include "UI/FramePacing.hpp"
#include "UI/UIIcons.hpp"
#include "UI/UIManager.hpp"
#include "UI/UITheme.hpp"

#include "Core/License.hpp"
#include "Core/AppContext.hpp"
#include "Bot/BotManager.hpp"
#include "Core/Storage.hpp"
#include "Core/TaskManager.hpp"
#include "Network/HttpClient.hpp"
#include "Network/LicenseService.hpp"
#include "Protocol/GameUpdatePacket.hpp"
#include "Protocol/Serialization.hpp"
#include "Scripting/LuaManager.hpp"
#include "UI/Components/DataTable.hpp"
#include "UI/Components/ScriptEditor.hpp"
#include "UI/Components/ThemeSelector.hpp"
#include "UI/Components/WorldCanvas.hpp"
#include "UI/Login/GrowIdGenerator.hpp"
#include "UI/Login/LoginController.hpp"
#include "UI/Login/LoginState.hpp"
#include "UI/Login/LoginView.hpp"
#include "UI/Panels/AccountFile.hpp"
#include "UI/Panels/BotDetailPanel.hpp"
#include "UI/Panels/BotStatusText.hpp"
#include "UI/Panels/BotsPanel.hpp"
#include "UI/Panels/FleetPanel.hpp"
#include "UI/Panels/PlayerPanel.hpp"
#include "UI/Panels/ProxyPanel.hpp"
#include "UI/Panels/WorldPage.hpp"
#include "UI/UIWidgets.hpp"
#include "UI/Login/BrowserSignIn.hpp"
#include "UI/Login/TemporaryBrowserProfile.hpp"
#include "UI/Panels/ConsolePanel.hpp"
#include "UI/Panels/ScriptPanel.hpp"
#include "UI/Login/CdpWebSocket.hpp"

// Widget tests, driven through a real ImGui context with no window.
//
// The bug these exist for: panels called ImGui::InputText with a std::string's
// data() and capacity(). ImGui writes into the buffer it is handed and never
// updates the string's size, so the text appeared in the widget while the string
// still read as empty. The bot form's Create button stayed disabled and the
// panel said "Enter a Grow ID and a password" no matter what was typed — with no
// error, no assertion and nothing in a log to explain it.
//
// A source scan catches the mistake but cannot prove the fix, and a unit test of
// the string cannot see it at all. Only this can: build a frame, type into the
// widget the way a keyboard does, and read the string back.
//
// The one thing that matters about the harness: the same body runs on every
// frame, in the same window, with the same widget id. ImGui tracks the focused
// widget by that id, so a body that only draws once — or that draws into a
// different window to "set up focus" — leaves the widget unfocused and the typed
// characters go nowhere. That is what made the first version of this file pass
// nothing.

using namespace zephyr::ui;

namespace zephyr::ui {

struct UIManagerTestAccess {
    static void applyPendingTheme(UIManager& manager) { manager.applyPendingTheme(); }
};

struct WorldPageTestAccess {
    static void drawWaitingWrench(WorldPage& page, PanelContext& context, bool open) {
        if (open) {
            page.wrenchUntil_ = ImGui::GetTime() + 5.0;
            ImGui::OpenPopup("##world_wrench");
        }
        page.drawWrenchDialog(context, nullptr);
    }

    static void fillLongWrench(WorldPage& page, const bot::Bot& bot) {
        page.wrenchBotId_ = bot.id();
        page.wrenchWorld_ = bot.world().name();
        page.wrenchWorldGeneration_ = bot.worldGeneration();
        page.wrenchDialog_.sequence = 1;
        page.wrenchDialog_.title = "Edit World Lock";
        for (int i = 0; i < 32; ++i) {
            const std::string label = "Option " + std::to_string(i);
            page.wrenchDialog_.checkboxes.push_back({label, label, false});
        }
    }

    static void waitForWrench(WorldPage& page, const bot::Bot& bot) {
        page.wrenchBotId_ = bot.id();
        page.wrenchWorld_ = bot.world().name();
        page.wrenchWorldGeneration_ = bot.worldGeneration();
        page.wrenchDenialSequence_ = bot.lastWrenchDenial().sequence;
        page.wrenchUntil_ = ImGui::GetTime() + 5.0;
        ImGui::OpenPopup("##world_wrench");
    }

    static std::string_view wrenchStatus(const WorldPage& page) { return page.wrenchStatus_; }

    static void waitForPlayerWrench(WorldPage& page, const bot::Bot& bot, int32_t netId) {
        page.wrenchPlayerNetId_ = netId;
        page.openWrenchDialog(bot, bot.worldGeneration(), bot.lastDialog().sequence,
                              bot.lastWrenchDenial().sequence);
    }

    static const bot::DialogRequest& wrenchDialog(const WorldPage& page) { return page.wrenchDialog_; }
};

} // namespace zephyr::ui

namespace {

/// One ImGui context for the whole suite: ImGui keeps global state, and a second
/// context without a matching destroy asserts.
struct ImGuiFixture {
    ImGuiFixture() {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1024.0f, 768.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        ImGui::StyleColorsDark();

        // A font has to exist and the atlas has to be built, or NewFrame asserts
        // and then dereferences a null builder. This ImGui version has the atlas
        // built by the renderer backend, which there is not here, so it is built
        // by hand. The embedded font is never uploaded: nothing is drawn.
        io.Fonts->AddFontDefault();
        unsigned char* pixels = nullptr;
        int width = 0;
        int height = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        io.Fonts->SetTexID(static_cast<ImTextureID>(1));
    }

    ~ImGuiFixture() { ImGui::DestroyContext(); }

    /// Installs the body every frame will draw. Widget focus is what the body
    /// establishes, so this is the only way to run one.
    void run(std::function<void()> body, int frames = 1) {
        for (int i = 0; i < frames; ++i) {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
            ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
            ImGui::Begin("test", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoSavedSettings);
            body();
            ImGui::End();
            ImGui::Render();
        }
    }

    void dragTitleBar(const ImGuiWindow& window, const std::function<void()>& draw) {
        const ImVec2 start = window.TitleBarRect().GetCenter();
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(start.x, start.y);
        run(draw, 2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        run(draw);
        io.AddMousePosEvent(start.x + 45.0f, start.y + 30.0f);
        run(draw, 2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        run(draw);
    }

    /// Queues characters the way a keyboard backend does.
    ///
    /// The characters land two frames later, not one. Focusing a widget takes a
    /// frame to register as active, and only an active widget drains the queue —
    /// so queueing during frame N lands on frame N+2. Getting this off by one
    /// looks exactly like a broken widget, and cost an hour.
    static void type(const char* text) { ImGui::GetIO().AddInputCharactersUTF8(text); }

    /// Draws one frame to establish focus, queues `text`, then draws frames until
    /// the characters have been consumed and the widget has reported the edit.
    template <typename Draw>
    void typeAndSettle(const char* text, Draw draw) {
        run(draw, 1);   // activate
        type(text);
        run(draw, 2);   // the queue is drained on the second frame
        run(draw, 1);   // and the edit is reported on the frame after that
    }
};

/// A body that draws `field` and focuses it on the first frame only. Focusing
/// every frame would fight ImGui's own state; focusing once is what a user does
/// by clicking into the box.
template <typename Draw>
std::function<void()> focusing(Draw draw) {
    bool first = true;
    return [draw, first]() mutable {
        draw();
        if (first) {
            ImGui::SetKeyboardFocusHere(-1);
            first = false;
        }
    };
}

/// Real items.dat and world bytes for renderer regressions. Both parsers keep
/// the fixture on the game's item and tile flags.
void writeItemName(zephyr::protocol::ByteWriter& writer, uint32_t id, const char* name) {
    constexpr char key[] = "PBG892FXX982ABC*";
    const std::string text(name);
    writer.writeU16(static_cast<uint16_t>(text.size()));
    for (size_t i = 0; i < text.size(); ++i) {
        writer.writeU8(static_cast<uint8_t>(text[i] ^ key[(id % 16 + i) % 16]));
    }
}

void writeEmptyString(zephyr::protocol::ByteWriter& writer) {
    writer.writeU16(0);
}

struct TemporaryDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("zephyr-ui-renderer-" + std::to_string(std::rand()));
    TemporaryDirectory() { std::filesystem::create_directories(path / "cache/game"); }
    ~TemporaryDirectory() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};

void writeColourAtlas(const std::filesystem::path& path, bool bottomUp) {
    // A 2x2 cell, two opaque-weighted hues. Transparent pixels must not dilute
    // the sampled colour, and the source's bottom-up order must be preserved.
    const std::array<uint8_t, 16> rgba = bottomUp
        ? std::array<uint8_t, 16>{0, 255, 0, 128, 255, 0, 0, 255, 0, 0, 0, 0, 0, 0, 0, 0}
        : std::array<uint8_t, 16>{255, 0, 0, 255, 0, 255, 0, 127, 0, 0, 0, 0, 0, 0, 0, 0};
    std::vector<uint8_t> raw(124, 0);
    std::memcpy(raw.data(), "RTTXTR", 6);
    raw[6] = 1;
    raw[8] = 2; raw[12] = 2; raw[28] = 1;
    std::uint32_t format = 5121;
    std::memcpy(raw.data() + 16, &format, 4);
    raw[32] = 1;
    raw[100] = 2; raw[104] = 2;
    std::uint32_t length = 16;
    std::memcpy(raw.data() + 108, &length, 4);
    raw.insert(raw.end(), rgba.begin(), rgba.end());
    uLongf compressedSize = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> compressed(compressedSize);
    LUM_CHECK_EQ(compress(compressed.data(), &compressedSize, raw.data(),
                          static_cast<uLong>(raw.size())),
                 Z_OK);
    compressed.resize(compressedSize);
    std::vector<uint8_t> packed(32, 0);
    std::memcpy(packed.data(), "RTPACK", 6);
    packed[6] = 1; packed[16] = 1;
    std::memcpy(packed.data() + 8, &compressedSize, 4);
    const std::uint32_t rawSize = static_cast<std::uint32_t>(raw.size());
    std::memcpy(packed.data() + 12, &rawSize, 4);
    packed.insert(packed.end(), compressed.begin(), compressed.end());
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(packed.data()), packed.size());
    LUM_CHECK(file.good());
}

std::unique_ptr<zephyr::game::ItemDatabase> rendererItems(uint32_t wrenchableId = 0) {
    zephyr::protocol::ByteWriter writer;
    writer.writeU16(11);
    writer.writeU32(5);
    for (uint32_t id : {2u, 3u, 36u, 4u, 32u}) {
        // Each item names its own sheet: the seed's tree composite reads
        // tiles_page1 (kTreeAtlas) whatever the item says, so the plain dirt
        // block is kept on another page or the two routes cannot be told apart.
        const char* sheet = id == 3 ? "tiles_page1.rttex"
                            : id == 36 ? "player_shirt.rttex"
                            : id == 32 ? "wrench_test.rttex" : "tiles_page2.rttex";
        const size_t sheetLength = std::strlen(sheet);
        writer.writeU32(id);
        writer.writeU16(id == wrenchableId ? zephyr::game::itemFlags::kWrenchable : 0);
        writer.writeU8(id == 3 ? zephyr::game::itemType::kSeed
                               : id == 36 ? zephyr::game::itemType::kClothing
                               : id == 32 ? zephyr::game::itemType::kWrench
                                          : zephyr::game::itemType::kForegroundBlock);
        writer.writeU8(0);
        writeItemName(writer, id, id == 3 ? "Dirt Seed" : "Dirt");
        writer.writeU16(static_cast<uint16_t>(sheetLength));
        writer.writeBytes(sheet, sheetLength);
        writer.writeU32(0);
        writer.writeU8(0);
        writer.writeU32(0);
        writer.writeU8(0);
        writer.writeU8(0);
        writer.writeU8(0);
        writer.writeU8(0);
        writer.writeU8(0);
        writer.writeU8(6);
        writer.writeU32(0);
        writer.writeU8(id == 36 ? zephyr::game::clothingSlot::kShirt : 0);
        writer.writeU16(0);
        writer.writeU8(0);
        writeEmptyString(writer);
        writer.writeU32(0);
        writer.writeU32(0);
        for (int i = 0; i < 4; ++i) {
            writeEmptyString(writer);
        }
        writer.writeU8(1);
        writer.writeU8(2);
        writer.writeU8(3);
        writer.writeU8(4);
        writer.writeU32(0xFFFFFFFFu);
        writer.writeU32(0xFFFFFFFFu);
        writer.writeU32(0);
        writer.writeU32(60);
        writer.writeU16(0);
        writer.writeU16(0);
        for (int i = 0; i < 3; ++i) {
            writeEmptyString(writer);
        }
        for (int i = 0; i < 80; ++i) {
            writer.writeU8(0);
        }
        writeEmptyString(writer);
    }
    const std::vector<uint8_t> bytes = writer.take();
    auto items = std::make_unique<zephyr::game::ItemDatabase>();
    LUM_CHECK(items->loadFromBuffer(bytes).isOk());
    return items;
}

void loadRendererWorld(zephyr::bot::Bot& bot, std::string_view name = "TEST") {
    zephyr::protocol::ByteWriter writer;
    writer.writeU16(zephyr::game::kMinMapVersion);
    writer.writeU32(0);
    writer.writeU16(static_cast<uint16_t>(name.size()));
    writer.writeBytes(name.data(), name.size());
    writer.writeU32(4);
    writer.writeU32(4);
    writer.writeU32(16);
    for (int i = 0; i < 5; ++i) {
        writer.writeU8(0);
    }
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            // (0,0) is a freshly planted seed, (1,0) is the same seed grown
            // into a crop. The two take different sprite routes, which is
            // what the assertion below pins.
            const bool seedTile = y == 0 && (x == 0 || x == 1);
            writer.writeU16(seedTile ? 3 : 2);
            writer.writeU16(0);
            writer.writeU16(0);
            writer.writeU16(y == 0 && x == 0 ? zephyr::game::tileFlags::kIsSeedling : 0);
        }
    }
    for (int i = 0; i < 12; ++i) {
        writer.writeU8(0);
    }
    writer.writeU32(1);
    writer.writeU32(1);
    writer.writeU16(2);
    writer.writeF32(72.0f);
    writer.writeF32(112.0f);
    writer.writeU8(1);
    writer.writeU8(0);
    writer.writeU32(1);
    writer.writeU16(0);
    writer.writeU8(0);
    writer.writeU8(0);
    writer.writeU16(0);
    const std::vector<uint8_t> bytes = writer.take();
    LUM_CHECK(bot.loadWorldData(bytes).isOk());
}

} // namespace

LUM_TEST(BotsPanel, addBotModalGrowsOnlyWhenAdvancedOptionsOpen) {
    ImGuiFixture imgui;
    zephyr::core::AppContext app;
    app.bots = std::make_shared<zephyr::bot::BotManager>(nullptr, nullptr, &app.items);
    PanelContext context;
    context.app = &app;
    zephyr::ui::BotsPanel panel;
    const auto draw = [&] { panel.draw(context, nullptr); };
    imgui.run(draw);

    constexpr const char* modalName = "Add bot##add_bot_modal";
    imgui.run([&] {
        ImGui::PushID("bots_workspace");
        const ImGuiID workspaceId = ImGui::GetID("##page");
        ImGui::PopID();
        const auto& windows = ImGui::GetCurrentContext()->Windows;
        const auto workspace = std::find_if(windows.begin(), windows.end(),
            [workspaceId](const ImGuiWindow* window) { return window->ChildId == workspaceId; });
        LUM_CHECK(workspace != windows.end());
        if (workspace != windows.end()) ImGui::OpenPopup((*workspace)->GetID(modalName));
        draw();
    });
    imgui.run(draw, 3);
    auto* modal = ImGui::FindWindowByName(modalName);
    LUM_CHECK(modal != nullptr && modal->Active);
    if (modal == nullptr || !modal->Active) return;
    const ImVec2 modalPosition = modal->Pos;
    imgui.dragTitleBar(*modal, draw);
    LUM_CHECK_EQ(modal->Pos.x, modalPosition.x);
    LUM_CHECK_EQ(modal->Pos.y, modalPosition.y);

    const float compactHeight = modal->Size.y;
    LUM_CHECK(compactHeight < 310.0f);
    LUM_CHECK_EQ(modal->ScrollMax.y, 0.0f);

    const ImGuiID tabBarId = modal->GetID("##add_bot_modes");
    const ImGuiID singleTabId = ImHashStr("Single bot", 0, tabBarId);
    modal->StateStorage.SetInt(ImHashStr("Advanced", 0, singleTabId), 1);
    imgui.run(draw, 3);
    LUM_CHECK(modal->Size.y > compactHeight);
}

LUM_TEST(BotDetailPanel, mainShowsFourPanelsInTwoRows) {
    ImGuiFixture fixture;
    ImGui::GetIO().DisplaySize.y = 420.0f;
    zephyr::core::AppContext app;
    app.bots = std::make_shared<zephyr::bot::BotManager>(nullptr, nullptr, &app.items);
    zephyr::bot::BotConfig config;
    config.name = "Test bot";
    config.username = "testbot";
    const auto created = app.bots->create(config);
    LUM_CHECK(created.hasValue());
    if (!created.hasValue()) return;
    PanelContext context;
    context.app = &app;
    context.selectedBotId = created.value();
    zephyr::ui::BotDetailPanel panel;
    fixture.run([&] { panel.draw(context, true); }, 3);

    const auto child = [](std::string_view name) -> ImGuiWindow* {
        for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
            if (window->Active && std::string_view(window->Name).find(name) != std::string_view::npos)
                return window;
        }
        return nullptr;
    };
    const auto* info = child("##bot_information");
    const auto* move = child("##bot_movement");
    const auto* prefs = child("##bot_preferences");
    const auto* intervals = child("##bot_intervals");
    LUM_CHECK(info && move && prefs && intervals);
    if (!(info && move && prefs && intervals)) return;
    LUM_CHECK_EQ(info->Pos.y, move->Pos.y);
    LUM_CHECK_EQ(prefs->Pos.y, intervals->Pos.y);
    LUM_CHECK_EQ(prefs->Pos.x, info->Pos.x);
    LUM_CHECK_EQ(intervals->Pos.x, move->Pos.x);
    LUM_CHECK(move->Pos.x > info->Pos.x && prefs->Pos.y > info->Pos.y);
    LUM_CHECK(prefs->Flags & ImGuiWindowFlags_NoScrollWithMouse);
    LUM_CHECK(intervals->Flags & ImGuiWindowFlags_NoScrollWithMouse);

    auto* intervalBody = child(std::string(intervals->Name) + "/##body");
    LUM_CHECK(intervalBody != nullptr);
    if (intervalBody == nullptr) return;
    LUM_CHECK(intervalBody->ParentWindow == intervals);
    LUM_CHECK(intervalBody->Pos.y > intervals->Pos.y);
    LUM_CHECK(intervalBody->ScrollMax.y > 0.0f);
    const float bodyY = intervalBody->Pos.y;
    ImGui::SetScrollY(intervalBody, intervalBody->ScrollMax.y);
    fixture.run([&] { panel.draw(context, true); }, 1);
    LUM_CHECK(intervalBody->Scroll.y > 0.0f);
    LUM_CHECK_EQ(intervalBody->Pos.y, bodyY);
    LUM_CHECK_EQ(intervals->Scroll.y, 0.0f);
}

LUM_TEST(BotDetailPanel, automationShowsModuleRailAndStacksOnNarrowWindows) {
    ImGuiFixture fixture;
    zephyr::core::AppContext app;
    app.bots = std::make_shared<zephyr::bot::BotManager>(nullptr, nullptr, &app.items);
    const auto created = app.bots->create(zephyr::bot::BotConfig{.name = "Test bot"});
    LUM_CHECK(created.hasValue());
    if (!created.hasValue()) return;
    PanelContext context;
    context.app = &app;
    context.selectedBotId = created.value();
    zephyr::ui::BotDetailPanel panel;
    const auto draw = [&] { panel.draw(context, true); };
    const auto child = [](std::string_view name) -> ImGuiWindow* {
        for (auto* window : ImGui::GetCurrentContext()->Windows) {
            if (window->Active && std::string_view(window->Name).find(name) != std::string_view::npos)
                return window;
        }
        return nullptr;
    };
    fixture.run(draw, 3);
    auto* tabs = child("##botdetailtabs");
    LUM_CHECK(tabs != nullptr);
    if (tabs == nullptr) return;
    ImGui::ActivateItemByID(tabs->GetID("###Automation"));
    fixture.run(draw, 3);
    auto* rail = child("##automation_sections");
    LUM_CHECK(rail != nullptr && child("##automation_details") != nullptr);
    if (rail == nullptr) return;
    ImGui::ActivateItemByID(rail->GetID("Cook"));
    fixture.run(draw, 3);
    const auto* setup = child("##automation_details");
    LUM_CHECK(setup != nullptr && setup->Pos.x > rail->Pos.x);
    ImGui::ActivateItemByID(rail->GetID("Crime"));
    fixture.run(draw, 3);
    LUM_CHECK(!zephyr::bot::AutomationManager::disabledReason("auto-crime").empty());
    LUM_CHECK(child("crime_villains") == nullptr);
    auto* crime = child("##automation_details");
    LUM_CHECK(crime != nullptr);
    if (crime != nullptr) {
        // Live controls must not queue a task without a world/inventory/dialog.
        ImGui::ActivateItemByID(crime->GetID("Start"));
        fixture.run(draw, 3);
        LUM_CHECK(app.bots->find(created.value())->automation()->idle());
    }
    ImGui::SetScrollY(rail, rail->ScrollMax.y);
    fixture.run(draw, 3);
    ImGui::ActivateItemByID(rail->GetID("Factory"));
    fixture.run(draw, 3);
    auto* factoryDetails = child("##auto_controls");
    LUM_CHECK(factoryDetails != nullptr);
    if (factoryDetails != nullptr) {
        const auto cardId = ImHashStr("##card", 0, factoryDetails->GetID("factory_setup"));
        ImGuiWindow* factoryCard = nullptr;
        for (auto* window : ImGui::GetCurrentContext()->Windows)
            if (window->Active && window->ChildId == cardId) factoryCard = window;
        LUM_CHECK(factoryCard != nullptr);
        if (factoryCard != nullptr) {
            ImGui::ActivateItemByID(factoryCard->GetID("enable_factory"));
            fixture.run(draw, 3);
            LUM_CHECK(app.bots->find(created.value())->automation()->idle());
        }
    }
    ImGui::SetScrollY(rail, 0.0f);
    fixture.run(draw, 3);
    ImGui::ActivateItemByID(rail->GetID("Fish"));
    fixture.run(draw, 3);
    LUM_CHECK(child("##automation_details") != nullptr);
    ImGui::SetScrollY(rail, rail->ScrollMax.y);
    fixture.run(draw, 3);
    ImGui::ActivateItemByID(rail->GetID("Malady"));
    fixture.run(draw, 3);
    auto* controls = child("##auto_controls");
    LUM_CHECK(controls != nullptr);
    if (controls != nullptr) {
        const auto cardId = ImHashStr("##card", 0, controls->GetID("active_malady"));
        bool maladyVisible = false;
        for (auto* window : ImGui::GetCurrentContext()->Windows)
            maladyVisible |= window->Active && window->ChildId == cardId;
        LUM_CHECK(maladyVisible);
    }
    ImGui::GetIO().DisplaySize.x = 385.0f;
    fixture.run(draw, 3);
    LUM_CHECK(child("##automation_sections") == nullptr);
    LUM_CHECK(child("##automation_compact_sections") != nullptr);
    LUM_CHECK(child("##automation_details") != nullptr);
}

LUM_TEST(BotDetailPanel, disabledGhostHuntModuleRendersInWideAndCompactLayoutsWithoutStarting) {
    ImGuiFixture fixture;
    zephyr::core::AppContext app;
    app.bots=std::make_shared<zephyr::bot::BotManager>(nullptr,nullptr,&app.items);
    const auto created=app.bots->create(zephyr::bot::BotConfig{.name="Ghost UI fixture"});
    LUM_CHECK(created.hasValue());
    auto* client=app.bots->find(created.value()); LUM_CHECK(client!=nullptr);
    PanelContext context; context.app=&app; context.selectedBotId=created.value();
    BotDetailPanel panel;
    const auto draw=[&]{panel.draw(context,true);};
    const auto child=[](std::string_view name)->ImGuiWindow* {
        for(auto* window:ImGui::GetCurrentContext()->Windows)
            if(window->Active && std::string_view(window->Name).find(name)!=std::string_view::npos) return window;
        return nullptr;
    };
    const auto ghostCard=[&]()->ImGuiWindow* {
        auto* controls=child("##auto_controls");
        if(!controls) return nullptr;
        const auto id=ImHashStr("##card",0,controls->GetID("auto_ghost"));
        for(auto* window:ImGui::GetCurrentContext()->Windows)
            if(window->Active && window->ChildId==id) return window;
        return nullptr;
    };
    fixture.run(draw,3);
    auto* tabs=child("##botdetailtabs"); LUM_CHECK(tabs!=nullptr);
    ImGui::ActivateItemByID(tabs->GetID("###Automation")); fixture.run(draw,3);
    auto* rail=child("##automation_sections"); LUM_CHECK(rail!=nullptr);
    ImGui::ActivateItemByID(rail->GetID("Ghost Hunt")); fixture.run(draw,3);
    auto* card=ghostCard(); LUM_CHECK(card!=nullptr);
    LUM_CHECK(card->Size.x>0 && card->Size.y>0);
    LUM_CHECK(!zephyr::bot::AutomationManager::disabledReason("auto-ghost").empty());
    ImGui::ActivateItemByID(card->GetID("enable_ghost")); fixture.run(draw,3);
    LUM_CHECK(client->automation()->idle());
    LUM_CHECK(client->ghostHuntSnapshot().phase==zephyr::bot::GhostHuntPhase::Idle);
    ImGui::GetIO().DisplaySize.x=385.0f; fixture.run(draw,3);
    LUM_CHECK(child("##automation_sections")==nullptr);
    LUM_CHECK(child("##automation_compact_sections")!=nullptr);
    LUM_CHECK(ghostCard()!=nullptr);
    LUM_CHECK(client->automation()->idle());
}

LUM_TEST(BotDetailPanel, unverifiedModulesRemainDisabledForOnlineAndOfflineBots) {
    ImGuiFixture fixture;
    zephyr::core::AppContext app;
    app.items.loadBuiltIn();
    app.bots=std::make_shared<zephyr::bot::BotManager>(nullptr,nullptr,&app.items);
    const auto created=app.bots->create(zephyr::bot::BotConfig{.name="Disabled automation UI fixture"});
    LUM_CHECK(created.hasValue());
    auto* client=app.bots->find(created.value()); LUM_CHECK(client!=nullptr);
    loadRendererWorld(*client);
    client->players().setLocalPlayer(77);
    LUM_CHECK(client->players().updatePosition(77,32.0f,34.0f,0,0,zephyr::game::PlayerState::Idle));
    zephyr::protocol::ByteWriter bag;
    bag.writeU8(0); bag.writeU32(30); bag.writeU16(1);
    bag.writeU16(2); bag.writeU8(90); bag.writeU8(0);
    zephyr::protocol::GameUpdatePacket inventory;
    inventory.setPacketType(zephyr::protocol::packetType::kSendInventoryState);
    inventory.setExtraData(bag.take()); client->dispatchPacket(inventory);
    PanelContext context; context.app=&app; context.selectedBotId=created.value();
    BotDetailPanel panel;
    std::string rendered;
    const auto draw=[&] {
        ImGui::LogToBuffer(); panel.draw(context,true);
        rendered=ImGui::GetCurrentContext()->LogBuffer.c_str(); ImGui::LogFinish();
    };
    const auto child=[](std::string_view name)->ImGuiWindow* {
        for(auto* window:ImGui::GetCurrentContext()->Windows)
            if(window->Active && std::string_view(window->Name).find(name)!=std::string_view::npos) return window;
        return nullptr;
    };
    struct DisabledTask final : zephyr::bot::AutomationTask {
        explicit DisabledTask(const char* value) : label(value) {}
        const char* name() const override { return label; }
        zephyr::core::Status start(zephyr::bot::Bot&) override { started=true; return zephyr::core::Status::ok(); }
        zephyr::bot::TaskState update(zephyr::bot::Bot&,uint64_t) override { return zephyr::bot::TaskState::Waiting; }
        const char* label;
        bool started=false;
    };
    fixture.run(draw,3);
    auto* tabs=child("##botdetailtabs"); LUM_CHECK(tabs!=nullptr);
    ImGui::ActivateItemByID(tabs->GetID("###Automation")); fixture.run(draw,3);
    const std::pair<const char*,const char*> modules[]={
        {"Crime","auto-crime"},{"Auto Surgery","auto-surgery"},{"Ghost Hunt","auto-ghost"},
    };
    for(const auto state:{zephyr::bot::BotState::Created,zephyr::bot::BotState::InWorld}) {
        client->setState(state);
        for(const auto& [label,name]:modules) {
            auto* rail=child("##automation_sections"); LUM_CHECK(rail!=nullptr);
            ImGui::ActivateItemByID(rail->GetID(label)); fixture.run(draw,3);
            LUM_CHECK_MSG(rendered.find("Temporarily disabled pending verification")!=std::string::npos,
                          "an unverified module did not explain why it is disabled");
            auto* controls=child("##auto_controls"); LUM_CHECK(controls!=nullptr);
            // Activating the former IDs cannot reach Start/Resume code paths.
            ImGui::ActivateItemByID(controls->GetID("Start")); fixture.run(draw,2);
            ImGui::ActivateItemByID(controls->GetID("Resume")); fixture.run(draw,2);
            LUM_CHECK(client->automation()->idle());
            auto task=std::make_shared<DisabledTask>(name);
            LUM_CHECK(!client->automation()->enqueue(task,1).isOk());
            client->automation()->tick(1000);
            LUM_CHECK(!task->started); LUM_CHECK(client->automation()->idle());
        }
    }
}

LUM_TEST(ProxyPanel, ctrlAThenDeleteAsksBeforeRemovingThePool) {
    ImGuiFixture fixture;
    zephyr::core::AppContext app;
    app.bots = std::make_shared<zephyr::bot::BotManager>(nullptr, nullptr, &app.items);
    auto& pool = app.bots->proxyPool();
    LUM_CHECK(pool.add({.host = "127.0.0.1", .port = 1080}));
    LUM_CHECK(pool.add({.host = "127.0.0.2", .port = 1080}));
    PanelContext context;
    context.app = &app;
    zephyr::ui::ProxyPanel panel;
    const auto draw = [&] { panel.draw(context, {}); };
    fixture.run(draw, 3);
    const auto& windows = ImGui::GetCurrentContext()->Windows;
    const auto list = std::find_if(windows.begin(), windows.end(), [](const ImGuiWindow* window) {
        return std::string_view(window->Name).find("##proxy_list") != std::string_view::npos;
    });
    LUM_CHECK(list != windows.end());
    if (list == windows.end()) return;
    ImGui::SetWindowFocus((*list)->Name);

    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddKeyEvent(ImGuiKey_A, true);
    fixture.run(draw, 2);
    io.AddKeyEvent(ImGuiKey_A, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    fixture.run(draw, 2);
    io.AddKeyEvent(ImGuiKey_Delete, true);
    fixture.run(draw, 3);
    const auto* dialog = ImGui::FindWindowByName("proxy_remove##confirm_action");
    LUM_CHECK(dialog != nullptr && dialog->Active);
    LUM_CHECK_EQ(pool.entries().size(), size_t{2});
}

LUM_TEST(FleetPanel, emailNameCanBeSelectedAcrossTheNameCell) {
    ImGuiFixture imgui;
    zephyr::core::AppContext app;
    app.bots = std::make_shared<zephyr::bot::BotManager>(nullptr, nullptr, &app.items);
    zephyr::bot::BotConfig config;
    config.name = "example.bot@gmail.com";
    config.username = config.name;
    const auto created = app.bots->create(config);
    LUM_CHECK(created.hasValue());
    if (!created.hasValue()) return;

    PanelContext context;
    context.app = &app;
    FleetPanel panel;
    const auto draw = [&] { panel.draw(context); };
    imgui.run(draw, 3);
    auto& tables = ImGui::GetCurrentContext()->Tables;
    LUM_CHECK_EQ(tables.GetBufSize(), 1);
    if (tables.GetBufSize() != 1) return;
    const auto* table = tables.GetByIndex(0);
    ImGui::GetIO().AddMousePosEvent(table->Columns[1].MaxX - 4.0f,
                                  (table->RowPosY1 + table->RowPosY2) * 0.5f);
    imgui.run(draw, 2);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    imgui.run(draw);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    imgui.run(draw);
    LUM_CHECK_EQ(context.selectedBotId, created.value());
    LUM_CHECK_EQ(app.bots->find(created.value())->config().username, config.username);
}

LUM_TEST(PlayerPanel, mergesObserversWithinEachWorld) {
    ImGuiFixture imgui;
    zephyr::core::AppContext app;
    app.bots = std::make_shared<zephyr::bot::BotManager>(nullptr, nullptr, &app.items);
    const auto addObserver = [&](const char* botName, const char* worldName, int netId) {
        zephyr::bot::BotConfig config;
        config.name = botName;
        const auto created = app.bots->create(config);
        if (!created.hasValue()) return false;
        auto* bot = app.bots->find(created.value());
        loadRendererWorld(*bot, worldName);
        bot->players().add({.netId = netId, .userId = 42, .name = "SamePlayer"});
        bot->players().add({.netId = 20, .name = "Guest"});
        return true;
    };
    const bool ready = addObserver("First", "TEST", 1) && addObserver("Second", "TEST", 2) &&
                       addObserver("Third", "OTHER", 1);
    LUM_CHECK(ready);
    if (!ready) return;

    PanelContext context;
    context.app = &app;
    zephyr::ui::PlayerPanel panel;
    imgui.run([&] {
        panel.draw(context);
        auto& tables = ImGui::GetCurrentContext()->Tables;
        LUM_CHECK_EQ(tables.GetBufSize(), 1);
        if (tables.GetBufSize() == 1) LUM_CHECK_EQ(tables.GetByIndex(0)->RowBgColorCounter, 4);
    });
}

LUM_TEST(WorldPage, wrenchModalKeepsTheImGuiStyleStacksBalanced) {
    ImGuiFixture imgui;
    zephyr::core::AppContext app;
    PanelContext context;
    context.app = &app;
    WorldPage page;
    const auto originalText = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    const auto originalPadding = ImGui::GetStyle().WindowPadding;
    imgui.run([&] {
        WorldPageTestAccess::drawWaitingWrench(page, context, true);
        LUM_CHECK(ImGui::IsPopupOpen("##world_wrench"));
        LUM_CHECK_EQ(ImGui::GetStyleColorVec4(ImGuiCol_Text).x, originalText.x);
        LUM_CHECK_EQ(ImGui::GetStyle().WindowPadding.x, originalPadding.x);
    });
    imgui.run([&] {
        WorldPageTestAccess::drawWaitingWrench(page, context, false);
        LUM_CHECK(ImGui::IsPopupOpen("##world_wrench"));
    });
}

LUM_TEST(WorldPage, rejectsOrdinaryBlocksAndShowsCurrentWrenchDenial) {
    ImGuiFixture imgui;
    const auto items = rendererItems(4);
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, nullptr, items.get());
    loadRendererWorld(bot);
    bot.world().world().tile(3, 2)->foreground = 4;
    PanelContext context;
    WorldPage page;
    const auto sendConsole = [&](const char* text) {
        zephyr::protocol::VariantList data;
        data.push_back(zephyr::protocol::Variant("OnConsoleMessage"));
        data.push_back(zephyr::protocol::Variant(text));
        bot.dispatchPacket(zephyr::protocol::GameUpdatePacket::callFunction("OnConsoleMessage", data));
    };
    sendConsole("This tile is locked.");
    imgui.run([&] {
        const auto dirt = page.requestWrench(bot, 2, 2, false);
        LUM_CHECK(!dirt.isOk());
        if (!dirt.isOk()) LUM_CHECK_EQ(dirt.error().code(), zephyr::core::ErrorCode::INVALID_ARGUMENT);
        const auto editable = page.requestWrench(bot, 3, 2, false);
        LUM_CHECK(!editable.isOk());
        if (!editable.isOk()) LUM_CHECK_EQ(editable.error().code(), zephyr::core::ErrorCode::PLAYER_NOT_FOUND);
        LUM_CHECK(!ImGui::IsPopupOpen("##world_wrench"));
        WorldPageTestAccess::waitForWrench(page, bot);
        page.drawWrenchDialog(context, &bot);
        LUM_CHECK(WorldPageTestAccess::wrenchStatus(page).empty());
    });
    sendConsole("You can't wrench this block.");
    imgui.run([&] {
        page.drawWrenchDialog(context, &bot);
        LUM_CHECK(WorldPageTestAccess::wrenchStatus(page) == "You can't wrench this block.");
    });
}

LUM_TEST(WorldPage, playerWrenchDisplaysTheRequestedPlayersMenu) {
    ImGuiFixture imgui;
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, nullptr, nullptr);
    loadRendererWorld(bot);
    PanelContext context;
    WorldPage page;
    const auto sendDialog = [&](const char* body) {
        zephyr::protocol::VariantList data;
        data.push_back(zephyr::protocol::Variant("OnDialogRequest"));
        data.push_back(zephyr::protocol::Variant(body));
        bot.dispatchPacket(zephyr::protocol::GameUpdatePacket::callFunction("OnDialogRequest", data));
    };

    imgui.run([&] {
        WorldPageTestAccess::waitForPlayerWrench(page, bot, 7);
        page.drawWrenchDialog(context, &bot);
    });
    sendDialog("embed_data|tilex|2|\nend_dialog|lock_edit|Cancel|OK|\n");
    imgui.run([&] {
        page.drawWrenchDialog(context, &bot);
        LUM_CHECK(WorldPageTestAccess::wrenchDialog(page).name.empty());
    });
    sendDialog("embed_data|netID|8|\nend_dialog|popup|Cancel||\n");
    imgui.run([&] {
        page.drawWrenchDialog(context, &bot);
        LUM_CHECK(WorldPageTestAccess::wrenchDialog(page).name.empty());
    });
    sendDialog("embed_data|netID|7|\nembed_data|netID|7|\n"
               "add_button|seed_diary_customization|Seed Diary|noflags|0|0|\n"
               "end_dialog|popup|Cancel||\n");
    imgui.run([&] {
        page.drawWrenchDialog(context, &bot);
        const auto& dialog = WorldPageTestAccess::wrenchDialog(page);
        LUM_CHECK_EQ(dialog.name, "popup");
        LUM_CHECK_EQ(dialog.embedded.size(), 2u);
        LUM_CHECK_EQ(dialog.buttons.size(), 1u);
        if (!dialog.buttons.empty()) LUM_CHECK_EQ(dialog.buttons[0].id, "seed_diary_customization");
    });
}

LUM_TEST(WorldPage, wrenchButtonsChainServerDialogsWithoutReusingStaleTargets) {
    using namespace zephyr::protocol;
    ImGuiFixture imgui;
    std::vector<std::string> outgoing;
    zephyr::bot::BotConfig config;
    config.pacing.tileMs = 0;
    config.pacing.jitterMs = 0;
    zephyr::bot::Bot bot(1, config, nullptr, nullptr);
    loadRendererWorld(bot);
    zephyr::game::Player player;
    player.netId = 7;
    player.name = "Other Player";
    bot.players().add(player);

    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(
        enet_host_create(&address, 1, 2, 0, 0), &enet_host_destroy);
    LUM_CHECK(host != nullptr);
    if (!host) return;
    LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
    host->checksum = enet_crc32;
    host->usingNewPacketForServer = 1;
    auto& connection = bot.connection();
    auto& socket = *connection.eventWrapper();
    LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
        ENetEvent event{};
        if (enet_host_service(host.get(), &event, 1) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
        socket.service();
    }
    LUM_CHECK(socket.connected());
    if (!socket.connected()) return;
    connection.setPacketSink([&](bool sent, const GamePacket& packet) {
        if (sent && packet.netId() == netid::Text) outgoing.push_back(packet.asText());
    });
    connection.armPacketCapture(std::chrono::seconds(30));

    PanelContext context;
    WorldPage page;
    const auto draw = [&] { page.drawWrenchDialog(context, &bot); };
    const auto sendDialog = [&](const char* body) {
        VariantList data;
        data.push_back(Variant("OnDialogRequest"));
        data.push_back(Variant(body));
        bot.dispatchPacket(GameUpdatePacket::callFunction("OnDialogRequest", data));
        imgui.run(draw, 2);
    };
    const auto click = [&](const char* label) {
        const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
        LUM_CHECK_EQ(popups.Size, 1);
        if (popups.Size != 1 || popups[0].Window == nullptr) return;
        const int sequence = static_cast<int>(bot.lastDialog().sequence);
        const ImGuiID dialogId = popups[0].Window->GetID(sequence);
        ImGui::ActivateItemByID(ImHashStr(label, 0, dialogId));
        imgui.run(draw);
    };

    imgui.run([&] {
        LUM_CHECK(page.requestPlayerWrench(bot, player.netId).isOk());
        draw();
    });
    sendDialog("embed_data|netID|7|\nadd_button|acceptlock|Accept Access|\nend_dialog|popup|Cancel||\n");
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    LUM_CHECK(bot.pacer().allow(zephyr::bot::ActionKind::Tile, static_cast<uint64_t>(now) + 60000));
    click("Accept Access##0");
    LUM_CHECK_EQ(outgoing.size(), 1u);
    bot.pacer().reset(0);
    imgui.run(draw, 2);
    LUM_CHECK_EQ(outgoing.size(), 2u);
    sendDialog("embed_data|netID|8|\nend_dialog|acceptaccess|Cancel|Accept|\n");
    LUM_CHECK_EQ(WorldPageTestAccess::wrenchDialog(page).sequence, 0u);
    sendDialog("end_dialog|acceptaccess|Cancel|Accept|\n");
    LUM_CHECK_EQ(WorldPageTestAccess::wrenchDialog(page).name, "acceptaccess");
    LUM_CHECK_EQ(outgoing.size(), 2u);
    click("Accept##0");
    LUM_CHECK_EQ(outgoing.size(), 3u);
    if (outgoing.size() == 3) {
        LUM_CHECK_EQ(outgoing[0], "action|wrench\n|netid|7\n");
        LUM_CHECK_EQ(outgoing[1], "action|dialog_return\ndialog_name|popup\nnetID|7|\nbuttonClicked|acceptlock\n");
        LUM_CHECK_EQ(outgoing[2], "action|dialog_return\ndialog_name|acceptaccess\n");
    }
    LUM_CHECK_EQ(WorldPageTestAccess::wrenchDialog(page).sequence, 0u);
    sendDialog("end_dialog|drop_item|Cancel|Drop|\n");
    LUM_CHECK_EQ(WorldPageTestAccess::wrenchDialog(page).sequence, 0u);
    sendDialog("add_button|more_settings|More settings|\nend_dialog|player_settings|Cancel||\n");
    LUM_CHECK_EQ(WorldPageTestAccess::wrenchDialog(page).name, "player_settings");
    click("More settings##0");
    LUM_CHECK_EQ(outgoing.size(), 4u);
    LUM_CHECK_EQ(outgoing.back(), "action|dialog_return\ndialog_name|player_settings\nbuttonClicked|more_settings\n");
    sendDialog("end_dialog|player_settings_confirm|Cancel|Continue|\n");
    LUM_CHECK_EQ(WorldPageTestAccess::wrenchDialog(page).name, "player_settings_confirm");
    click("Continue##0");
    LUM_CHECK_EQ(outgoing.size(), 5u);
    ImGui::GetIO().DeltaTime = 6.0f;
    imgui.run(draw);
    LUM_CHECK(ImGui::GetCurrentContext()->OpenPopupStack.empty());
    sendDialog("end_dialog|late_followup|Cancel|Continue|\n");
    LUM_CHECK_EQ(WorldPageTestAccess::wrenchDialog(page).sequence, 0u);
}

LUM_TEST(WorldPage, expandedWrenchDialogStaysCenteredAndCanScroll) {
    ImGuiFixture imgui;
    ImGui::GetIO().DisplaySize = ImVec2(700.0f, 440.0f);
    const auto items = rendererItems();
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, nullptr, items.get());
    loadRendererWorld(bot);
    PanelContext context;
    WorldPage page;
    imgui.run([&] { WorldPageTestAccess::drawWaitingWrench(page, context, true); });
    WorldPageTestAccess::fillLongWrench(page, bot);
    imgui.run([&] { page.drawWrenchDialog(context, &bot); }, 3);
    const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
    LUM_CHECK_EQ(popups.Size, 1);
    if (popups.Size != 1 || popups[0].Window == nullptr) return;
    const auto* window = popups[0].Window;
    const auto* viewport = ImGui::GetMainViewport();
    LUM_CHECK(window->Pos.y >= viewport->WorkPos.y);
    LUM_CHECK(window->Pos.y + window->Size.y <= viewport->WorkPos.y + viewport->WorkSize.y);
    LUM_CHECK(std::fabs(window->Pos.y + window->Size.y * 0.5f - viewport->GetWorkCenter().y) <= 1.0f);
    LUM_CHECK(window->ScrollMax.y > 0.0f);
}

LUM_TEST(Navigation, settingsOpensFromTheSameNavigationRowAtAllWidths) {
    for (const float width : {1120.0f, 560.0f, 360.0f}) {
        ImGuiFixture imgui;
        ImGui::GetIO().DisplaySize.x = width;
        Page page = Page::Bots;
        ImVec2 settingsCenter;
        const auto draw = [&] {
            const float top = ImGui::GetCursorScreenPos().y;
            page = drawTopNavigation(page);
            const ImVec2 min = ImGui::GetItemRectMin();
            const ImVec2 max = ImGui::GetItemRectMax();
            LUM_CHECK(std::fabs(min.y - top) <= 1.0f);
            settingsCenter = ImVec2((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
        };
        imgui.run(draw, 2);
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(settingsCenter.x, settingsCenter.y);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        imgui.run(draw);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        imgui.run(draw);

        LUM_CHECK(page == Page::Settings);
    }
}

LUM_TEST(DataTable, fixedColumnsKeepTheirWidthsAtBothViewportSizes) {
    ImGuiFixture imgui;
    float portWidth = 0.0f;
    float actionsWidth = 0.0f;
    const auto draw = [&] {
        DataTable table("##fixed",
                        {{"Address", 0.0f, true}, {"Port", 64.0f}, {"Actions", 144.0f}},
                        ImGuiTableFlags_ScrollY, DataTable::ColumnLayout::Fixed);
        if (table.begin(ImVec2(0.0f, 180.0f))) {
            LUM_CHECK(table.nextRow());
            portWidth = table.nextColumn(1);
            actionsWidth = table.nextColumn(2);
        }
        table.end();
    };

    imgui.run(draw, 2);
    const float initialPortWidth = portWidth;
    const float initialActionsWidth = actionsWidth;
    LUM_CHECK(initialPortWidth > 40.0f);
    LUM_CHECK(initialActionsWidth > 110.0f);

    ImGui::GetIO().DisplaySize.x = 720.0f;
    imgui.run(draw, 2);
    LUM_CHECK_EQ(portWidth, initialPortWidth);
    LUM_CHECK_EQ(actionsWidth, initialActionsWidth);
}

LUM_TEST(TextField, typedTextReachesTheString) {
    ImGuiFixture imgui;
    std::string value;

    imgui.run(focusing([&] { textField("growid", value, "Grow ID"); }));
    LUM_CHECK(value.empty());

    imgui.typeAndSettle("mygrowid", [&] { textField("growid", value, "Grow ID"); });

    LUM_CHECK_MSG(!value.empty(), "the string stayed empty, which is the original bug");
    LUM_CHECK_EQ(value, std::string("mygrowid"));
}

LUM_TEST(TextField, anEmptyStringStaysEmpty) {
    ImGuiFixture imgui;
    std::string value;
    imgui.run(focusing([&] { textField("growid", value, "Grow ID"); }));
    imgui.typeAndSettle("", [&] { textField("growid", value, "Grow ID"); });
    // The other half of the contract: an empty field must not report an edit, or
    // every panel writes an empty string back on every frame and a value can
    // never be cleared.
    LUM_CHECK(value.empty());
}

LUM_TEST(TextField, aPreloadedValueSurvivesBeingDrawn) {
    ImGuiFixture imgui;
    std::string value = "FARM";
    imgui.run([&] { textField("world", value, "World"); });
    // A panel seeds the field from config before drawing it. Losing it here means
    // the config value disappears the moment the page is opened.
    LUM_CHECK_EQ(value, std::string("FARM"));
}

LUM_TEST(TextField, clearingTheFieldClearsTheString) {
    ImGuiFixture imgui;
    std::string value = "hunter2";
    imgui.run(focusing([&] { textField("growid", value, "Grow ID"); }));
    // Six backspaces, the keyboard path to an empty field.
    for (int i = 0; i < 24; ++i) {
        imgui.run([&] { textField("growid", value, "Grow ID"); });
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Backspace, true);
        imgui.run([&] { textField("growid", value, "Grow ID"); });
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Backspace, false);
        imgui.run([&] { textField("growid", value, "Grow ID"); });
    }
    LUM_CHECK_MSG(value.empty(), "backspacing left the old value behind, so a field cannot be cleared");
}

LUM_TEST(TextField, aValueLongerThanTheBufferIsTruncatedOnEdit) {
    ImGuiFixture imgui;
    // Longer than the field buffer. ImGui clamps to the buffer it was given; what
    // must never happen is a write past it, which is what a hand-rolled version of
    // this did. Editing forces the clamp to run, since an untouched field is never
    // written back.
    //
    // The bound is `kFieldBuffer - 1` because ImGui keeps a NUL in the last byte.
    // The buffer was raised from 256 to 4096 when a pasted provider token record
    // (500-600 characters) started being silently truncated, so the length here
    // has to follow that constant rather than the old number: a test pinned to 256
    // asserts the wrong contract and fails on a correct implementation.
    constexpr size_t kFieldBufferBound = 4095;
    LUM_CHECK_MSG(kFieldBufferBound > 400, "this case must exceed the old 256 byte buffer");

    std::string value;
    imgui.run(focusing([&] { textField("growid", value, "Grow ID"); }));
    std::string typed(kFieldBufferBound + 500, 'x');
    imgui.typeAndSettle(typed.c_str(), [&] { textField("growid", value, "Grow ID"); });

    LUM_CHECK_MSG(value.size() <= kFieldBufferBound, "the field kept more than its buffer holds");
    LUM_CHECK_MSG(value.size() >= 200, "the field dropped most of what was typed");
    LUM_CHECK_EQ(value, std::string(kFieldBufferBound, 'x'));
}

LUM_TEST(PasswordField, typingIsMaskedButTheValueIsNot) {
    ImGuiFixture imgui;
    std::string secret;
    imgui.run(focusing([&] { passwordField("password", secret, "Password"); }));
    imgui.typeAndSettle("hunter2", [&] { passwordField("password", secret, "Password"); });
    // Masking is a render-time flag. If it leaked into the value the password
    // would be stored as asterisks and the login would never work — the opposite
    // failure, and just as invisible.
    LUM_CHECK_EQ(secret, std::string("hunter2"));
}

LUM_TEST(TextField, thePasswordRevealToggleIsOnlyAFlag) {
    ImGuiFixture imgui;
    std::string secret;
    imgui.run(focusing([&] {
        textField("password", secret, "Password", ImGuiInputTextFlags_Password);
    }));
    imgui.typeAndSettle("hunter2",
                        [&] { textField("password", secret, "Password", ImGuiInputTextFlags_Password); });
    LUM_CHECK_EQ(secret, std::string("hunter2"));

    // Show, then Hide: the flag changes and the value does not. This is why the
    // reveal is a flag on one widget rather than a second field, which would
    // have its own empty buffer and show nothing.
    imgui.run([&] { textField("password", secret, "Password", 0); });
    LUM_CHECK_EQ(secret, std::string("hunter2"));
    imgui.run([&] { textField("password", secret, "Password", ImGuiInputTextFlags_Password); });
    LUM_CHECK_EQ(secret, std::string("hunter2"));
}

LUM_TEST(TextArea, typedTextReachesTheString) {
    ImGuiFixture imgui;
    std::string envelope;
    imgui.run(focusing([&] { textArea("license", envelope, ImVec2(-1.0f, 100.0f)); }));
    imgui.typeAndSettle("PAYLOAD.SIGNATURE",
                        [&] { textArea("license", envelope, ImVec2(-1.0f, 100.0f)); });
    LUM_CHECK_EQ(envelope, std::string("PAYLOAD.SIGNATURE"));
}

LUM_TEST(SearchInput, theQueryIsSyncedBothWays) {
    ImGuiFixture imgui;
    std::string query = "existing";
    imgui.run([&] { searchInput("filter", query, "Search"); });
    LUM_CHECK_EQ(query, std::string("existing"));
}

// The login card's "click anywhere to refocus the box" handler used to fire for
// clicks that landed on the Login button too. Wanting focus issues
// SetKeyboardFocusHere() the next frame, and when that nav-move request
// resolves it clears the active widget's ActiveId. ImGui::Button fires on mouse
// *release*, so the button's release arrived after its ActiveId had been thrown
// away and the click did nothing — Enter worked because it never goes through
// ActiveId. This drives a real press / hold / release through the real view.
LUM_TEST(LoginView, aClickOnTheLoginButtonStartsASignIn) {
    ImGuiFixture imgui;

    const std::string root =
        std::filesystem::temp_directory_path().string() + "/zephyr-uitests-login";
    std::filesystem::remove_all(root);

    zephyr::core::SecureStorage storage(root + "/secrets.json");
    zephyr::net::HttpClient http;
    zephyr::core::LicenseManager manager;
    // Port 9 is the discard service: the sign in the click queues fails fast and
    // never reaches the network or the machine's real license server.
    auto service = std::make_shared<zephyr::net::LicenseService>(manager, storage, http,
                                                                 "http://127.0.0.1:9");
    zephyr::core::TaskManager tasks(1);
    tasks.start();

    login::LoginState state;
    std::snprintf(state.licenseCode, sizeof(state.licenseCode), "%s", "LUM-ZZZZ-ZZZZ-ZZZZ");
    login::LoginController controller;
    controller.bindState(state);
    controller.initialize(service, &tasks);

    login::LoginView view;
    auto body = [&] { view.render(state, controller); };

    // One frame lays the card out, so the button has a real rect to click.
    imgui.run(body, 1);
    const ImVec4 r = view.loginButtonRect();
    LUM_CHECK_MSG(r.z > r.x && r.w > r.y, "the login button never got a rect to click");

    const float cx = (r.x + r.z) * 0.5f;
    const float cy = (r.y + r.w) * 0.5f;

    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(cx, cy);
    imgui.run(body, 1);          // hover
    io.AddMouseButtonEvent(0, true);
    imgui.run(body, 1);          // press
    imgui.run(body, 1);          // hold: the frame whose focus request ate the press
    io.AddMouseButtonEvent(0, false);
    imgui.run(body, 1);          // release: this is where the button must fire

    LUM_CHECK_MSG(controller.running(), "clicking the Login button did not start a sign in");

    tasks.shutdown();
    std::filesystem::remove_all(root);
}

// A card is what the bot detail page is built out of, and the two properties
// that page depends on are not obvious from the code: two cards on one line must
// end up side by side, and a card must survive being drawn inside an ImGui table
// cell. The second one is the regression that matters — the previous
// implementation painted its box with ChannelsSplit(), which cannot nest, and an
// ImGui table splits the same draw list. That combination asserted in a debug
// build, and a debug build is the only way this repo has ever been run.
LUM_TEST(Card, twoCardsOnOneLineLayOutSideBySide) {
    ImGuiFixture imgui;

    float firstMinX = 0.0f;
    float firstMinY = 0.0f;
    float firstMaxX = 0.0f;
    float secondMinX = 0.0f;
    float secondMinY = 0.0f;
    float halfWidth = 0.0f;

    imgui.run(
        [&] {
            const float spacing = ImGui::GetStyle().ItemSpacing.x;
            halfWidth = (ImGui::GetContentRegionAvail().x - spacing) * 0.5f;

            if (beginCard("left", "Left", halfWidth)) {
                // A table inside a card is the shape that used to assert. It is
                // kept here precisely because it is the thing that must not.
                if (ImGui::BeginTable("##inside", 2)) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted("a");
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted("b");
                    ImGui::EndTable();
                }
            }
            endCard();
            firstMinX = ImGui::GetItemRectMin().x;
            firstMinY = ImGui::GetItemRectMin().y;
            firstMaxX = ImGui::GetItemRectMax().x;

            ImGui::SameLine();
            if (beginCard("right", "Right", halfWidth)) {
                ImGui::TextUnformatted("second");
            }
            endCard();
            secondMinX = ImGui::GetItemRectMin().x;
            secondMinY = ImGui::GetItemRectMin().y;
        },
        3);

    LUM_CHECK_MSG(secondMinY == firstMinY, "the second card is not on the first card's line");
    LUM_CHECK_MSG(secondMinX > firstMaxX, "the second card overlaps the first");
    LUM_CHECK_NEAR(firstMaxX - firstMinX, halfWidth, 1.0);
}

// The bot detail page is a two-by-two grid. ImGui's rule that makes that work —
// only the card opening a row is followed by SameLine, and the card that closes
// it leaves the next one on a fresh line by itself — is not obvious, and getting
// it wrong puts all four cards on one line where the last two run past the edge.
// This pins the layout the panel relies on.
LUM_TEST(Card, aFourCardGridMakesTwoRowsAndTwoColumns) {
    ImGuiFixture imgui;

    struct Box {
        float minX = 0.0f;
        float minY = 0.0f;
        float maxX = 0.0f;
        float maxY = 0.0f;
    };
    Box box[4];

    imgui.run(
        [&] {
            const float spacing = ImGui::GetStyle().ItemSpacing.x;
            const float width = (ImGui::GetContentRegionAvail().x - spacing) * 0.5f;
            const char* ids[4] = {"c0", "c1", "c2", "c3"};
            const char* titles[4] = {"A", "B", "C", "D"};
            for (int i = 0; i < 4; ++i) {
                if (beginCard(ids[i], titles[i], width)) {
                    ImGui::TextUnformatted("x");
                }
                endCard();
                box[i] = Box{ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y,
                             ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y};
                if (i % 2 == 0) {
                    ImGui::SameLine();
                }
            }
        },
        3);

    LUM_CHECK_MSG(box[1].minY == box[0].minY, "the second card is not on the first card's line");
    LUM_CHECK_MSG(box[1].minX > box[0].maxX, "the second card overlaps the first");
    LUM_CHECK_MSG(box[2].minY >= box[0].maxY, "the third card did not start a new row");
    LUM_CHECK_MSG(box[2].minX == box[0].minX, "the third card is not under the first");
    LUM_CHECK_MSG(box[3].minY == box[2].minY, "the fourth card is not on the third card's line");
}

LUM_TEST(Card, aCardInsideATableCellDoesNotCollideWithTheTableDrawChannels) {
    ImGuiFixture imgui;

    float leftMinX = 0.0f;
    float leftMaxX = 0.0f;
    float rightMinX = 0.0f;

    imgui.run(
        [&] {
            if (ImGui::BeginTable("##grid", 2, ImGuiTableFlags_SizingStretchSame)) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (beginCard("cell_left", "Left")) {
                    ImGui::TextUnformatted("a");
                }
                endCard();
                leftMinX = ImGui::GetItemRectMin().x;
                leftMaxX = ImGui::GetItemRectMax().x;

                ImGui::TableNextColumn();
                if (beginCard("cell_right", "Right")) {
                    ImGui::TextUnformatted("b");
                }
                endCard();
                rightMinX = ImGui::GetItemRectMin().x;

                ImGui::EndTable();
            }
        },
        3);

    LUM_CHECK_MSG(rightMinX > leftMaxX, "the two table cells did not stay in their columns");
}

LUM_TEST(ToggleSwitch, clickingAnywhereOnTheRowFlipsTheValue) {
    ImGuiFixture imgui;
    bool value = false;
    auto draw = [&] { toggleSwitch("switch", "Auto Reconnect", value); };

    imgui.run(draw, 1);
    LUM_CHECK(!value);

    // The hit area is the whole row, label included: a user who clicks the words
    // expects the switch to move. (12, 12) is over the text, not the switch.
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(12.0f, 12.0f);
    imgui.run(draw, 1);                       // hover
    io.AddMouseButtonEvent(0, true);
    imgui.run(draw, 1);                       // press
    io.AddMouseButtonEvent(0, false);
    imgui.run(draw, 1);                       // release: where the flip happens
    LUM_CHECK_MSG(value, "clicking the switch row did not flip it");

    io.AddMouseButtonEvent(0, true);
    imgui.run(draw, 1);
    io.AddMouseButtonEvent(0, false);
    imgui.run(draw, 1);
    LUM_CHECK_MSG(!value, "a second click did not flip it back");
}

// The Automation tab's delay sliders switch unit at one second: below it the
// number the user set in milliseconds is what they see, and at or above it the
// same value reads in seconds ("3 s", not "3000 ms"). A control's own readout
// stays in one unit at a time, which is why this is not formatDuration(): that
// would turn 60000 ms into "1m 0s", a shape no slider should show.
LUM_TEST(DelayReadout, switchesToSecondsAtOneThousandMilliseconds) {
    LUM_CHECK_EQ(formatDelay(0), std::string("0 ms"));
    LUM_CHECK_EQ(formatDelay(750), std::string("750 ms"));
    LUM_CHECK_EQ(formatDelay(999), std::string("999 ms"));
    LUM_CHECK_EQ(formatDelay(1000), std::string("1 s"));
    LUM_CHECK_EQ(formatDelay(1500), std::string("1.5 s"));
    LUM_CHECK_EQ(formatDelay(30000), std::string("30 s"));
    LUM_CHECK_EQ(formatDelay(60000), std::string("60 s"));
    LUM_CHECK_EQ(formatDelay(20345), std::string("20.3 s"));
}

// A bot sitting in `error` with a hold on its login is the reason its page gets
// opened, so the three panels that show a state share one vocabulary. The two
// that matter: a raw token never reaches the screen, and a ban is one short red
// word in the cell with the server's own sentence (and its duration, when it
// names one) on the tooltip -- the broadcast is a whole line and was cut to
// "** sylp..." in a table column.
LUM_TEST(BotStatusText, hidesNamesOnlyWhenEnabledAndSignalJammerIsActive) {
    zephyr::bot::BotSnapshot snapshot;
    snapshot.name = "Local Bot";
    LUM_CHECK_EQ(zephyr::ui::botDisplayName(snapshot, true), "Local Bot");
    snapshot.hiddenBySignalJammer = true;
    LUM_CHECK_EQ(zephyr::ui::botDisplayName(snapshot, false), "Local Bot");
    LUM_CHECK_EQ(zephyr::ui::botDisplayName(snapshot, true), "HIDDEN");
}

LUM_TEST(BotStatusText, showsExitUntilTheWorldMapIsLoaded) {
    zephyr::bot::BotSnapshot snapshot;
    LUM_CHECK_EQ(zephyr::ui::botWorldLabel(snapshot), std::string("EXIT"));
    snapshot.worldName = "TESTWORLD";
    LUM_CHECK_EQ(zephyr::ui::botWorldLabel(snapshot), std::string("EXIT"));
    snapshot.worldWidth = 100;
    snapshot.worldHeight = 60;
    LUM_CHECK_EQ(zephyr::ui::botWorldLabel(snapshot), snapshot.worldName);
}

LUM_TEST(BotStatusText, aHoldTokenBecomesAReadableLabel) {
    zephyr::bot::BotSnapshot snapshot;
    LUM_CHECK_MSG(loginHoldLabel(snapshot).empty(), "a bot with no hold claimed one");

    snapshot.loginHoldKind = "rate_limited";
    LUM_CHECK_EQ(loginHoldLabel(snapshot), std::string("rate limited"));

    snapshot.loginHoldKind = "wrong_credentials";
    LUM_CHECK_EQ(loginHoldLabel(snapshot), std::string("wrong password"));

    // The reason is not lost: it is what the tooltip shows.
    snapshot.loginHoldKind = "banned";
    snapshot.loginHoldReason = "You are banned for 3 days";
    LUM_CHECK_EQ(loginHoldLabel(snapshot), std::string("Banned"));
    LUM_CHECK_EQ(loginHoldKind(snapshot), StatusKind::Error);
    // The list must use the hold even if the connection still reports Error.
    snapshot.state = zephyr::bot::BotState::Error;
    LUM_CHECK(botIsBanned(snapshot));
    snapshot.loginHoldKind = "rate_limited";
    LUM_CHECK_EQ(loginHoldKind(snapshot), StatusKind::Warning);
    LUM_CHECK(!botIsBanned(snapshot));

    // An unrecognised token is still more useful than an empty chip.
    snapshot.loginHoldKind = "some_new_hold";
    snapshot.loginHoldReason.clear();
    LUM_CHECK_EQ(loginHoldLabel(snapshot), std::string("some_new_hold"));

    LUM_CHECK_EQ(botStateKind(zephyr::bot::BotState::Error), StatusKind::Error);
    LUM_CHECK_EQ(botStateKind(zephyr::bot::BotState::InWorld), StatusKind::Running);
}

// The wire view of a bot's own log. Its two contracts: a frame is recorded only
// when its gate is on (and with the direction it travelled), and a CallFunction
// shows its arguments, which is the half a packet view exists for. Both are
// asserted through a real Bot because the gates are an atomic the network thread
// reads, not a field the caller can poke.
LUM_TEST(WorldCanvas, dropsKeepTheirPixelOffsetAndSeedlingsUseSeedSprites) {
    ImGuiFixture fixture;
    const auto items = rendererItems();
    LUM_CHECK(items != nullptr);
    if (items == nullptr) return;
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, nullptr, items.get());
    loadRendererWorld(bot);
    LUM_CHECK(bot.hasWorld());
    AtlasTextures atlas;
    atlas.setCapacity(4);
    WorldCanvas canvas;
    WorldCanvasState state;
    state.showMissingIds = true;
    state.dropScale = 0.52f;
    ImVec2 origin;
    ImVec2 available;
    atlas.pump(16); // resolve the missing fixture files before measuring fallback geometry
    const ImDrawList* recorded = nullptr;
    fixture.run([&]() {
        canvas.draw(bot, state, atlas, 0);
        // The fixture only draws the one child. Its full name is derived from
        // the parent ID, stable across the test process.
        for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
            if (std::strstr(window->Name, "/##worldcanvas_") != nullptr) {
                recorded = window->DrawList;
                origin = window->DC.CursorStartPos;
                available = ImVec2(window->Size.x - window->WindowPadding.x * 2.0f,
                                   window->Size.y - window->WindowPadding.y * 2.0f);
                break;
            }
        }
    });
    LUM_CHECK(recorded != nullptr);
    if (recorded == nullptr) return;
    const ImDrawList& drawList = *recorded;

    // The smaller icon stays centred on the original sprite's pixel position.
    const ImVector<ImDrawVert>& drop = drawList.VtxBuffer;
    LUM_CHECK(drop.Size >= 4);
    const float fit = std::min(available.x, available.y / 4.0f);
    const float tile = std::min(std::max(fit, kMinTilePixels), kMaxTilePixels);
    const float drawnX = (available.x - tile * 4.0f) * 0.5f;
    const float drawnY = (available.y - tile * 4.0f) * 0.5f;
    const float dropSize = tile * state.dropScale;
    const float inset = (tile - dropSize) * 0.5f;
    const float expectedX = origin.x + drawnX + (72.0f / 32.0f) * tile + inset;
    const float expectedY = origin.y + drawnY + (112.0f / 32.0f) * tile + inset;
    if (drop.Size >= 4) {
        // Every index, not every fourth one: grid lines are two-vertex
        // primitives, so the vertex buffer is not quad-aligned.
        bool found = false;
        for (int i = 0; i + 2 < drop.Size && !found; ++i) {
            found = std::fabs(drop.Data[i].pos.x - expectedX) < 0.02f &&
                    std::fabs(drop.Data[i].pos.y - expectedY) < 0.02f &&
                    std::fabs(drop.Data[i + 1].pos.x - expectedX - dropSize) < 0.02f &&
                    std::fabs(drop.Data[i + 2].pos.y - expectedY - dropSize) < 0.02f;
        }
        LUM_CHECK_MSG(found, "the drop lost its fractional world-pixel position");
    }

    // The two atlas requests are the whole point of the seedling fix. A tile
    // flagged as a seedling asks for the seed sheet; a grown crop asks for the
    // tree sheet. The fixture binary links no atlas resources, so both requests
    // end up in the failure list -- and a regression that routed the seedling
    // through the tree composite would leave the seed sheet unasked for.
    atlas.pump(16);
    const std::vector<std::string> failures = atlas.failures();
    bool seed = false;
    bool tree = false;
    for (const std::string& failure : failures) {
        seed = seed || failure == zephyr::game::kSeedAtlas;
        tree = tree || failure == zephyr::game::kTreeAtlas;
    }
    LUM_CHECK_MSG(seed, "the seedling did not ask for the seed sheet");
    LUM_CHECK_MSG(tree, "the grown crop did not ask for the tree sheet");
}

LUM_TEST(WorldCanvas, npcMarkersKeepFractionalMovementAndClampAtTheDestination) {
    ImGuiFixture fixture;
    const auto items=rendererItems(); LUM_CHECK(items!=nullptr);
    zephyr::bot::Bot bot(1,zephyr::bot::BotConfig{},nullptr,items.get());
    loadRendererWorld(bot);
    AtlasTextures atlas;
    WorldCanvas canvas;
    WorldCanvasState state;
    state.showDrops=false; state.showPlayers=false; state.showGrid=false;
    state.showMissingIds=false;
    const auto clockMs=[] {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    const auto& warning=palette().warning;
    const ImU32 markerColour=ImGui::ColorConvertFloat4ToU32(ImVec4(warning.x,warning.y,warning.z,0.9f));
    struct Marker { ImVec2 centre; ImVec2 worldOrigin; float tile=0; uint64_t before=0,after=0; };
    const auto render=[&](uint64_t elapsed) {
        zephyr::game::Npc npc;
        npc.type=zephyr::game::npcType::kGhost; npc.id=41;
        npc.x=40.0f; npc.y=48.0f; npc.destX=96.0f; npc.destY=48.0f; npc.variant=16.0f;
        const auto anchorNow=clockMs();
        LUM_CHECK(anchorNow>elapsed);
        npc.observedAtMs=anchorNow-elapsed;
        bot.world().world().setNpc(npc);
        Marker result;
        fixture.run([&] {
            result.before=clockMs();
            canvas.draw(bot,state,atlas,0);
            result.after=clockMs();
            const ImGuiWindow* view=nullptr;
            for(const auto* window:ImGui::GetCurrentContext()->Windows)
                if(window->Active && std::strstr(window->Name,"/##worldcanvas_")!=nullptr) {view=window;break;}
            LUM_CHECK(view!=nullptr);
            const ImVec2 available(view->Size.x-2.0f*view->WindowPadding.x,view->Size.y-2.0f*view->WindowPadding.y);
            result.tile=std::clamp(std::min(available.x/4.0f,available.y/4.0f),kMinTilePixels,kMaxTilePixels);
            result.worldOrigin=ImVec2(view->DC.CursorStartPos.x+(available.x-result.tile*4.0f)*0.5f,
                                      view->DC.CursorStartPos.y+(available.y-result.tile*4.0f)*0.5f);
            ImVec2 total(0,0); unsigned count=0;
            // The marker's 0.9-alpha fill differs from its opaque text label.
            // Averaging the regular circle vertices yields its actual centre.
            for(const auto& vertex:view->DrawList->VtxBuffer) if(vertex.col==markerColour) {
                total.x+=vertex.pos.x; total.y+=vertex.pos.y; ++count;
            }
            LUM_CHECK_MSG(count>=12,"the predicted NPC marker was not drawn");
            result.centre=ImVec2(total.x/count,total.y/count);
        },3);
        const float beforeX=40.0f+16.0f*static_cast<float>(result.before-npc.observedAtMs)/1000.0f;
        const float afterX=40.0f+16.0f*static_cast<float>(result.after-npc.observedAtMs)/1000.0f;
        const float drawnX=(result.centre.x-result.worldOrigin.x)/result.tile*32.0f-16.0f;
        const float drawnY=(result.centre.y-result.worldOrigin.y)/result.tile*32.0f-16.0f;
        LUM_CHECK(drawnX>=std::min(beforeX,96.0f)-0.05f);
        LUM_CHECK(drawnX<=std::min(afterX,96.0f)+0.05f);
        LUM_CHECK_NEAR(drawnY,48.0f,0.05);
        return drawnX;
    };
    // Age the same movement anchor instead of sleeping: raw x/y remain fixed,
    // so a renderer using packet coordinates or tile rounding fails this test.
    const float early=render(1000);
    const float later=render(2000);
    LUM_CHECK(later>early+8.0f);
    LUM_CHECK_NEAR(render(60000),96.0f,0.05);
}

LUM_TEST(WorldCanvas, performanceColoursComeFromTheDecodedPixels) {
    ImGuiFixture fixture;
    TemporaryDirectory temp;
    writeColourAtlas(temp.path / "cache/game/tiles_page2.rttex", true);
    const auto items = rendererItems();
    if (items == nullptr) return;
    AtlasTextures atlas;
    atlas.setAssetRoot(temp.path.string());
    const auto* dirt = items->find(2);
    const auto* seed = items->find(3);
    AtlasTextures::EntryState state;
    zephyr::game::BgraColor colour;
    LUM_CHECK(!atlas.itemColour(*dirt, {0, 0, 2}, state, colour));
    LUM_CHECK(state == AtlasTextures::EntryState::Pending);
    atlas.pump();
    LUM_CHECK(atlas.itemColour(*dirt, {0, 0, 2}, state, colour));
    LUM_CHECK(state == AtlasTextures::EntryState::Resident);
    LUM_CHECK_EQ(static_cast<int>(colour.r), 169);
    LUM_CHECK_EQ(static_cast<int>(colour.g), 85);
    LUM_CHECK_EQ(static_cast<int>(colour.b), 0);
    LUM_CHECK_EQ(atlas.residentCount(), 0u);
    atlas.setCapacity(4);
    LUM_CHECK(atlas.itemColour(*dirt, {0, 0, 2}, state, colour));
    LUM_CHECK(!atlas.itemColour(*seed, {0, 0, 2}, state, colour));
    LUM_CHECK(state == AtlasTextures::EntryState::Pending);
    atlas.pump();
    LUM_CHECK(!atlas.itemColour(*seed, {0, 0, 2}, state, colour));
    LUM_CHECK(state == AtlasTextures::EntryState::Missing);
    LUM_CHECK(!atlas.itemColour(*seed, {0, 0, 2}, state, colour));
    LUM_CHECK_EQ(atlas.queuedCount(), 0u);
    LUM_CHECK_EQ(atlas.residentCount(), 0u);
}

LUM_TEST(WorldCanvas, performanceHidesSeedsAndDropsWithoutChangingLocalChoices) {
    ImGuiFixture fixture;
    const auto items = rendererItems();
    if (items == nullptr) return;
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, nullptr, items.get());
    loadRendererWorld(bot);
    AtlasTextures atlas;
    WorldCanvas canvas;
    WorldCanvasState state;
    const ImDrawList* recorded = nullptr;
    fixture.run([&] {
        canvas.draw(bot, state, atlas, 2, true);
        for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
            if (std::strstr(window->Name, "/##worldcanvas_") != nullptr) recorded = window->DrawList;
        }
    });
    LUM_CHECK(recorded != nullptr);
    if (recorded == nullptr) return;
    int runs = 0;
    int tiles = 0;
    const ImVec2 whiteUv = ImGui::GetDrawListSharedData()->TexUvWhitePixel;
    for (int i = 0; i + 5 < recorded->IdxBuffer.Size; ++i) {
        if (recorded->IdxBuffer[i] + 1 == recorded->IdxBuffer[i + 1] &&
            recorded->IdxBuffer[i] + 2 == recorded->IdxBuffer[i + 2] &&
            recorded->IdxBuffer[i] == recorded->IdxBuffer[i + 3] &&
            recorded->IdxBuffer[i] + 2 == recorded->IdxBuffer[i + 4] &&
            recorded->IdxBuffer[i] + 3 == recorded->IdxBuffer[i + 5]) {
            const ImDrawVert& a = recorded->VtxBuffer[recorded->IdxBuffer[i]];
            const ImDrawVert& c = recorded->VtxBuffer[recorded->IdxBuffer[i + 2]];
            if (a.uv.x == whiteUv.x && a.uv.y == whiteUv.y &&
                (c.pos.x - a.pos.x) > 4.0f && (c.pos.y - a.pos.y) > 4.0f) {
                ++runs;
                tiles += static_cast<int>(std::lround((c.pos.x - a.pos.x) / (c.pos.y - a.pos.y)));
            }
        }
    }
    LUM_CHECK_EQ(runs, 4);
    LUM_CHECK_EQ(tiles, 14); // 16 tiles, minus two seeds; the drop is not drawn.
    LUM_CHECK(!state.flatBlocks);
}

LUM_TEST(WorldCanvas, playersUseServerColoursAndCataloguedClothingLayers) {
    ImGuiFixture fixture;
    const auto items = rendererItems();
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, nullptr, items.get());
    loadRendererWorld(bot);
    zephyr::game::Player player;
    player.netId = 7;
    player.worldX = 32.0f;
    player.worldY = 34.0f; // standing on the floor at the top of row 2
    player.clothing[zephyr::game::clothingSlot::kShirt] = 36;
    player.skinColor = 0x13345677u; // BGRA: r=0x56, g=0x34, b=0x13.
    player.hairColor = 0x11223344u;
    bot.players().add(player);

    AtlasTextures atlas;
    WorldCanvas canvas;
    WorldCanvasState state;
    const ImDrawList* recorded = nullptr;
    float floorY = 0.0f;
    float screenTile = 0.0f;
    fixture.run([&]() {
        canvas.draw(bot, state, atlas, 0);
        for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
            if (std::strstr(window->Name, "/##worldcanvas_") != nullptr) {
                recorded = window->DrawList;
                // The fixture has four rows and the floor is at the map centre.
                floorY = window->InnerRect.GetCenter().y;
                screenTile = std::clamp(std::min(window->InnerRect.GetWidth(),
                                                 window->InnerRect.GetHeight()) / 4.0f,
                                        kMinTilePixels, kMaxTilePixels);
                break;
            }
        }
    });
    LUM_CHECK(recorded != nullptr);
    if (recorded != nullptr) {
        float firstY = floorY;
        float lastY = 0.0f;
        for (int i = 0; i < recorded->VtxBuffer.Size; ++i) {
            const ImDrawVert& vertex = recorded->VtxBuffer[i];
            if (vertex.col == IM_COL32(0x56, 0x34, 0x13, 255)) {
                firstY = std::min(firstY, vertex.pos.y);
                lastY = std::max(lastY, vertex.pos.y);
            }
        }
        LUM_CHECK_MSG(firstY < lastY, "the avatar did not use the server skin colour");
        LUM_CHECK(std::fabs((firstY + lastY) * 0.5f - (floorY - screenTile * 0.5f)) < 4.0f);
    }
    LUM_CHECK(atlas.queuedCount() > 0);
    atlas.pump(16);
    bool shirt = false;
    for (const std::string& failure : atlas.failures()) {
        shirt = shirt || failure == "player_shirt.rttex";
    }
    LUM_CHECK_MSG(shirt, "the worn item never requested its catalogued clothing sheet");
}

LUM_TEST(WireLog, aFrameIsRecordedOnlyWhenItsGateIsOn) {
    zephyr::core::EventBus bus;
    zephyr::game::ItemDatabase items;
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, &bus, &items);

    const zephyr::protocol::GamePacket packet = zephyr::protocol::GamePacket::makeText(
        zephyr::protocol::netid::GameMessage, "action|hello");

    bot.logPacket(false, packet);
    std::vector<zephyr::bot::BotLogRecord> records = bot.packetRecords();
    LUM_CHECK_EQ(records.size(), std::size_t{1});
    LUM_CHECK_MSG(records[0].message.rfind("<< ", 0) == 0, "an incoming frame was not marked as such");
    LUM_CHECK_MSG(records[0].message.find("action|hello") != std::string::npos,
                  "a text frame lost its text");

    // Same frame, its gate off.
    zephyr::bot::BotConfig::PacketLogSettings gates = bot.config().packetLog;
    gates.gameMessage = false;
    bot.setPacketLog(gates);
    bot.logPacket(false, packet);
    LUM_CHECK_EQ(bot.packetRecords().size(), std::size_t{1});

    // Back on: the gate is not one-way.
    gates.gameMessage = true;
    bot.setPacketLog(gates);
    bot.logPacket(true, packet);
    records = bot.packetRecords();
    LUM_CHECK_EQ(records.size(), std::size_t{2});
    LUM_CHECK_MSG(records[1].message.rfind(">> ", 0) == 0, "a sent frame was not marked as such");

    // A frame with no gate at all never reaches the ring whatever the settings.
    const zephyr::protocol::GamePacket unknown(99, std::vector<uint8_t>{1, 2, 3});
    bot.logPacket(false, unknown);
    LUM_CHECK_EQ(bot.packetRecords().size(), std::size_t{2});

    bot.clearLog();
    LUM_CHECK_MSG(bot.packetRecords().empty(), "Clear left wire lines behind");
}

LUM_TEST(WireLog, aCallFunctionShowsItsArgumentsNumbered) {
    zephyr::core::EventBus bus;
    zephyr::game::ItemDatabase items;
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, &bus, &items);

    zephyr::protocol::VariantList arguments;
    arguments.push_back(zephyr::protocol::Variant("OnTalkBubble"));
    arguments.push_back(zephyr::protocol::Variant(static_cast<int32_t>(51)));
    const zephyr::protocol::GameUpdatePacket update =
        zephyr::protocol::GameUpdatePacket::callFunction("OnTalkBubble", arguments);

    bot.logPacket(false, update.toPacket());
    const std::vector<zephyr::bot::BotLogRecord> records = bot.packetRecords();
    LUM_CHECK_EQ(records.size(), std::size_t{1});
    LUM_CHECK_MSG(records[0].message.find("OnTalkBubble") != std::string::npos,
                  "the CallFunction line did not name the function");
    LUM_CHECK_MSG(records[0].message.find("\n   0: ") != std::string::npos,
                  "the first argument was not dumped");
    LUM_CHECK_MSG(records[0].message.find("\n   1: 51") != std::string::npos,
                  "the second argument lost its value");

    // The arguments ride the variant list gate, not the frame's: a reader who
    // turned the list off still gets the header line.
    zephyr::bot::BotConfig::PacketLogSettings gates = bot.config().packetLog;
    gates.variantList = false;
    bot.setPacketLog(gates);
    bot.clearLog();
    bot.logPacket(false, update.toPacket());
    const std::vector<zephyr::bot::BotLogRecord> headerOnly = bot.packetRecords();
    LUM_CHECK_EQ(headerOnly.size(), std::size_t{1});
    LUM_CHECK_MSG(headerOnly[0].message.find("\n   0: ") == std::string::npos,
                  "the argument dump ignored the variant list gate");
    LUM_CHECK_MSG(headerOnly[0].message.find("GUP(") != std::string::npos,
                  "turning the list off also dropped the header");
}

LUM_TEST(WorldCanvas, theScrollOffsetStopsAtTheWorldEdge) {
    // A world exactly as big as the view has nothing to scroll to, so the offset
    // stays centred -- this is the case the bot detail picture is built on, and a
    // stale offset here would push rows off the bottom of its box.
    LUM_CHECK_EQ(WorldCanvas::scrolledOffset(0.0f, 40.0f, 700.0f, 700.0f), 0.0f);
    LUM_CHECK_EQ(WorldCanvas::scrolledOffset(-80.0f, 0.0f, 700.0f, 700.0f), 0.0f);
    // A world taller or wider than the view scrolls, and the range is half the
    // overhang each way, so neither edge can be scrolled past.
    LUM_CHECK_EQ(WorldCanvas::scrolledOffset(0.0f, 10.0f, 900.0f, 700.0f), 10.0f);
    LUM_CHECK_EQ(WorldCanvas::scrolledOffset(0.0f, 500.0f, 900.0f, 700.0f), 100.0f);
    LUM_CHECK_EQ(WorldCanvas::scrolledOffset(0.0f, -500.0f, 900.0f, 700.0f), -100.0f);
    // One axis only: a tall world does not move sideways.
    LUM_CHECK_EQ(WorldCanvas::scrolledOffset(0.0f, 30.0f, 700.0f, 900.0f), 0.0f);
}

LUM_TEST(WorldCanvas, followCameraAppliesZoomFloorAndStopsAtTheWorldEdge) {
    ImGuiFixture fixture;
    ImGui::GetIO().DisplaySize = ImVec2(240.0f, 240.0f);
    const auto items = rendererItems();
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, nullptr, items.get());
    loadRendererWorld(bot);
    bot.players().setLocalPlayer(1);
    AtlasTextures atlas;
    WorldCanvas canvas;
    WorldCanvasState state;
    state.allowZoom = true;
    state.followPlayer = true;
    state.minTilePixels = 100.0f;
    state.minZoomTilePixels = 80.0f;
    state.zoomFactor = 0.25f;

    fixture.run([&] { canvas.draw(bot, state, atlas, 0); });
    LUM_CHECK(std::fabs(state.zoomFactor - 0.8f) < 0.001f);
    LUM_CHECK(state.panX > 0.0f);
    LUM_CHECK(state.panY > 0.0f);
    const float initialPanX = state.panX;

    LUM_CHECK(bot.players().updatePosition(1, 3, 0, 0, 0, zephyr::game::PlayerState::Walking));
    fixture.run([&] { canvas.draw(bot, state, atlas, 0); });
    LUM_CHECK(std::fabs(state.panX + initialPanX) < 0.001f);
    LUM_CHECK(state.panY > 0.0f);
}

LUM_TEST(WorldCanvas, wrenchModeDrawsAnOverlayOnWrenchableTiles) {
    ImGuiFixture fixture;
    const auto items = rendererItems(3);
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, nullptr, items.get());
    loadRendererWorld(bot);
    AtlasTextures atlas;
    WorldCanvas canvas;
    WorldCanvasState state;
    state.gameLook = true;
    state.flatBlocks = true;
    state.showDrops = false;
    state.showPlayers = false;
    const auto draw = [&] { canvas.draw(bot, state, atlas, 0); };
    const auto vertices = [] {
        for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
            if (std::strstr(window->Name, "/##worldcanvas_") != nullptr) return window->DrawList->VtxBuffer.Size;
        }
        return 0;
    };
    fixture.run(draw, 2);
    const int baseline = vertices();
    LUM_CHECK(baseline > 0);
    LUM_CHECK_EQ(atlas.queuedCount(), size_t{0});
    state.showWrenches = true;
    fixture.run(draw);
    LUM_CHECK(vertices() > baseline);
    LUM_CHECK(atlas.queuedCount() > 0);
    atlas.pump(16);
    const auto failures = atlas.failures();
    LUM_CHECK(std::find(failures.begin(), failures.end(), "wrench_test.rttex") != failures.end());
    state.allowClick = false;
    fixture.run(draw);
    LUM_CHECK_EQ(vertices(), baseline);
}

LUM_TEST(WorldCanvas, playerWrenchTakesTheClickAwayFromTheTile) {
    ImGuiFixture fixture;
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(256.0f, 256.0f);
    const auto items = rendererItems();
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, nullptr, items.get());
    loadRendererWorld(bot);
    zephyr::game::Player player;
    player.netId = 7;
    player.name = "Player";
    player.worldX = 48.0f;
    player.worldY = 96.0f - zephyr::game::kPlayerFeetOffsetPixels;
    bot.players().add(player);
    AtlasTextures atlas;
    WorldCanvas canvas;
    WorldCanvasState state;
    state.gameLook = true;
    state.flatBlocks = true;
    state.showWrenches = true;
    state.minZoomTilePixels = 64.0f;
    const auto draw = [&] { canvas.draw(bot, state, atlas, 0); };
    ImVec2 wrenchCenter;
    fixture.run([&] {
        const float nameWidth = ImGui::CalcTextSize(player.name.c_str()).x;
        const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
        const float height = ImGui::GetFontSize();
        draw();
        const ImVec2 center = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()).GetCenter();
        wrenchCenter = ImVec2(center.x + (nameWidth + gap) * 0.5f, center.y - height * 0.5f - 2.0f);
    }, 2);

    io.AddMousePosEvent(wrenchCenter.x, wrenchCenter.y);
    fixture.run(draw);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    fixture.run(draw);
    LUM_CHECK_EQ(state.clickedX, -1);
    LUM_CHECK(!state.holdingTile);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    fixture.run(draw);
    LUM_CHECK_EQ(state.clickedWrenchNetId, 7);
    LUM_CHECK_EQ(state.clickedX, -1);
    fixture.run(draw);
    LUM_CHECK_EQ(state.clickedWrenchNetId, 0);
}

LUM_TEST(WorldCanvas, leftPressOnAMapTileStaysHeldUntilRelease) {
    ImGuiFixture fixture;
    const auto items = rendererItems();
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, nullptr, items.get());
    loadRendererWorld(bot);
    AtlasTextures atlas;
    WorldCanvas canvas;
    WorldCanvasState state;
    const auto draw = [&] { canvas.draw(bot, state, atlas, 0); };
    fixture.run(draw, 2);

    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
    fixture.run(draw);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    fixture.run(draw);
    LUM_CHECK(state.clickedX >= 0);
    LUM_CHECK(state.holdingTile);

    fixture.run(draw, 3);
    LUM_CHECK_EQ(state.clickedX, -1);
    LUM_CHECK(state.holdingTile);

    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    fixture.run(draw);
    LUM_CHECK(!state.holdingTile);
}

LUM_TEST(WorldCanvas, previewZoomResetsAfterThreeIdleSeconds) {
    ImGuiFixture fixture;
    const auto items = rendererItems();
    zephyr::bot::Bot bot(1, zephyr::bot::BotConfig{}, nullptr, items.get());
    loadRendererWorld(bot);
    AtlasTextures atlas;
    WorldCanvas canvas;
    WorldCanvasState state;
    state.allowClick = false;
    state.allowZoom = true;
    state.minTilePixels = 0.0f;
    state.resetViewAfterIdleSeconds = 3.0;
    const auto draw = [&] { canvas.draw(bot, state, atlas, 0); };

    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(420.0f, 360.0f);
    io.DeltaTime = 0.25f;
    fixture.run(draw, 2);
    LUM_CHECK_EQ(state.zoomFactor, 1.0f);

    io.AddMousePosEvent(300.0f, 200.0f);
    fixture.run(draw);
    io.AddMouseWheelEvent(0.0f, 2.0f);
    fixture.run(draw);
    const float zoomedIn = state.zoomFactor;
    LUM_CHECK(zoomedIn > 1.0f);

    io.AddMouseWheelEvent(0.0f, -1.0f);
    fixture.run(draw);
    const float zoomedOut = state.zoomFactor;
    LUM_CHECK(zoomedOut > 1.0f && zoomedOut < zoomedIn);

    fixture.run(draw, 8); // Two seconds without input
    io.AddMousePosEvent(310.0f, 200.0f);
    fixture.run(draw);
    fixture.run(draw, 11); // Mouse movement restarted the timer
    LUM_CHECK_EQ(state.zoomFactor, zoomedOut);

    fixture.run(draw);
    LUM_CHECK_EQ(state.zoomFactor, 1.0f);
    LUM_CHECK_EQ(state.panX, 0.0f);
    LUM_CHECK_EQ(state.panY, 0.0f);
}

LUM_TEST(WorldCanvas, theVisibleTilesAreMeasuredFromTheCanvasOrigin) {
    // The canvas is a child window that does not begin at screen pixel 0. Reading
    // the view from zero is what dropped the right and bottom of every world: at
    // 200 px in, a 700 px view over 100 tiles of 7 px used to stop at tile 72 and
    // leave 27 columns undrawn.
    const auto full = WorldCanvas::visibleTiles(200.0f, 700.0f, 200.0f, 7.0f, 100);
    LUM_CHECK_EQ(full.first, 0);
    LUM_CHECK_EQ(full.second, 99);

    // Scrolled right: the left tiles are gone and the world's last column is still
    // the last tile drawn, never a tile that is not in the world.
    const auto scrolled = WorldCanvas::visibleTiles(200.0f, 700.0f, -100.0f, 10.0f, 100);
    LUM_CHECK_EQ(scrolled.first, 29);
    LUM_CHECK_EQ(scrolled.second, 99);

    // A view larger than the world clamps to the world's own edges.
    const auto wider = WorldCanvas::visibleTiles(0.0f, 2000.0f, 0.0f, 4.0f, 100);
    LUM_CHECK_EQ(wider.first, 0);
    LUM_CHECK_EQ(wider.second, 99);

    // No tile size is a refusal, not a crash.
    const auto none = WorldCanvas::visibleTiles(0.0f, 100.0f, 0.0f, 0.0f, 100);
    LUM_CHECK_EQ(none.first, 0);
    LUM_CHECK_EQ(none.second, -1);
}

LUM_TEST(WorldCanvas, zoomingKeepsThePointUnderTheCursorStill) {
    // The wheel zooms around the cursor, not the centre: the tile the user points
    // at must not slide away, or zooming in reads as a pan. The arithmetic is
    // `pan' = ratio * pan + (1 - ratio) * anchor`, so a point that sat
    // `anchor - pan` from the centre lands back on the same screen pixel.
    const ImVec2 pan(30.0f, -20.0f);
    const ImVec2 anchor(100.0f, -50.0f);
    const float ratio = 1.5f;
    const ImVec2 moved = WorldCanvas::zoomedOffset(pan, anchor, ratio, ImVec2(1600.0f, 1400.0f),
                                                  ImVec2(700.0f, 600.0f));
    LUM_CHECK_EQ(moved.x + ratio * (anchor.x - pan.x), anchor.x);
    LUM_CHECK_EQ(moved.y + ratio * (anchor.y - pan.y), anchor.y);

    // At ratio 1 nothing is scaled, so the pan is exactly what it was.
    const ImVec2 same = WorldCanvas::zoomedOffset(pan, anchor, 1.0f, ImVec2(900.0f, 700.0f),
                                                 ImVec2(700.0f, 600.0f));
    LUM_CHECK_EQ(same.x, pan.x);
    LUM_CHECK_EQ(same.y, pan.y);

    // A zoom that would leave the world stops at the edge, both ways: the anchor
    // loses to the clamp because past the edge the view shows nothing.
    const ImVec2 low = WorldCanvas::zoomedOffset(ImVec2(0.0f, 0.0f), ImVec2(600.0f, 500.0f), 2.0f,
                                                 ImVec2(1400.0f, 1200.0f), ImVec2(700.0f, 600.0f));
    LUM_CHECK_EQ(low.x, -350.0f);
    LUM_CHECK_EQ(low.y, -300.0f);
    const ImVec2 high = WorldCanvas::zoomedOffset(ImVec2(0.0f, 0.0f), ImVec2(-600.0f, -500.0f),
                                                  2.0f, ImVec2(1400.0f, 1200.0f),
                                                  ImVec2(700.0f, 600.0f));
    LUM_CHECK_EQ(high.x, 350.0f);
    LUM_CHECK_EQ(high.y, 300.0f);

    // Zoomed out until the world is smaller than the view there is no range at
    // all, so it sits centred whatever the cursor did.
    const ImVec2 tiny = WorldCanvas::zoomedOffset(ImVec2(120.0f, 80.0f), ImVec2(100.0f, 60.0f),
                                                  0.5f, ImVec2(500.0f, 400.0f),
                                                  ImVec2(700.0f, 600.0f));
    LUM_CHECK_EQ(tiny.x, 0.0f);
    LUM_CHECK_EQ(tiny.y, 0.0f);

    // A broken ratio cannot move the view. `!(ratio > 0)` also catches NaN.
    const ImVec2 bad = WorldCanvas::zoomedOffset(pan, anchor, 0.0f, ImVec2(1600.0f, 1400.0f),
                                                 ImVec2(700.0f, 600.0f));
    LUM_CHECK_EQ(bad.x, pan.x);
    LUM_CHECK_EQ(bad.y, pan.y);
}

LUM_TEST(WorldCanvas, zoomChangesHowMuchOfTheWorldIsVisible) {
    // Zooming in is a bigger tile, and the visible rectangle follows from it: at
    // a fixed 700 px viewport, 200 tiles of 4 px need scrolling while 8 px draws
    // fewer than half as many columns. Zooming out clamps at the world's last
    // tile instead of reporting a column that does not exist.
    const auto normal = WorldCanvas::visibleTiles(0.0f, 700.0f, 0.0f, 4.0f, 200);
    const auto zoomedIn = WorldCanvas::visibleTiles(0.0f, 700.0f, 0.0f, 8.0f, 200);
    const auto zoomedOut = WorldCanvas::visibleTiles(0.0f, 700.0f, 0.0f, 2.0f, 200);
    LUM_CHECK_EQ(normal.second - normal.first + 1, int32_t{176});
    LUM_CHECK_EQ(zoomedIn.second - zoomedIn.first + 1, int32_t{89});
    LUM_CHECK_EQ(zoomedOut.second - zoomedOut.first + 1, int32_t{200});

    // The bounds keep a zoomed tile drawable and useful: the floor factor still
    // leaves at least a pixel, and the floor is not above the fit scale or a
    // world that fits could not be zoomed out from.
    LUM_CHECK(kMinZoom > 0.0f);
    LUM_CHECK(kMinZoom < 1.0f);
    LUM_CHECK(kMaxZoom > 1.0f);
    LUM_CHECK(kMinZoomTilePixels >= 1.0f);
    LUM_CHECK(kMinZoomTilePixels <= kMinTilePixels);
}

LUM_TEST(ConsolePanel, floatingLogRowsAdvanceWithAndWithoutABotTag) {
    ImGuiFixture fixture;
    zephyr::core::AppContext app;
    app.bots = std::make_shared<zephyr::bot::BotManager>(nullptr, nullptr, &app.items);
    zephyr::ui::PanelContext context;
    context.app = &app;
    zephyr::ui::ConsolePanel console;
    zephyr::bot::Bot client(1, zephyr::bot::BotConfig{.name = "Test bot"}, nullptr, &app.items);
    for (int i = 0; i < 8; ++i) {
        zephyr::core::LogRecord appRecord;
        appRecord.message = "App message";
        zephyr::core::Logger::instance().submitUi(appRecord);
        client.logGame("Game message");
    }
    console.openFloating();
    const auto draw = [&] { console.drawFloating(context); };
    fixture.run(draw, 3);
    auto* floating = ImGui::FindWindowByName("Zephyr Console###floating_console");
    LUM_CHECK(floating != nullptr && floating->Active);
    if (floating == nullptr || !floating->Active) return;
    const ImVec2 start = floating->Pos;
    fixture.dragTitleBar(*floating, draw);
    LUM_CHECK(floating->Pos.x > start.x && floating->Pos.y > start.y);
    const auto& windows = ImGui::GetCurrentContext()->Windows;
    const auto found = std::find_if(windows.begin(), windows.end(), [](const ImGuiWindow* window) {
        return std::string_view(window->Name).find("##consolelog") != std::string_view::npos;
    });
    LUM_CHECK(found != windows.end());
    LUM_CHECK((*found)->ContentSize.y >= 16.0f * ImGui::GetTextLineHeight());
    if (found == windows.end()) return;
    ImGuiWindow* logWindow = *found;
    LUM_CHECK(logWindow->ScrollMax.y > 0.0f);

    // Move away from the tail. The panel must show Jump to latest, then clicking
    // it must restore the actual child scroll position to its current maximum.
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(logWindow->Pos.x + logWindow->Size.x * 0.5f,
                        logWindow->Pos.y + logWindow->Size.y * 0.5f);
    io.AddMouseWheelEvent(0.0f, 3.0f);
    // The first wheel frame is deferred while ImGui picks the wheeling window
    // (ambiguous axis), so the delta lands on the second frame.
    fixture.run(draw, 2);
    LUM_CHECK(logWindow->Scroll.y < logWindow->ScrollMax.y);
    fixture.run(draw);
    // ActivateItemByID is the headless harness's click helper: it delivers a
    // real button activation on the next submitted frame without an OS cursor.
    ImGui::ActivateItemByID(floating->GetID("Jump to latest"));
    client.logGame(std::string(600, 'x'));
    fixture.run(draw, 2);
    LUM_CHECK(std::fabs(logWindow->Scroll.y - logWindow->ScrollMax.y) <= 4.0f);
    const float beforeAppend = logWindow->ScrollMax.y;
    client.logGame("Later record");
    fixture.run(draw, 2);
    LUM_CHECK(logWindow->ScrollMax.y > beforeAppend);
    LUM_CHECK(std::fabs(logWindow->Scroll.y - logWindow->ScrollMax.y) <= 4.0f);
}

LUM_TEST(ConsolePanel, dockedLogFollowsTheTailWhenSwitchingBotsAndAfterJump) {
    ImGuiFixture fixture;
    zephyr::core::AppContext app;
    app.bots = std::make_shared<zephyr::bot::BotManager>(nullptr, nullptr, &app.items);
    zephyr::ui::PanelContext context;
    context.app = &app;
    zephyr::ui::ConsolePanel console;

    const auto append = [](uint32_t id, int count) {
        zephyr::core::LogRecord record;
        record.botId = id;
        record.subsystem = "script";
        record.message = std::string(500, 'x');
        for (int i = 0; i < count; ++i) zephyr::core::Logger::instance().submitUi(record);
    };
    append(0, 10);
    append(1, 120);
    append(2, 40);
    console.focusBot(2, "Second");
    const auto draw = [&] { console.draw(context); };
    fixture.run(draw, 3);
    const auto& windows = ImGui::GetCurrentContext()->Windows;
    const auto found = std::find_if(windows.begin(), windows.end(), [](const ImGuiWindow* window) {
        return std::string_view(window->Name).find("##consolelog") != std::string_view::npos;
    });
    LUM_CHECK(found != windows.end());
    if (found == windows.end()) return;
    ImGuiWindow* logWindow = *found;
    const float smallTail = logWindow->ScrollMax.y;
    console.focusBot(1, "First");
    fixture.run(draw, 3);
    LUM_CHECK(logWindow->ScrollMax.y > smallTail);
    LUM_CHECK(std::fabs(logWindow->Scroll.y - logWindow->ScrollMax.y) <= 4.0f);

    ImGui::SetScrollY(logWindow, 0.0f);
    fixture.run(draw, 2);
    append(1, 5);
    fixture.run(draw, 2);
    LUM_CHECK_EQ(logWindow->Scroll.y, 0.0f);
    ImGui::ActivateItemByID(logWindow->ParentWindow->GetID("Jump to latest"));
    append(1, 5);
    fixture.run(draw, 2);
    LUM_CHECK(std::fabs(logWindow->Scroll.y - logWindow->ScrollMax.y) <= 4.0f);
}

LUM_TEST(ScriptPanel, floatingExecutorIsItsOwnMovableWindow) {
    ImGuiFixture fixture;
    zephyr::core::AppContext app;
    // A real, if empty, scripting manager: the panel then draws its list and
    // editor rather than the "unavailable" placeholder, which is the surface the
    // floating window has to carry. Every dependency is left null, exactly as
    // ScriptingTests constructs one.
    app.scripts = std::make_unique<zephyr::scripting::LuaManager>(
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    zephyr::ui::PanelContext context;
    context.app = &app;
    zephyr::ui::ScriptPanel executor;

    executor.openFloating();
    LUM_CHECK(executor.floating());
    const auto draw = [&] { executor.drawFloating(context); };
    fixture.run(draw, 3);

    auto* floating = ImGui::FindWindowByName("Zephyr Executor###floating_executor");
    LUM_CHECK(floating != nullptr && floating->Active);
    if (floating == nullptr || !floating->Active) return;

    // Dragging the title bar moves the window, and the drag must not dismiss the
    // floating state: "Return to Tools" is a separate affordance, not a
    // precondition for moving the window.
    const ImVec2 start = floating->Pos;
    fixture.dragTitleBar(*floating, draw);
    LUM_CHECK(floating->Pos.x > start.x && floating->Pos.y > start.y);
    LUM_CHECK(executor.floating());
}

LUM_TEST(ScriptEditor, overflowingScriptScrollbarUsesValidChildLayout) {
    ImGuiFixture fixture;
    auto& gui = *ImGui::GetCurrentContext();
    int layoutErrors = 0;
    gui.ErrorCallback = [](ImGuiContext*, void* user, const char* message) {
        if (std::string_view(message).find("SetCursorPos") != std::string_view::npos) {
            ++*static_cast<int*>(user);
        }
    };
    gui.ErrorCallbackUserData = &layoutErrors;
    gui.IO.ConfigErrorRecoveryEnableAssert = false;

    zephyr::ui::ScriptEditor editor;
    std::string source;
    for (int i = 0; i < 200; ++i) source += "print('line')\n";
    editor.setSource(std::move(source));
    const auto draw = [&] { editor.draw("test.lua", {}, false); };
    fixture.run(draw, 2);

    ImGuiWindow* child = nullptr;
    for (ImGuiWindow* window : gui.Windows) {
        if (std::string_view(window->Name).find("##editor") != std::string_view::npos) child = window;
    }
    LUM_CHECK(child != nullptr);
    if (child == nullptr) return;
    const ImVec2 track(child->WorkRect.Max.x - 8.0f, child->WorkRect.GetCenter().y);
    gui.IO.AddMousePosEvent(track.x, track.y);
    fixture.run(draw, 2);
    gui.IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    fixture.run(draw);
    LUM_CHECK_EQ(gui.ActiveId, child->GetID("##vertical_scrollbar"));
    gui.IO.AddMousePosEvent(track.x, track.y + 50.0f);
    fixture.run(draw);
    gui.IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    fixture.run(draw);
    LUM_CHECK_EQ(layoutErrors, 0);
}

LUM_TEST(GrowtopiaText, aClippedMessageStaysOneRowAndReportsTheCut) {
    ImGuiFixture imgui;

    float lineHeight = 0.0f;
    float clippedHeight = 0.0f;
    float wrappedHeight = 0.0f;
    bool longCut = false;
    bool shortCut = true;
    bool wrappedCut = true;

    imgui.run([&] {
        lineHeight = ImGui::GetTextLineHeight();
        const ImU32 base = IM_COL32(255, 255, 255, 255);

        // A message far wider than its column, with a code in it. The console
        // draws one record per row, so this must not wrap: a wrapped record
        // pushes every row below it out of alignment with its own timestamp.
        const std::string longMessage = "`4" + std::string(200, 'W') + "`9tail";
        longCut = growtopiaText(longMessage, base, lineHeight * 6.0f);
        clippedHeight = ImGui::GetItemRectSize().y;

        // Short text, with a code: nothing to cut, so no ellipsis and no claim
        // that there was more.
        shortCut = growtopiaText("`2short", base, lineHeight * 6.0f);

        // The wrap mode the bot Logs view uses is unchanged: the same long
        // message wraps (grows taller than one line) and never reports a cut,
        // because there is no column for it to stay inside.
        wrappedCut = growtopiaText(std::string(600, 'W'), base);
        wrappedHeight = ImGui::GetItemRectSize().y;
    });

    LUM_CHECK_MSG(longCut, "a message too wide for its column did not report the cut");
    LUM_CHECK_MSG(clippedHeight <= lineHeight * 1.5f,
                  "the clipped message wrapped; the console grid needs one row per record");
    LUM_CHECK_MSG(!shortCut, "a message that fits claimed to be cut");
    LUM_CHECK_MSG(!wrappedCut, "the wrapping mode reported a cut it cannot make");
    LUM_CHECK_MSG(wrappedHeight > lineHeight * 1.5f,
                  "the wrapping mode stopped wrapping, which is what the bot log view draws with");
}

// Every icon constant must be one valid UTF-8 codepoint AND must appear in the
// glyph range table the font merge uses. Both halves fail silently otherwise:
// a wrong encoding draws a box, and a missing range draws nothing at all, with
// no compile error and no log line. This is the check that would have caught
// `CircleDot` being written as a four-byte sequence for a three-byte codepoint.
LUM_TEST(Theme, theTypeScaleIsOrderedAndTheRadiusIsCompact) {
    // The whole hierarchy rests on these five sizes being distinct and ordered;
    // they were all 13.5 before the 2026-10-31n pass. The radius is the one
    // token every badge, control and card derives from.
    using zephyr::ui::TextStyle;
    const float caption = zephyr::ui::textSize(TextStyle::Caption);
    const float body = zephyr::ui::textSize(TextStyle::Body);
    const float h2 = zephyr::ui::textSize(TextStyle::H2);
    const float h1 = zephyr::ui::textSize(TextStyle::H1);
    const float display = zephyr::ui::textSize(TextStyle::Display);
    LUM_CHECK(caption < body);
    LUM_CHECK(body < h2);
    LUM_CHECK(h2 < h1);
    LUM_CHECK(h1 < display);
    LUM_CHECK(zephyr::ui::activeTheme().rounding == 4.0f);
}

// ---------------------------------------------------------------------------
// The six preset themes.
//
// These exist because a theme that fails contrast is invisible: the text is
// there, the widget is there, and the user sees a shape with nothing written
// on it. There is no crash and nothing in a log, so a palette edit that drops
// a theme below the minimum would ship silently.
// ---------------------------------------------------------------------------

LUM_TEST(Theme, everyPresetMeetsTheWcagAaContrastMinimum) {
    // The check lives in the theme itself so the UI cannot disagree with the
    // test about what "readable" means.
    LUM_CHECK_MSG(zephyr::ui::validateContrast(),
                  "a preset falls below the WCAG AA contrast minimum");
}

LUM_TEST(Theme, everyPresetCarriesTheColourItsNamePromises) {
    // The theme specification fixes three colours per preset: the main
    // background, the surface, and the primary accent. A preset that drifts
    // from them is a preset with a different identity -- this is how the
    // "Purple" theme ended up with a near-white silver accent and no purple
    // anywhere on screen, while every other check still passed.
    struct Anchor {
        zephyr::ui::ThemePreset preset;
        const char* background;
        const char* surface;
        const char* accent;
    };
    const Anchor anchors[] = {
        {zephyr::ui::ThemePreset::Dark, "#03111B", "#041927", "#0878B8"},
        {zephyr::ui::ThemePreset::Light, "#F5F5F7", "#FFFFFF", "#3B82F6"},
        {zephyr::ui::ThemePreset::Blue, "#0B101A", "#141D2B", "#4B91FF"},
        {zephyr::ui::ThemePreset::Red, "#160E12", "#21171C", "#F06470"},
        {zephyr::ui::ThemePreset::Purple, "#110F1A", "#1B1728", "#A78BFA"},
        {zephyr::ui::ThemePreset::Green, "#0D1511", "#16211B", "#55C68A"},
    };
    for (const Anchor& anchor : anchors) {
        const zephyr::ui::ThemePalette p = zephyr::ui::resolveActivePalette(anchor.preset);
        float expected[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        zephyr::ui::colorFromHex(anchor.background, expected);
        LUM_CHECK_MSG(std::fabs(p.background.x - expected[0]) < 0.004f &&
                          std::fabs(p.background.y - expected[1]) < 0.004f &&
                          std::fabs(p.background.z - expected[2]) < 0.004f,
                      anchor.background);
        zephyr::ui::colorFromHex(anchor.surface, expected);
        LUM_CHECK_MSG(std::fabs(p.surface.x - expected[0]) < 0.004f &&
                          std::fabs(p.surface.y - expected[1]) < 0.004f &&
                          std::fabs(p.surface.z - expected[2]) < 0.004f,
                      anchor.surface);
        zephyr::ui::colorFromHex(anchor.accent, expected);
        LUM_CHECK_MSG(std::fabs(p.accent.x - expected[0]) < 0.004f &&
                          std::fabs(p.accent.y - expected[1]) < 0.004f &&
                          std::fabs(p.accent.z - expected[2]) < 0.004f,
                      anchor.accent);
    }

    // The accent is the colour a theme is named after, so it has to carry the
    // hue: a Purple preset whose accent is a desaturated silver is a Dark
    // preset with a different name, whatever its surfaces say. The check is on
    // the dominant channel, because a hue is named by the channel that leads
    // -- a green accent peaks in green, not in blue.
    struct Hue {
        zephyr::ui::ThemePreset preset;
        int dominantChannel; // 0 red, 1 green, 2 blue
        float saturation;    // the minimum spread between the channels
    };
    const Hue hues[] = {
        {zephyr::ui::ThemePreset::Blue, 2, 0.30f},
        {zephyr::ui::ThemePreset::Red, 0, 0.30f},
        {zephyr::ui::ThemePreset::Purple, 2, 0.20f},
        {zephyr::ui::ThemePreset::Green, 1, 0.30f},
    };
    for (const Hue& hue : hues) {
        const zephyr::ui::ThemePalette p = zephyr::ui::resolveActivePalette(hue.preset);
        const float channels[3] = {p.accent.x, p.accent.y, p.accent.z};
        const float maxChannel = std::max({channels[0], channels[1], channels[2]});
        const float minChannel = std::min({channels[0], channels[1], channels[2]});
        LUM_CHECK_MSG(maxChannel - minChannel >= hue.saturation,
                      "the accent carries no hue");
        // The named channel has to be the one that leads.
        LUM_CHECK_MSG(channels[hue.dominantChannel] >= maxChannel - 0.001f,
                      "the accent leads with the wrong channel");
    }
}

LUM_TEST(Theme, allSixPresetsAreDefinedAndDistinct) {
    using zephyr::ui::ThemePreset;
    const ThemePreset presets[] = {ThemePreset::Dark,   ThemePreset::Light,
                                   ThemePreset::Blue,   ThemePreset::Red,
                                   ThemePreset::Purple, ThemePreset::Green};
    // Every preset has to define a background, a surface, an accent and the
    // three text levels. A preset that left one of them at zero would draw
    // something invisible.
    for (const ThemePreset preset : presets) {
        const zephyr::ui::ThemePalette p = zephyr::ui::resolveActivePalette(preset);
        LUM_CHECK_MSG(p.background.w > 0.0f, "the background has no alpha");
        LUM_CHECK_MSG(p.surface.w > 0.0f, "the surface has no alpha");
        LUM_CHECK_MSG(p.accent.w > 0.0f, "the accent has no alpha");
        LUM_CHECK_MSG(p.textPrimary.w > 0.0f, "the primary text has no alpha");
        LUM_CHECK_MSG(p.textSecondary.w > 0.0f, "the secondary text has no alpha");
        LUM_CHECK_MSG(p.textMuted.w > 0.0f, "the muted text has no alpha");
        // A surface that is darker than the background reads as a hole, and a
        // border that is the same colour as the surface is not a border.
        LUM_CHECK_MSG(p.surface.x != p.background.x, "the surface is the background");
        LUM_CHECK_MSG(p.border.x != p.surface.x, "the border is the surface");
    }
    // Two presets that resolve to the same palette are two names for one
    // theme, which is how a "Blue" preset that is really the Dark one ships.
    for (size_t i = 0; i < std::size(presets); ++i) {
        for (size_t j = i + 1; j < std::size(presets); ++j) {
            const zephyr::ui::ThemePalette a = zephyr::ui::resolveActivePalette(presets[i]);
            const zephyr::ui::ThemePalette b = zephyr::ui::resolveActivePalette(presets[j]);
            const bool same = a.background.x == b.background.x &&
                              a.background.y == b.background.y &&
                              a.accent.x == b.accent.x && a.accent.y == b.accent.y;
            LUM_CHECK_MSG(!same, "two presets resolve to the same colours");
        }
    }
}

LUM_TEST(Theme, thePresetNamesRoundTrip) {
    // The name is what the settings file would hold, and the index is what it
    // holds today. Both must name the same theme, or the file and the UI
    // disagree about which theme is selected.
    for (int i = 0; i < zephyr::ui::kThemePresetCount; ++i) {
        const auto preset = static_cast<zephyr::ui::ThemePreset>(i);
        const std::string name = zephyr::ui::themePresetName(preset);
        LUM_CHECK(!name.empty());
        zephyr::ui::ThemePreset parsed = zephyr::ui::ThemePreset::Dark;
        LUM_CHECK(zephyr::ui::themePresetFromName(name, parsed));
        LUM_CHECK(parsed == preset);
        // The name is matched case-insensitively, so a hand-edited settings
        // file is not case sensitive.
        std::string upper = name;
        for (char& c : upper) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        LUM_CHECK(zephyr::ui::themePresetFromName(upper, parsed));
        LUM_CHECK(parsed == preset);
    }
    // An unknown name is refused rather than guessed at: a stale settings file
    // must not silently open a different theme.
    zephyr::ui::ThemePreset parsed = zephyr::ui::ThemePreset::Dark;
    LUM_CHECK(!zephyr::ui::themePresetFromName("chartreuse", parsed));
}

LUM_TEST(FramePacing, usesTheConfiguredForegroundCapAndSlowsBackgroundDrawing) {
    const zephyr::core::Config config;
    LUM_CHECK_EQ(config.getInt(kFrameLimitKey, 0), std::int64_t{kDefaultFrameLimit});
    LUM_CHECK_EQ(clampFrameLimit(-50), kMinFrameLimit);
    LUM_CHECK_EQ(clampFrameLimit(500), kMaxFrameLimit);
    LUM_CHECK(frameInterval(30, true) == frameInterval(60, true) * 2);
    LUM_CHECK(frameInterval(15, true) < frameInterval(15, false));
    LUM_CHECK(frameInterval(144, false) == kBackgroundPumpInterval);
}

LUM_TEST(SettingsForm, longLabelsDoNotOverlapValues) {
    ImGuiFixture fixture;
    fixture.run([] {
        constexpr const char* label = "Measured foreground frame rate with a longer label";
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float labelWidth = ImGui::CalcTextSize(label).x;
        formValue(label, "30 FPS");
        const ImVec2 value = ImGui::GetItemRectMin();
        LUM_CHECK(value.y > start.y || value.x >= start.x + labelWidth);
    }, 2);
}

LUM_TEST(Theme, applyingAPresetChangesTheColoursImmediately) {
    // The theme has to be live: the palette a panel reads is the palette that
    // was applied, without a restart and without a second draw call.
    //
    // applyTheme() writes into ImGui's style, so it needs a context. The
    // fixture provides one; without it the assert fires and the process stops
    // on a message box rather than failing the test.
    ImGuiFixture fixture;

    const zephyr::ui::ThemePalette dark = zephyr::ui::resolveActivePalette(
        zephyr::ui::ThemePreset::Dark);
    const zephyr::ui::ThemePalette light = zephyr::ui::resolveActivePalette(
        zephyr::ui::ThemePreset::Light);

    zephyr::ui::Theme theme;
    theme.preset = zephyr::ui::ThemePreset::Light;
    theme.dpiScale = 1.0f;
    zephyr::ui::applyTheme(theme);
    LUM_CHECK(zephyr::ui::activeTheme().preset == zephyr::ui::ThemePreset::Light);
    const zephyr::ui::Palette applied = zephyr::ui::palette();
    LUM_CHECK(applied.background.x == light.background.x);
    LUM_CHECK(applied.background.y == light.background.y);

    // Back to Dark, and the palette follows. The preset is the only source of
    // the colours: a copy held elsewhere cannot leave a stale palette behind.
    theme.preset = zephyr::ui::ThemePreset::Dark;
    zephyr::ui::applyTheme(theme);
    LUM_CHECK(zephyr::ui::activeTheme().preset == zephyr::ui::ThemePreset::Dark);
    const zephyr::ui::Palette back = zephyr::ui::palette();
    LUM_CHECK(back.background.x == dark.background.x);
    LUM_CHECK(back.background.y == dark.background.y);
}

LUM_TEST(Theme, switchingAfterTheWidgetStackUnwindsUpdatesTheBackground) {
    ImGuiFixture fixture;
    UIManager manager;
    Theme dark;
    dark.preset = ThemePreset::Dark;
    applyTheme(dark);
    const auto oldBackground = ImGui::GetStyleColorVec4(ImGuiCol_ChildBg);
    fixture.run([&] {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(1, 0, 0, 1));
        manager.setThemePreset(ThemePreset::Light);
        LUM_CHECK_EQ(ImGui::GetStyleColorVec4(ImGuiCol_ChildBg).y, 0.0f);
        ImGui::PopStyleColor();
    });
    LUM_CHECK_EQ(ImGui::GetStyleColorVec4(ImGuiCol_ChildBg).x, oldBackground.x);
    UIManagerTestAccess::applyPendingTheme(manager);
    const auto light = resolveActivePalette(ThemePreset::Light);
    LUM_CHECK_EQ(ImGui::GetStyleColorVec4(ImGuiCol_ChildBg).x, light.surface.x);
    LUM_CHECK_EQ(ImGui::GetStyleColorVec4(ImGuiCol_WindowBg).x, light.background.x);
}

LUM_TEST(Theme, theSelectorReportsThePresetThatWasClicked) {
    // The selector is a real widget, so it is driven the way a user drives
    // it: a click on a swatch. The grid's geometry comes back from the widget
    // itself rather than being recomputed here, because a second copy of the
    // layout is what drifts.
    ImGuiFixture fixture;
    zephyr::ui::ThemePreset chosen = zephyr::ui::ThemePreset::Dark;
    bool reported = false;
    ImVec2 cells[6] = {};

    // The first frame establishes the layout.
    fixture.run([&] {
        reported = zephyr::ui::themePresetSelector("theme_test", chosen, cells);
    });
    LUM_CHECK(!reported);

    // The second preset is the one after Dark.
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(cells[1].x + 20.0f, cells[1].y + 8.0f);
    fixture.run([&] {
        reported = zephyr::ui::themePresetSelector("theme_test", chosen, cells);
    });          // hover
    io.AddMouseButtonEvent(0, true);
    fixture.run([&] {
        reported = zephyr::ui::themePresetSelector("theme_test", chosen, cells);
    });          // press
    fixture.run([&] {
        reported = zephyr::ui::themePresetSelector("theme_test", chosen, cells);
    });          // hold
    io.AddMouseButtonEvent(0, false);
    fixture.run([&] {
        reported = zephyr::ui::themePresetSelector("theme_test", chosen, cells);
    });          // release: this is where the button must fire

    LUM_CHECK_MSG(reported, "clicking a swatch reported nothing");
    LUM_CHECK_MSG(chosen == zephyr::ui::ThemePreset::Light,
                  "the click landed on the wrong preset");
}

LUM_TEST(Theme, theSelectorUsesTwoRowsWithoutStretchingAcrossThePage) {
    ImGuiFixture fixture;
    ThemePreset chosen = ThemePreset::Dark;
    ImVec2 cells[6] = {};
    fixture.run([&] { themePresetSelector("theme_grid", chosen, cells); });

    // Coordinate comparisons, not a second copy of the grid's width formula.
    LUM_CHECK_EQ(cells[0].y, cells[1].y);
    LUM_CHECK_EQ(cells[1].y, cells[2].y);
    LUM_CHECK(cells[3].y > cells[0].y);
    LUM_CHECK_EQ(cells[3].y, cells[4].y);
    LUM_CHECK_EQ(cells[4].y, cells[5].y);
    LUM_CHECK_EQ(cells[3].x, cells[0].x);
    LUM_CHECK(cells[1].x > cells[0].x);
    LUM_CHECK(cells[2].x > cells[1].x);
    LUM_CHECK(cells[2].x < ImGui::GetIO().DisplaySize.x);
}

LUM_TEST(License, expiryUsesTheTimestampAndNamesPerpetualLicenses) {
    // A fixed zone makes the expected calendar date independent of this PC.
    _putenv("TZ=UTC");
    _tzset();
    LUM_CHECK_EQ(licenseExpiryText(0), std::string("never"));
    LUM_CHECK_EQ(licenseExpiryText(1798761600), std::string("2027-01-01"));
    _tzset();
}

LUM_TEST(Icons, everyGlyphIsOneCodepointAndIsLoaded) {
    struct Entry {
        const char* glyph;
        const char* name;
    };
    const Entry entries[] = {
#define ZEPHYR_ICON(name) {icon::name, #name},
        ZEPHYR_ICON(Bots)
        ZEPHYR_ICON(User)
        ZEPHYR_ICON(UserGroup)
        ZEPHYR_ICON(List)
        ZEPHYR_ICON(ListCheck)
        ZEPHYR_ICON(Console)
        ZEPHYR_ICON(Executor)
        ZEPHYR_ICON(Proxy)
        ZEPHYR_ICON(Switch)
        ZEPHYR_ICON(Database)
        ZEPHYR_ICON(World)
        ZEPHYR_ICON(Settings)
        ZEPHYR_ICON(Run)
        ZEPHYR_ICON(RunCircle)
        ZEPHYR_ICON(Stop)
        ZEPHYR_ICON(StopCircle)
        ZEPHYR_ICON(Save)
        ZEPHYR_ICON(New)
        ZEPHYR_ICON(Delete)
        ZEPHYR_ICON(Warning)
        ZEPHYR_ICON(Info)
        ZEPHYR_ICON(Error)
        ZEPHYR_ICON(Ok)
        ZEPHYR_ICON(Shield)
        ZEPHYR_ICON(ViewError)
        ZEPHYR_ICON(Refresh)
        ZEPHYR_ICON(Chart)
        ZEPHYR_ICON(Wrench)
        ZEPHYR_ICON(Copy)
        ZEPHYR_ICON(Clock)
        ZEPHYR_ICON(CaretDown)
        ZEPHYR_ICON(CaretUp)
        ZEPHYR_ICON(Spinner)
        ZEPHYR_ICON(Layers)
        ZEPHYR_ICON(SignOut)
        ZEPHYR_ICON(WindowMinimize)
        ZEPHYR_ICON(WindowMaximize)
        ZEPHYR_ICON(WindowRestore)
        ZEPHYR_ICON(CircleDot)
#undef ZEPHYR_ICON
    };

    const ImWchar* ranges = icon::glyphRanges();
    std::vector<unsigned> loaded;
    for (const ImWchar* r = ranges; *r != 0; r += 2) {
        for (unsigned cp = r[0]; cp <= r[1]; ++cp) {
            loaded.push_back(cp);
        }
    }

    int codepoints = 0;
    int missing = 0;
    for (const Entry& entry : entries) {
        const unsigned char* bytes = reinterpret_cast<const unsigned char*>(entry.glyph);
        unsigned codepoint = 0;
        int length = 0;
        if (bytes[0] < 0x80) {
            codepoint = bytes[0];
            length = 1;
        } else if ((bytes[0] & 0xE0) == 0xC0) {
            codepoint = bytes[0] & 0x1F;
            length = 2;
        } else if ((bytes[0] & 0xF0) == 0xE0) {
            codepoint = bytes[0] & 0x0F;
            length = 3;
        } else if ((bytes[0] & 0xF8) == 0xF0) {
            codepoint = bytes[0] & 0x07;
            length = 4;
        } else {
            LUM_CHECK_MSG(false, entry.name);
            continue;
        }
        bool valid = true;
        for (int i = 1; i < length; ++i) {
            if ((bytes[i] & 0xC0) != 0x80) {
                valid = false;
                break;
            }
            codepoint = (codepoint << 6) | (bytes[i] & 0x3F);
        }
        // The next byte must be the terminator: a constant that holds two
        // codepoints would render both, so the assertion is that it is exactly
        // one glyph.
        const bool oneCodepoint = valid && length > 0 && bytes[length] == 0;
        LUM_CHECK_MSG(oneCodepoint, entry.name);
        ++codepoints;
        if (std::find(loaded.begin(), loaded.end(), codepoint) == loaded.end()) {
            ++missing;
            LUM_CHECK_MSG(false, entry.name);
        }
    }

    // The list above is the table: every entry was checked, so a constant that
    // is declared and not listed here is a gap in the test, not a pass. The
    // count is the literal's own length, not a magic number that has to be
    // updated whenever one icon is added or removed.
    LUM_CHECK_MSG(codepoints == static_cast<int>(sizeof(entries) / sizeof(entries[0])),
                  "an icon entry failed to decode");
    LUM_CHECK_MSG(codepoints > 30, "the icon table lost most of its entries");
    LUM_CHECK_MSG(missing == 0, "an icon constant has no glyph range, so it draws nothing");
}

LUM_TEST(GrowId, googleSuggestionsAreSevenRandomUppercaseAlphanumerics) {
    std::mt19937 rng(0x5EED1234u);
    std::vector<std::string> names;
    names.reserve(500);
    bool digitBeforeLast = false;
    bool lastCanBeLetter = false;
    for (int i = 0; i < 500; ++i) {
        const std::string name = generateGrowId(rng);
        LUM_CHECK_EQ(name.size(), size_t{7});
        LUM_CHECK_MSG(name.front() >= 'A' && name.front() <= 'Z', name.c_str());
        for (const char c : name) {
            LUM_CHECK_MSG((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'), name.c_str());
        }
        digitBeforeLast |= name.find_first_of("0123456789") < name.size() - 1;
        lastCanBeLetter |= name.back() >= 'A' && name.back() <= 'Z';
        names.push_back(name);
    }

    LUM_CHECK(digitBeforeLast);
    LUM_CHECK(lastCanBeLetter);
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    LUM_CHECK_MSG(names.size() >= 490, "the generated names lacked variation");
}

LUM_TEST(AccountFile, bulkPasteKeepsFullBundlesAndRejectsPasswordLines) {
    const std::string token(96, 'A');
    const std::string bundle = token + "|11111111111111111111111111111111|00:11:22:33:44:55|NONE0";
    const std::string keyed = "token:" + token + "|rid:11111111111111111111111111111111|mac:00:11:22:33:44:55";
    const auto parsed = zephyr::ui::parseBulkTokens(
        "# accounts\r\n" + token + "\r\nAlice|" + token + "\n" + bundle + "\n" +
        "Bob|" + bundle + "\nLegacy|password\nCarol|" + keyed + "\n");
    LUM_CHECK_EQ(parsed.accounts.size(), 5u);
    LUM_CHECK_EQ(parsed.rejectedLines.size(), 1u);
    if (parsed.accounts.size() != 5 || parsed.rejectedLines.size() != 1) return;
    LUM_CHECK_EQ(parsed.rejectedLines.front(), 6u);
    LUM_CHECK(parsed.accounts[0].name.empty());
    LUM_CHECK_EQ(parsed.accounts[0].ltoken, token);
    LUM_CHECK_EQ(parsed.accounts[1].name, "Alice");
    LUM_CHECK_EQ(parsed.accounts[1].ltoken, token);
    LUM_CHECK(parsed.accounts[2].name.empty());
    LUM_CHECK_EQ(parsed.accounts[2].ltoken, bundle);
    LUM_CHECK_EQ(parsed.accounts[3].name, "Bob");
    LUM_CHECK_EQ(parsed.accounts[3].ltoken, bundle);
    LUM_CHECK_EQ(parsed.accounts[4].name, "Carol");
    LUM_CHECK(parsed.accounts[4].ltoken.starts_with(keyed + "|wk:"));
}

LUM_TEST(AccountFile, bulkPasteNormalizesEachStoreLineAndKeepsItsLabel) {
    const std::string token(96, 'A');
    const std::string mac = "10:11:22:33:44:55";
    const std::string rid(32, '1');
    const std::string wk(32, '2');
    const std::string identity = mac + ":" + rid + ":" + wk;
    const std::string label = "long-account-label@example.example";
    const auto parsed = zephyr::ui::parseBulkTokens("\xEF\xBB\xBF" + label + "|" +
        identity + ":2:" + token + "\r\nWrong|password\n" +
        "Second|" + token + "|" + mac + "|" + rid + "|" + wk + "|macos\n" +
        "Third|" + identity + ":" + token + "|android\n" + token);
    LUM_CHECK_EQ(parsed.accounts.size(), 4u);
    LUM_CHECK_EQ(parsed.rejectedLines.size(), 1u);
    if (parsed.accounts.size() != 4 || parsed.rejectedLines.size() != 1) return;
    LUM_CHECK_EQ(parsed.rejectedLines.front(), 2u);
    LUM_CHECK_EQ(parsed.accounts[0].name, label);
    LUM_CHECK_EQ(parsed.accounts[1].name, "Second");
    const std::string canonical = "token:" + token + "|rid:" + rid + "|mac:" + mac + "|wk:" + wk;
    LUM_CHECK_EQ(parsed.accounts[0].ltoken, canonical + "|platform:2");
    LUM_CHECK_EQ(parsed.accounts[1].ltoken, parsed.accounts[0].ltoken);
    LUM_CHECK_EQ(parsed.accounts[2].name, "Third");
    LUM_CHECK_EQ(parsed.accounts[2].ltoken, canonical + "|platform:4");
    LUM_CHECK_EQ(parsed.accounts[3].ltoken, token);
}

LUM_TEST(AccountFile, separatesTokensFromPasswordsAndReportsBadLines) {
    // The Switch page accepts a dropped/picked .txt. A line is either
    // `name|ltoken`, `user|password`, or a bare ltoken; the separator is the
    // first pipe because a real ltoken may carry pipes of its own. The point of
    // the test is that a password is never stored as a token (and vice versa),
    // and that a line nobody could act on is counted rather than guessed at.
    const std::string token(96, 'A');
    const std::string pipeToken = "B|1111111111111111|2222222222222222|3333333333333333";
    std::string file = "# accounts\r\n";
    file += "\r\n";
    file += "alice|dirtpass\n";
    file += "bob|" + token + "\n";
    file += "carol|" + pipeToken + "\n";
    file += token + "\n";
    file += "  dave | spaced pass  \n";
    file += "// not an entry\n";
    file += "broken\n";
    file += "|passwordonly\n";
    file += "empty|\n";
    const zephyr::ui::AccountFile parsed = zephyr::ui::parseAccountFile(file);
    LUM_CHECK(parsed.accounts.size() == 5);
    LUM_CHECK(parsed.rejectedLines.size() == 3);
    if (parsed.rejectedLines.size() == 3) {
        LUM_CHECK(parsed.rejectedLines[0] == 9);
        LUM_CHECK(parsed.rejectedLines[1] == 10);
        LUM_CHECK(parsed.rejectedLines[2] == 11);
    }
    if (parsed.accounts.size() == 5) {
        const zephyr::ui::FileAccount& alice = parsed.accounts[0];
        LUM_CHECK(!alice.isToken());
        LUM_CHECK(alice.name == "alice");
        LUM_CHECK(alice.username == "alice");
        LUM_CHECK(alice.password == "dirtpass");

        const zephyr::ui::FileAccount& bob = parsed.accounts[1];
        LUM_CHECK(bob.isToken());
        LUM_CHECK(bob.name == "bob");
        LUM_CHECK(bob.ltoken == token);

        const zephyr::ui::FileAccount& carol = parsed.accounts[2];
        LUM_CHECK(carol.isToken());
        LUM_CHECK(carol.name == "carol");
        LUM_CHECK(carol.ltoken == pipeToken);

        const zephyr::ui::FileAccount& bare = parsed.accounts[3];
        LUM_CHECK(bare.isToken());
        LUM_CHECK(bare.name.empty());
        LUM_CHECK(bare.ltoken == token);

        const zephyr::ui::FileAccount& dave = parsed.accounts[4];
        LUM_CHECK(!dave.isToken());
        LUM_CHECK(dave.username == "dave");
        LUM_CHECK(dave.password == "spaced pass");
    }

    // The token/password decision is the length rule, not a guess about the
    // characters: Growtopia's password cap is far below the 32px floor.
    const zephyr::ui::AccountFile shortSecret =
        zephyr::ui::parseAccountFile("x|" + std::string(31, 'a'));
    LUM_CHECK(shortSecret.accounts.size() == 1);
    if (shortSecret.accounts.size() == 1) {
        LUM_CHECK(!shortSecret.accounts[0].isToken());
        LUM_CHECK(shortSecret.accounts[0].password == std::string(31, 'a'));
    }
    const zephyr::ui::AccountFile longSecret =
        zephyr::ui::parseAccountFile("x|" + std::string(32, 'a'));
    LUM_CHECK(longSecret.accounts.size() == 1);
    if (longSecret.accounts.size() == 1) {
        LUM_CHECK(longSecret.accounts[0].isToken());
    }
}

LUM_TEST(CdpWebSocket, frameRoundTrip) {
    const std::string payload = "{\"id\":1,\"method\":\"Network.enable\"}";
    const std::vector<uint8_t> frame =
        zephyr::ui::cdp::CdpWebSocket::frameText(payload);
    LUM_CHECK(frame.size() > 2);
    LUM_CHECK((frame[0] & 0x80u) != 0u);   // FIN
    LUM_CHECK((frame[0] & 0x0Fu) == 0x1u); // text
    LUM_CHECK((frame[1] & 0x80u) != 0u);   // masked client frame

    size_t consumed = 0;
    const auto parsed =
        zephyr::ui::cdp::CdpWebSocket::parseServerFrame(frame.data(), frame.size(), &consumed);
    LUM_CHECK(parsed.hasValue());
    LUM_CHECK(consumed == frame.size());
    LUM_CHECK(parsed.value().final);
    LUM_CHECK(parsed.value().opcode == 0x1u);
    LUM_CHECK(parsed.value().payload == payload);
}

LUM_TEST(CdpWebSocket, continuationFramesAreAssembled) {
    const std::string part1 = "{\"id\":1,\"result\":";
    const std::string part2 = "{\"ok\":true}}";
    std::vector<uint8_t> stream;
    {
        uint8_t head[] = {0x00, static_cast<uint8_t>(part1.size())}; // continuation, not final
        stream.insert(stream.end(), std::begin(head), std::end(head));
        stream.insert(stream.end(), part1.begin(), part1.end());
    }
    {
        uint8_t head[] = {0x80 | 0x1u, static_cast<uint8_t>(part2.size())}; // final text
        stream.insert(stream.end(), std::begin(head), std::end(head));
        stream.insert(stream.end(), part2.begin(), part2.end());
    }
    size_t consumed = 0;
    const auto first =
        zephyr::ui::cdp::CdpWebSocket::parseServerFrame(stream.data(), stream.size(), &consumed);
    LUM_CHECK(first.hasValue());
    LUM_CHECK(!first.value().final);
    LUM_CHECK(first.value().opcode == 0x0u);
    LUM_CHECK(first.value().payload == part1);
    LUM_CHECK(consumed == 2 + part1.size());

    const auto second = zephyr::ui::cdp::CdpWebSocket::parseServerFrame(
        stream.data() + consumed, stream.size() - consumed, &consumed);
    LUM_CHECK(second.hasValue());
    LUM_CHECK(second.value().final);
    LUM_CHECK(second.value().opcode == 0x1u);
    LUM_CHECK(second.value().payload == part2);
    LUM_CHECK(2 + part1.size() + consumed == stream.size());
}

LUM_TEST(CdpWebSocket, connectRefusedIsAnError) {
    const auto ws = zephyr::ui::cdp::CdpWebSocket::connect("ws://127.0.0.1:1", 500);
    LUM_CHECK(ws.hasError());
}

LUM_TEST(BrowserSignIn, successiveAttemptsGetSeparateEmptyProfiles) {
    std::filesystem::path oldPath;
    {
        const zephyr::ui::TemporaryBrowserProfile first;
        LUM_CHECK(!first.path().empty());
        oldPath = first.path();
        LUM_CHECK(std::filesystem::create_directory(oldPath / "session-marker"));
        const zephyr::ui::TemporaryBrowserProfile second;
        LUM_CHECK(!second.path().empty());
        LUM_CHECK(first.path() != second.path());
        LUM_CHECK(std::filesystem::is_empty(second.path()));
        LUM_CHECK(std::filesystem::exists(oldPath / "session-marker"));
    }
    LUM_CHECK(!std::filesystem::exists(oldPath));
}

LUM_TEST(BrowserSignIn, missingBrowserHostFailsFast) {
    constexpr char hostSetting[] = "ZEPHYR_BROWSER_HOST_PATH";
    const auto* original = std::getenv(hostSetting);
    const std::string previous = original ? original : "";
    _putenv_s(hostSetting, "C:\\nonexistent\\zephyr-browser\\BrowserHost.exe");
    zephyr::ui::BrowserSignIn signIn;
    LUM_CHECK(signIn.start("https://example.com/", "user@example.com"));

    zephyr::ui::GoogleSignInResult result;
    int polls = 0;
    while (polls++ < 1000) {
        result = signIn.result();
        if (result.state == zephyr::ui::GoogleSignInState::Failed ||
            result.state == zephyr::ui::GoogleSignInState::Success) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    _putenv_s(hostSetting, previous.c_str());
    LUM_CHECK(result.state == zephyr::ui::GoogleSignInState::Failed);
    LUM_CHECK(result.detail.find("BrowserHost.exe was not found") != std::string::npos);
}

LUM_TEST_MAIN()
