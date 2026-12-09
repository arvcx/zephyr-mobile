// See TutorialTask.hpp for the capture these facts come from.

#include "Bot/Automation/TutorialTask.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

#include "Bot/Bot.hpp"
#include "Bot/Pathfinding/Pathfinder.hpp"
#include "Core/Storage.hpp"
#include "Game/Inventory/Inventory.hpp"
#include "Game/Players/Player.hpp"
#include "Game/Text/ColorCodes.hpp"
#include "Game/World/World.hpp"

namespace zephyr::bot {

// The ids, verified two ways against the capture (2026-10-30): the values the
// retail client put in its own tile-change packets, and gtools/items.db (v27),
// which maps those ids to these names.
namespace {
constexpr uint16_t kDirt = 2;               ///< placed for "Build/Punch Dirt Blocks"
constexpr uint16_t kDirtSeed = 3;           ///< the dirt tree AND the planted seed
constexpr uint16_t kLava = 4;               ///< "Dig Down and Break Lava Blocks"
constexpr uint16_t kLavaSeed = 5;
constexpr uint16_t kRock = 10;
constexpr uint16_t kRockSeed = 11;          ///< plant before the cave-background seed (capture L1664)
constexpr uint32_t kMinRockSeeds = 2;
constexpr size_t kDiscoveryStage = 13;
constexpr uint16_t kCaveBackground = 14;    ///< a BACKGROUND item: punched with fg 0 nearby
constexpr uint16_t kCaveBackgroundSeed = 15;///< spliced next (L1673) and granted free x2
constexpr uint16_t kWrenchItem = 32;        ///< the wrench click, val=32 (capture L2724)
constexpr uint16_t kFirstWorldLock = 9640;  ///< granted free on entry, item id in the lock_edit dialog

/// A deep lava dig can take minutes of paced punches.
constexpr uint64_t kStageTimeoutMs = 300000;
constexpr uint64_t kProgressNoteIntervalMs = 60000;
constexpr int32_t kApproachSteps = 24;
constexpr size_t kMaxRememberedDirt = 64;

bool readFtueString(std::string_view& packet, std::string_view& value) {
    if (packet.empty()) return false;
    const auto tag = static_cast<uint8_t>(packet.front());
    packet.remove_prefix(1);
    size_t length = 0;
    if ((tag & 0xe0) == 0xa0) {
        length = tag & 0x1f;
    } else if (tag == 0xd9 && !packet.empty()) {
        length = static_cast<uint8_t>(packet.front());
        packet.remove_prefix(1);
    } else if (tag == 0xda && packet.size() >= 2) {
        length = (static_cast<size_t>(static_cast<uint8_t>(packet[0])) << 8) |
                 static_cast<uint8_t>(packet[1]);
        packet.remove_prefix(2);
    } else {
        return false;
    }
    if (packet.size() < length) return false;
    value = packet.substr(0, length);
    packet.remove_prefix(length);
    return true;
}

template <typename FindTarget>
bool findReachableAction(const game::World& world, int32_t px, int32_t py,
                         const FindTarget& findTarget, PathNode& target, PathNode& stance,
                         int32_t radius = kApproachSteps, bool allowBlockedOrigin = false) {
    if (findTarget(PathNode{px, py}, target)) {
        stance = {px, py};
        return true;
    }
    for (const PathNode& candidate : Pathfinder::reachable(world, px, py, radius, allowBlockedOrigin)) {
        if (findTarget(candidate, target)) {
            stance = candidate;
            return true;
        }
    }
    return false;
}

bool findGroundedPlacement(const game::World& world, int32_t px, int32_t py,
                           bool outdoors, PathNode& target, PathNode& stance) {
    return findReachableAction(world, px, py, [&](PathNode from, PathNode& to) {
        const game::Tile* standing = world.tile(from.x, from.y);
        if (standing == nullptr || (outdoors && standing->background != 0) ||
            !world.isWalkable(from.x, from.y)) {
            return false;
        }
        for (const auto dx : {-1, 1}) {
            for (const auto dy : {0, -1, 1}) {
                const int32_t x = from.x + dx;
                const int32_t y = from.y + dy;
                const game::Tile* tile = world.tile(x, y);
                if (tile != nullptr && tile->foreground == 0 &&
                    (!outdoors || tile->background == 0) &&
                    world.inBounds(x, y + 1) && !world.isWalkable(x, y + 1)) {
                    to = {x, y};
                    return true;
                }
            }
        }
        return false;
    }, target, stance);
}

bool findActionStance(const game::World& world, int32_t px, int32_t py,
                      PathNode tile, PathNode& stance) {
    PathNode target;
    return findReachableAction(world, px, py, [&](PathNode from, PathNode& to) {
        if (!Pathfinder::isAdjacent(world, from.x, from.y, tile.x, tile.y)) {
            return false;
        }
        to = tile;
        return true;
    }, target, stance);
}

bool placeOut(Bot& bot, int32_t x, int32_t y, uint16_t item, std::string& error,
              bool approach = true) {
    const core::Status st = bot.place(x, y, item, approach);
    if (st.isOk()) {
        return true;
    }
    if (!pacedOut(st)) {
        error = st.error().toString();
    }
    return false;
}
} // namespace

const std::array<const char*, TutorialTask::kStageCount> TutorialTask::kStageTitles = {
    "Lock the World",
    "Punch Dirt Trees",
    "Collect Dirt Block",
    "Build Dirt Blocks",
    "Punch Dirt Blocks",
    "Collect Dirt Seeds",
    "Plant Dirt Seeds",
    "Dig Down and Break Rock Blocks",
    "Break Rocks to Collect Rock Seeds",
    "Open Seed Diary",
    "Break Cave Background to Collect Cave Background Seeds",
    "Splice Rock and Cave Background Seeds",
    "Dig Down and Break Lava Blocks",
    "Discover 5 items!",
    "Set your World Lock as a Home",
};

const char* TutorialTask::stageTitle() const noexcept {
    return stage_ < kStageCount ? kStageTitles[stage_] : "done";
}

bool TutorialTask::matchesTutorialWorld(std::string_view account, std::string_view world,
                                        bool redirected) {
    if (account.empty() || !world.starts_with(account)) {
        return false;
    }
    const auto suffix = world.substr(account.size());
    // A successful join to the GrowID can load a numbered tutorial instance.
    return suffix.empty() ||
           (redirected && suffix.size() == 4 &&
            suffix.find_first_not_of("0123456789") == std::string_view::npos);
}

std::size_t TutorialTask::stageOfTitle(const std::string& title) {
    for (std::size_t i = 0; i < kStageCount; ++i) {
        if (title == kStageTitles[i]) {
            return i;
        }
    }
    return kStageCount;
}

bool TutorialTask::progressFrom(std::string_view packet, TutorialProgress& progress) {
    if (packet.size() < 12) return false;
    const auto byte = [&](size_t at) { return static_cast<uint8_t>(packet[at]); };
    // Captured MessagePack header and first quest row. Additional rows are menu entries.
    if (byte(0) != 0x97 || (byte(5) != 0x91 && byte(5) != 0x92) || byte(6) != 0x99) {
        return false;
    }
    for (size_t i = 1; i <= 3; ++i) {
        if (byte(i) != 0xc2 && byte(i) != 0xc3) return false;
    }
    for (size_t i = 7; i < 12; ++i) {
        if (byte(i) > 0x7f) return false;
    }
    const uint8_t count = byte(10);
    const uint8_t goal = byte(11);
    packet.remove_prefix(12);
    std::string_view campaign;
    std::string_view rawTitle;
    if (!readFtueString(packet, campaign) || !readFtueString(packet, rawTitle) ||
        rawTitle.size() > 96 || packet.empty() || static_cast<uint8_t>(packet.front()) > 0x7f) {
        return false;
    }
    packet.remove_prefix(1);
    std::string_view hints;
    if (!readFtueString(packet, hints)) return false;
    std::string title = game::colorStripped(rawTitle);
    const size_t stage = stageOfTitle(title);
    if (stage == kStageCount) return false;
    const auto expected = stage < 9 ? "Welcome to Growtopia" : stage < 14 ? "Seed Diary" : "Set Home";
    if (campaign != expected || (goal != 0 && count > goal)) return false;
    progress = {std::move(title), count, goal};
    return true;
}

std::string TutorialTask::seedDiaryReturnFields(uint32_t netId) {
    // Capture line 1386, byte for byte: the WrenchMenu embeds netID twice and
    // the answer echoes it twice, then the button's *label*, then the blank
    // final line the client leaves on every dialog answer.
    return "netID|" + std::to_string(netId) + "|\nnetID|" + std::to_string(netId) +
           "|\nbuttonClicked|seed_diary_customization\n\n";
}

std::string TutorialTask::lockHomeReturnFields(int32_t tileX, int32_t tileY) {
    // Capture line 2730: the lock's tile, the Set-as-home button, a blank line
    // (the double \n), then the defaults for every field on that dialog.
    return "tilex|" + std::to_string(tileX) + "|\ntiley|" + std::to_string(tileY) +
           "|\nbuttonClicked|set_as_home_world\n\ncheckbox_public|0\ncheckbox_disable_music|0\n"
           "tempo|100\ncheckbox_disable_music_render|0\nminimum_entry_level|1\n";
}

bool TutorialTask::completionTitleFrom(const std::string& rawLine, std::string& title) {
    static const std::string kTaskMark = "completed the task: ";
    if (const std::size_t mark = rawLine.find(kTaskMark); mark != std::string::npos) {
        std::size_t i = mark + kTaskMark.size();
        // Colour codes: one backtick plus one palette character, e.g. `o.
        while (i + 1 < rawLine.size() && rawLine[i] == '`') {
            i += 2;
        }
        const std::size_t end = rawLine.find('`', i);
        std::string body = rawLine.substr(i, end == std::string::npos ? std::string::npos
                                                                      : end - i);
        while (!body.empty() &&
               (body.back() == '.' || body.back() == '`' || body.back() == ' ')) {
            body.pop_back();
        }
        if (!body.empty()) {
            title = std::move(body);
            return true;
        }
    }
    // "You have completed Welcome to Growtopia questline!" (capture L1362).
    static const std::string kQuestMark = "You have completed ";
    static const std::string kQuestSuffix = " questline!";
    if (rawLine.rfind(kQuestMark, 0) == 0) {
        const std::size_t end = rawLine.find(kQuestSuffix, kQuestMark.size());
        if (end != std::string::npos) {
            title = rawLine.substr(kQuestMark.size(), end - kQuestMark.size()) + " questline";
            return true;
        }
    }
    return false;
}

bool TutorialTask::findNearestForeground(const game::World& world, int32_t px, int32_t py,
                                         int32_t radius, uint16_t fg, int32_t& outX, int32_t& outY) {
    int32_t best = std::numeric_limits<int32_t>::max();
    bool found = false;
    const int32_t minX = std::max(0, px - radius), maxX = std::min(world.width() - 1, px + radius);
    const int32_t minY = std::max(0, py - radius), maxY = std::min(world.height() - 1, py + radius);
    for (int32_t y = minY; y <= maxY; ++y) {
        for (int32_t x = minX; x <= maxX; ++x) {
            const game::Tile* tile = world.tile(x, y);
            if (tile == nullptr || tile->foreground != fg) {
                continue;
            }
            const int32_t d = std::abs(x - px) + std::abs(y - py);
            if (d < best) {
                best = d;
                outX = x;
                outY = y;
                found = true;
            }
        }
    }
    return found;
}

bool TutorialTask::findReachableForeground(const game::World& world, int32_t px, int32_t py,
                                          uint16_t fg, PathNode& target, PathNode& stance) {
    const bool dirtTree = fg == kDirtSeed;
    // The starter house detour can exceed the local search used for mining.
    const int32_t radius = dirtTree ? static_cast<int32_t>(world.tileCount()) : kApproachSteps;
    return findReachableAction(world, px, py, [&](PathNode from, PathNode& to) {
        return (!dirtTree || world.isWalkable(from.x, from.y)) &&
               findNearestForeground(world, from.x, from.y, 1, fg, to.x, to.y);
    }, target, stance, radius, dirtTree);
}

bool TutorialTask::findOutdoorPlacement(const game::World& world, int32_t px, int32_t py,
                                       PathNode& target, PathNode& stance) {
    return findGroundedPlacement(world, px, py, true, target, stance);
}

bool TutorialTask::findDigTarget(const game::World& world, int32_t px, int32_t py,
                                 PathNode& target, PathNode& stance) {
    const int32_t end = std::min(world.height() - 1, py + kApproachSteps);
    for (int32_t y = py + 1; y <= end; ++y) {
        const game::Tile* tile = world.tile(px, y);
        if (tile == nullptr) {
            return false;
        }
        if (world.isWalkable(px, y) &&
            tile->foreground != kDirt && tile->foreground != kRock && tile->foreground != kLava) {
            continue;
        }
        if (tile->foreground == kDirt || tile->foreground == kRock || tile->foreground == kLava ||
            world.isDiggable(px, y)) {
            target = {px, y};
            stance = {px, y - 1};
            return true;
        }
        return false;
    }
    return false;
}

bool TutorialTask::findNearestBackground(const game::World& world, int32_t px, int32_t py,
                                         int32_t radius, uint16_t bg, int32_t& outX, int32_t& outY) {
    int32_t best = std::numeric_limits<int32_t>::max();
    bool found = false;
    const int32_t minX = std::max(0, px - radius), maxX = std::min(world.width() - 1, px + radius);
    const int32_t minY = std::max(0, py - radius), maxY = std::min(world.height() - 1, py + radius);
    for (int32_t y = minY; y <= maxY; ++y) {
        for (int32_t x = minX; x <= maxX; ++x) {
            const game::Tile* tile = world.tile(x, y);
            if (tile == nullptr || tile->foreground != 0 || tile->background != bg) {
                continue;
            }
            const int32_t d = std::abs(x - px) + std::abs(y - py);
            if (d < best) {
                best = d;
                outX = x;
                outY = y;
                found = true;
            }
        }
    }
    return found;
}

bool TutorialTask::findNearestEmptyOverBackground(const game::World& world, int32_t px, int32_t py,
                                                  int32_t radius, int32_t& outX, int32_t& outY) {
    int32_t best = std::numeric_limits<int32_t>::max();
    bool found = false;
    const int32_t minX = std::max(0, px - radius), maxX = std::min(world.width() - 1, px + radius);
    const int32_t minY = std::max(0, py - radius), maxY = std::min(world.height() - 1, py + radius);
    for (int32_t y = minY; y <= maxY; ++y) {
        for (int32_t x = minX; x <= maxX; ++x) {
            const game::Tile* tile = world.tile(x, y);
            if (tile == nullptr || tile->foreground != 0 || tile->background == 0) {
                continue;
            }
            const int32_t d = std::abs(x - px) + std::abs(y - py);
            if (d < best) {
                best = d;
                outX = x;
                outY = y;
                found = true;
            }
        }
    }
    return found;
}

bool TutorialTask::findForeground(const game::World& world, uint16_t fg, int32_t& outX,
                                  int32_t& outY) {
    for (int32_t y = 0; y < world.height(); ++y) {
        for (int32_t x = 0; x < world.width(); ++x) {
            const game::Tile* tile = world.tile(x, y);
            if (tile != nullptr && tile->foreground == fg) {
                outX = x;
                outY = y;
                return true;
            }
        }
    }
    return false;
}

core::Status TutorialTask::start(Bot& bot) {
    if (!bot.hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "auto-tutorial needs the tutorial world loaded");
    }
    stageStartedAtMs_ = 0;
    lastProgressNoteAtMs_ = 0;
    bot.log(core::LogLevel::Info,
            "auto-tutorial: playing the Welcome-to-Growtopia questline (lock, dirt, dig, "
            "seed diary, splice, lava, set home)");
    constexpr std::string_view kGrowIdCharacters =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    std::string account = bot.growId();
    if (!account.empty() && account.size() <= 32 &&
        account.find_first_not_of(kGrowIdCharacters) == std::string::npos) {
        for (char& c : account) {
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        }
        const core::Storage storage(core::Storage::defaultRoot());
        checkpointPath_ = storage.path("bots/tutorial/" + account + ".json");
        const auto checkpoint = storage.readJson(checkpointPath_);
        if (checkpoint.hasValue()) {
            const auto confirmed = stageOfTitle(checkpoint.value().getString("last_confirmed", ""));
            if (confirmed < kStageCount) {
                resumeStage_ = confirmed + 1;
            }
            if (checkpoint.value().getString("build_world", "") == bot.world().name()) {
                const auto& world = bot.world().world();
                for (const auto& tile : checkpoint.value()["placed_dirt"].asArray()) {
                    if (placedDirt_.size() >= kMaxRememberedDirt) break;
                    const auto x = tile.getInt("x", -1);
                    const auto y = tile.getInt("y", -1);
                    if (x >= 0 && x < world.width() && y >= 0 && y < world.height()) {
                        placedDirt_.emplace_back(static_cast<int32_t>(x), static_cast<int32_t>(y));
                    }
                }
            }
        }
    }
    if (findForeground(bot.world().world(), kFirstWorldLock, lockTX_, lockTY_)) {
        if (stage_ == 0) {
            note(bot, "the tutorial world already contains its starter lock");
            stage_ = 1;
        }
    }
    return Status::ok();
}

TaskState TutorialTask::update(Bot& bot, uint64_t nowMs) {
    // The world-select packet clears both the flag and the loaded map.
    if (!bot.isFtueSession()) {
        return TaskState::Completed;
    }
    if (!bot.hasWorld()) {
        return TaskState::Waiting;
    }
    const auto progress = bot.consumeTutorialProgress();
    const auto serverStage = progress ? stageOfTitle(progress->title) : kStageCount;
    if (serverStage < kStageCount) {
        resumeStage_ = std::min(resumeStage_, serverStage);
        for (size_t stage = stage_; stage < serverStage; ++stage) {
            if (stage != kDiscoveryStage) {
                seenTitles_.insert(kStageTitles[stage]);
            }
        }
        if (progress->goal != 0 && progress->count >= progress->goal) {
            seenTitles_.insert(progress->title);
        }
    }
    if (stage_ < resumeStage_ && bot.inventoryReceived() &&
        (lockTX_ >= 0 || !bot.inventory().has(kFirstWorldLock))) {
        stage_ = resumeStage_;
        stageStartedAtMs_ = nowMs;
        lastProgressNoteAtMs_ = nowMs;
        note(bot, "resuming after server-confirmed '%s'", kStageTitles[stage_ - 1]);
    }
    if (stageStartedAtMs_ == 0) {
        stageStartedAtMs_ = nowMs;
    }
    for (const std::string& title : bot.consumeTutorialCompletions()) {
        if (stageOfTitle(title) != kStageCount) {
            seenTitles_.insert(title);
        }
    }
    size_t lastConfirmed = kStageCount;
    while (stage_ < kStageCount) {
        const bool confirmed = seenTitles_.contains(kStageTitles[stage_]);
        if (!confirmed && stage_ != kDiscoveryStage) {
            break;
        }
        if (stage_ == 8 && bot.inventory().countOf(kRockSeed) < kMinRockSeeds &&
            !seenTitles_.contains(kStageTitles[11])) {
            break;
        }
        if (confirmed) {
            note(bot, "server confirmed '%s'", kStageTitles[stage_]);
            lastConfirmed = stage_;
        } else {
            note(bot, "skipping optional Discover 5 items!");
        }
        ++stage_;
        subStep_ = 0;
        observedCount_ = 0;
        stageStartedAtMs_ = nowMs;
        lastProgressNoteAtMs_ = nowMs;
    }
    if (progress && serverStage == stage_ && progress->count > observedCount_) {
        observedCount_ = progress->count;
        stageStartedAtMs_ = nowMs;
        if (progress->goal != 0) {
            char label[48];
            std::snprintf(label, sizeof(label), "%u/%u", static_cast<unsigned>(observedCount_),
                          static_cast<unsigned>(progress->goal));
            note(bot, "server progress %s", label);
        }
    }
    if (serverStage == kStageCount - 1 && stage_ == serverStage && subStep_ == 0) {
        subStep_ = 2;
        note(bot, "Set Home is already active on the server; going to the world lock");
    }
    if (lastConfirmed < kStageCount && !checkpointPath_.empty()) {
        auto checkpoint = core::JsonValue::object();
        checkpoint.set("last_confirmed", kStageTitles[lastConfirmed]);
        if (!placedDirt_.empty() && stage_ <= 4) {
            auto tiles = core::JsonValue::array();
            for (const auto& [x, y] : placedDirt_) {
                auto tile = core::JsonValue::object();
                tile.set("x", x);
                tile.set("y", y);
                tiles.asArray().push_back(std::move(tile));
            }
            checkpoint.set("build_world", bot.world().name());
            checkpoint.set("placed_dirt", std::move(tiles));
        }
        const core::Storage storage(core::Storage::defaultRoot());
        const auto saved = storage.writeJson(checkpointPath_, checkpoint);
        if (!saved.isOk()) {
            bot.log(core::LogLevel::Warn, "auto-tutorial: could not save the last confirmed step");
        }
    }
    if (stage_ >= kStageCount) {
        return TaskState::Completed;
    }
    const char* title = kStageTitles[stage_];
    if (lastProgressNoteAtMs_ == 0) {
        lastProgressNoteAtMs_ = nowMs;
    }
    if (nowMs - lastProgressNoteAtMs_ >= kProgressNoteIntervalMs) {
        lastProgressNoteAtMs_ = nowMs;
        char status[96];
        std::snprintf(status, sizeof(status),
                      "still waiting for server confirmation (%llus)",
                      static_cast<unsigned long long>((nowMs - stageStartedAtMs_) / 1000));
        note(bot, "%s", status);
    }
    if (nowMs - stageStartedAtMs_ > kStageTimeoutMs) {
        char message[128];
        std::snprintf(message, sizeof(message),
                      "stage '%s' saw no server confirmation in %llu s; stopping", title,
                      static_cast<unsigned long long>(kStageTimeoutMs / 1000));
        note(bot, "%s", message);
        bot.noteTutorialStalled(nowMs);
        return TaskState::Failed;
    }
    welcomePopupPending_ |= bot.consumeTutorialWelcomePopup();
    if (welcomePopupPending_ && !welcomePopupClosed_) {
        if (bot.localPlayer() != nullptr && bot.sendTutorialVerb("ftue_start_popup_close").isOk()) {
            welcomePopupClosed_ = true;
            note(bot, "acknowledged the tutorial welcome popup");
        }
        return TaskState::Waiting;
    }

    bool acted = false;
    switch (stage_) {
    case 0: // Lock the World
        acted = actPlaceLock(bot);
        break;
    case 1: // Punch Dirt Trees
        acted = actPunchForeground(bot, kDirtSeed);
        break;
    case 2: // Collect Dirt Block
        acted = actCollectDrop(bot, kDirt);
        break;
    case 3: // Build Dirt Blocks
        acted = actPlaceItem(bot, kDirt);
        break;
    case 4: // Punch Dirt Blocks
        acted = actPunchForeground(bot, kDirt);
        break;
    case 5: // Collect Dirt Seeds
        acted = actCollectDrop(bot, kDirtSeed);
        break;
    case 6: // Plant Dirt Seeds
        acted = actPlaceItem(bot, kDirtSeed);
        break;
    case 7: // Dig Down and Break Rock Blocks
        acted = actDigDown(bot, kRock);
        break;
    case 8: // Break Rocks to Collect Rock Seeds
        acted = actCollectDrop(bot, kRockSeed) || actDigDown(bot, kRock);
        break;
    case 9: // Open Seed Diary
        acted = actSeedDiary(bot);
        break;
    case 10: // Break Cave Background to Collect Cave Background Seeds
        acted = actCollectDrop(bot, kCaveBackgroundSeed) || actPunchBackground(bot, kCaveBackground);
        break;
    case 11: // Splice Rock and Cave Background Seeds
        acted = actSplice(bot);
        break;
    case 12: // Dig Down and Break Lava Blocks
        acted = actCollectDrop(bot, kLavaSeed) || actDigDown(bot, kLava);
        break;
    case 14: // Set your World Lock as a Home
        acted = actSetHome(bot, nowMs);
        break;
    default:
        return TaskState::Completed;
    }
    static_cast<void>(acted);  // one action per tick either way; the console line is the gate
    return TaskState::Waiting;
}

void TutorialTask::note(Bot& bot, const char* fmt, const char* arg) {
    char buffer[256];
    if (arg != nullptr) {
        std::snprintf(buffer, sizeof(buffer), fmt, arg);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%s", fmt);
    }
    if (lastNoted_ == buffer) {
        return;
    }
    lastNoted_ = buffer;
    bot.log(core::LogLevel::Info, "auto-tutorial [%s]: %s", stageTitle(), buffer);
}

bool TutorialTask::actPlaceLock(Bot& bot) {
    if (!bot.inventory().has(kFirstWorldLock)) {
        if (bot.inventoryReceived()) {
            note(bot, "starter lock is missing from both the inventory and this tutorial world");
        }
        return false;
    }
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) {
        return false;
    }
    const game::World& world = bot.world().world();
    int32_t x = 0, y = 0;
    if (!findNearestEmptyOverBackground(world, player->x, player->y, 8, x, y)) {
        return false;
    }
    std::string error;
    const bool out = placeOut(bot, x, y, kFirstWorldLock, error);
    if (!out && !error.empty()) {
        note(bot, "placing the lock failed: %s", error.c_str());
    }
    return out;
}

bool TutorialTask::actPunchForeground(Bot& bot, uint16_t fg) {
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) {
        return false;
    }
    PathNode target;
    PathNode stance;
    const auto& world = bot.world().world();
    const bool placed = stage_ == 4 && !placedDirt_.empty() &&
        findReachableAction(world, player->x, player->y, [&](PathNode from, PathNode& to) {
            for (const auto& [x, y] : placedDirt_) {
                const game::Tile* tile = world.tile(x, y);
                if (tile != nullptr && tile->foreground == fg &&
                    Pathfinder::isAdjacent(world, from.x, from.y, x, y)) {
                    to = {x, y};
                    return true;
                }
            }
            return false;
        }, target, stance);
    if (placed) return punchFrom(bot, target, stance);
    if (stage_ == 4) {
        if (findReachableAction(world, player->x, player->y, [&](PathNode from, PathNode& to) {
                const auto* standing = world.tile(from.x, from.y);
                if (standing == nullptr || standing->background != 0) return false;
                for (const int32_t dx : {-1, 1}) {
                    const auto* exposed = world.tile(from.x + dx, from.y);
                    if (exposed != nullptr && exposed->foreground == kDirt && exposed->background == 0 &&
                        world.isWalkable(from.x + dx, from.y - 1)) {
                        to = {from.x + dx, from.y};
                        return true;
                    }
                }
                return false;
            }, target, stance)) {
            return punchFrom(bot, target, stance);
        }
        note(bot, "no reachable placed or exposed outdoor dirt");
        return false;
    }
    if (!findReachableForeground(world, player->x, player->y, fg, target, stance)) {
        if (fg == kDirtSeed) {
            int32_t x = 0, y = 0;
            note(bot, findForeground(world, fg, x, y)
                          ? "Dirt Trees are present, but no walkable route reaches them"
                          : "the loaded map has no Dirt Tree yet");
        } else {
            note(bot, "no reachable position next to the target block");
        }
        return false;
    }
    return punchFrom(bot, target, stance);
}

bool TutorialTask::punchFrom(Bot& bot, const PathNode& target, const PathNode& stance) {
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) {
        return false;
    }
    if (stance.x != player->x || stance.y != player->y) {
        const core::Status status = bot.walkTo(stance.x, stance.y);
        if (!status.isOk() && !pacedOut(status)) {
            note(bot, "walking to the target failed: %s", status.error().toString().c_str());
        }
        return status.isOk();
    }
    const auto status = bot.punch(target.x, target.y, false);
    if (!status.isOk() && !pacedOut(status)) {
        note(bot, "punch failed: %s", status.error().toString().c_str());
    }
    return status.isOk();
}

bool TutorialTask::actPunchBackground(Bot& bot, uint16_t bg) {
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) {
        return false;
    }
    const auto& world = bot.world().world();
    PathNode target;
    PathNode stance;
    if (!findReachableAction(world, player->x, player->y, [&](PathNode from, PathNode& to) {
            return findNearestBackground(world, from.x, from.y, 1, bg, to.x, to.y);
        }, target, stance)) {
        return false;
    }
    return punchFrom(bot, target, stance);
}

bool TutorialTask::actCollectDrop(Bot& bot, uint16_t itemId) {
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) {
        return false;
    }
    const std::vector<game::DroppedItem> drops = bot.world().world().droppedItems();
    const game::DroppedItem* best = nullptr;
    int32_t bestDist = std::numeric_limits<int32_t>::max();
    for (const game::DroppedItem& drop : drops) {
        if (drop.itemId != itemId) {
            continue;
        }
        const int32_t d = std::abs(drop.tileX() - player->x) + std::abs(drop.tileY() - player->y);
        if (d < bestDist) {
            bestDist = d;
            best = &drop;
        }
    }
    if (best == nullptr) {
        return false;
    }
    if (!Pathfinder::isAdjacent(bot.world().world(), player->x, player->y,
                                best->tileX(), best->tileY())) {
        const auto walked = bot.walkTo(best->tileX(), best->tileY());
        if (!walked.isOk() && !pacedOut(walked)) {
            note(bot, "walking to the drop failed: %s", walked.error().toString().c_str());
        }
        return walked.isOk();
    }
    const core::Status st = bot.collectObject(best->x, best->y, best->uid);
    if (!st.isOk() && !pacedOut(st)) {
        note(bot, "collect failed: %s", st.error().toString().c_str());
    }
    return st.isOk();
}

bool TutorialTask::actPlaceItem(Bot& bot, uint16_t itemId) {
    if (!bot.inventory().has(itemId)) {
        return actCollectDrop(bot, itemId);
    }
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) {
        return false;
    }
    PathNode target;
    PathNode stance;
    if (!findOutdoorPlacement(bot.world().world(), player->x, player->y, target, stance)) {
        note(bot, "no reachable outdoor tile above solid ground");
        return false;
    }
    if (stance.x != player->x || stance.y != player->y) {
        const auto walked = bot.walkTo(stance.x, stance.y);
        if (!walked.isOk() && !pacedOut(walked)) {
            note(bot, "walking outside failed: %s", walked.error().toString().c_str());
        }
        return walked.isOk();
    }
    std::string error;
    const bool out = placeOut(bot, target.x, target.y, itemId, error, false);
    if (out && itemId == kDirt && placedDirt_.size() < kMaxRememberedDirt) {
        const auto cell = std::pair{target.x, target.y};
        if (std::ranges::find(placedDirt_, cell) == placedDirt_.end()) {
            placedDirt_.push_back(cell);
        }
    }
    if (!out && !error.empty()) {
        note(bot, "place failed: %s", error.c_str());
    }
    return out;
}

bool TutorialTask::actDigDown(Bot& bot, uint16_t breakItem) {
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) {
        return false;
    }
    const game::World& world = bot.world().world();
    PathNode target;
    PathNode stance;
    if (findReachableForeground(world, player->x, player->y, breakItem, target, stance) &&
        target.y >= player->y) {
        return punchFrom(bot, target, stance);
    }
    // After opening a shaft, descend to the next block before trying to punch.
    if (findDigTarget(world, player->x, player->y, target, stance)) {
        return punchFrom(bot, target, stance);
    }
    note(bot, "no reachable block to continue digging");
    return false;
}

bool TutorialTask::actSeedDiary(Bot& bot) {
    if (subStep_ == 1) {
        return false;  // Completion verb was sent; wait for the server's task title.
    }
    if (bot.consumeSeedDiaryShown() || seedDiaryPending_) {
        // The RML Seed Diary is on screen: exactly what `complete_seeddiary_tutorial`
        // answers (capture L1388 -> L1390 -> the "Open Seed Diary" line at L1398).
        const core::Status st = bot.sendTutorialVerb("action|complete_seeddiary_tutorial\n");
        seedDiaryPending_ = !st.isOk();
        if (!seedDiaryPending_) {
            subStep_ = 1;
        }
        return !seedDiaryPending_;
    }
    const uint32_t netId = static_cast<uint32_t>(bot.localPlayerNetId());
    if (netId == 0) {
        return false;
    }
    const DialogRequest dialog = bot.lastDialog();
    if (dialog.name == "popup" && std::ranges::any_of(dialog.buttons, [](const auto& button) {
            return button.id == "seed_diary_customization" || button.label == "seed_diary_customization";
        })) {
        // The wrench menu itself: click the Seed Diary button (capture L1386).
        return bot.replyToWrenchDialog(dialog.sequence, seedDiaryReturnFields(netId), ActionKind::Dialog).isOk();
    }
    const core::Status st = bot.wrenchPlayer(netId);
    return !pacedOut(st) && st.isOk();
}

bool TutorialTask::actSplice(Bot& bot) {
    const game::Player* player = bot.localPlayer();
    if (player == nullptr || subStep_ == 2) {
        return false;
    }
    const auto& inventory = bot.inventory();
    if (subStep_ == 0 && inventory.countOf(kRockSeed) < kMinRockSeeds) {
        return actCollectDrop(bot, kRockSeed) || actDigDown(bot, kRock);
    }
    if (!inventory.has(kCaveBackgroundSeed)) {
        return actCollectDrop(bot, kCaveBackgroundSeed) || actPunchBackground(bot, kCaveBackground);
    }
    const auto& world = bot.world().world();
    PathNode target{spliceTX_, spliceTY_};
    PathNode stance;
    if (subStep_ == 0) {
        if (!findGroundedPlacement(world, player->x, player->y, false, target, stance)) {
            return false;
        }
    } else {
        // Wait for the server's placed Rock Tree before putting the second seed on it.
        const auto* tree = world.tile(target.x, target.y);
        if (tree == nullptr || tree->foreground != kRockSeed ||
            !findActionStance(world, player->x, player->y, target, stance)) {
            return false;
        }
    }
    if (stance.x != player->x || stance.y != player->y) {
        return bot.walkTo(stance.x, stance.y).isOk();
    }
    const uint16_t seed = subStep_ == 0 ? kRockSeed : kCaveBackgroundSeed;
    std::string error;
    if (!placeOut(bot, target.x, target.y, seed, error, false)) {
        if (!error.empty()) {
            note(bot, "placing a splice seed failed: %s", error.c_str());
        }
        return false;
    }
    spliceTX_ = target.x;
    spliceTY_ = target.y;
    ++subStep_;
    return true;
}

bool TutorialTask::actSetHome(Bot& bot, uint64_t nowMs) {
    constexpr uint64_t kRespawnWaitMs = 1000;
    constexpr uint64_t kDialogWaitMs = 2500;
    constexpr uint8_t kMaxWrenchAttempts = 3;
    switch (subStep_) {
    case 0: {
        if (!bot.inventory().has(kLavaSeed) && actCollectDrop(bot, kLavaSeed)) {
            return true;
        }
        // The Set-Home questline only starts once the client reports the home-door
        // use (capture L2701 -> L2703). It is a one-time text frame per session.
        const core::Status st = bot.sendTutorialVerb("action|on_use_door_tutorial\n");
        if (!st.isOk()) {
            return false;
        }
        subStep_ = 1;
        note(bot, "sent the tutorial door action");
        return true;
    }
    case 1: {
        // The door use teleported the player out of the lava band; the capture's
        // next frame is a respawn (L2707).
        const core::Status st = bot.respawn();
        if (!st.isOk()) {
            return false;
        }
        homeRespawned_ = true;
        nextHomeActionAtMs_ = nowMs + kRespawnWaitMs;
        subStep_ = 2;
        return true;
    }
    case 2: {
        if (nowMs < nextHomeActionAtMs_) return false;
        const game::World& world = bot.world().world();
        if (lockTX_ < 0 && !findForeground(world, kFirstWorldLock, lockTX_, lockTY_)) {
            note(bot, "cannot find the starter world lock");
            return false;
        }
        const game::Player* player = bot.localPlayer();
        if (player == nullptr) {
            return false;
        }
        PathNode stance;
        if (!findActionStance(world, player->x, player->y, {lockTX_, lockTY_}, stance)) {
            if (!homeRespawned_) {
                note(bot, "lock is out of reach; trying one in-world respawn");
                subStep_ = 1;
            } else {
                note(bot, "no reachable position next to the world lock");
            }
            return false;
        }
        if (stance.x != player->x || stance.y != player->y) {
            const auto walked = bot.walkTo(stance.x, stance.y);
            if (!walked.isOk() && !pacedOut(walked)) {
                note(bot, "walking to the lock failed: %s", walked.error().toString().c_str());
            }
            return walked.isOk();
        }
        // The wrench click on the lock: item 32 with the PLACE flag (capture L2724).
        const auto previousDialog = bot.lastDialog().sequence;
        const core::Status st =
            bot.sendTileAction(player->x, player->y, lockTX_, lockTY_, kWrenchItem, false);
        if (!st.isOk()) {
            if (!pacedOut(st)) note(bot, "wrenching the lock failed: %s", st.error().toString().c_str());
            return false;
        }
        homeDialogSequence_ = previousDialog;
        ++homeWrenchAttempts_;
        nextHomeActionAtMs_ = nowMs + kDialogWaitMs;
        subStep_ = 3;
        note(bot, "wrenched the world lock; waiting for Set as Home World");
        return true;
    }
    case 3: {
        const DialogRequest dialog = bot.lastDialog();
        const auto matchesTile = [&](std::string_view key, int32_t coordinate) {
            const auto value = std::to_string(coordinate);
            return std::ranges::any_of(dialog.embedded, [&](const auto& entry) {
                return entry.first == key && entry.second == value;
            });
        };
        if (dialog.sequence > homeDialogSequence_ && dialog.name == "lock_edit" &&
            matchesTile("tilex", lockTX_) && matchesTile("tiley", lockTY_) &&
            std::ranges::any_of(dialog.buttons, [](const auto& button) {
                return button.id == "set_as_home_world";
            })) {
            const core::Status st =
                bot.replyToWrenchDialog(dialog.sequence, lockHomeReturnFields(lockTX_, lockTY_), ActionKind::Dialog);
            if (!st.isOk()) {
                return false;
            }
            subStep_ = 4;
            note(bot, "submitted Set as Home World; waiting for server confirmation");
            return true;
        }
        if (nowMs >= nextHomeActionAtMs_) {
            if (homeWrenchAttempts_ < kMaxWrenchAttempts) {
                subStep_ = 2;
            } else {
                note(bot, "the lock did not return a matching Set as Home World dialog");
            }
        }
        return false;
    }
    default:
        return false;  // home set; the server line and the menu finish the task
    }
}

} // namespace zephyr::bot
