#pragma once

// Auto tutorial: plays the "Welcome to Growtopia" questline on a fresh account.
//
// Owner request (2026-10-30). A Google sign-in with no Growtopia account behind
// it is dropped by `enter_game` alone into its own tutorial world, and the
// server refuses to let it join any other world until the questline is done
// ("You must complete the tutorial first!"). Before this task existed the only
// way through was the retail client.
//
// Everything this task does is grounded in a GrowTrace MITM capture of a retail
// client running the whole tutorial on a fresh Google account (2026-10-30,
// captures/trace-20261030-181823.log; the analysis is in
// docs/tutorial-capture.md). The task's stage list is exactly the server's own
// quest order, the items are the ids the real client placed, and progress is
// gated on the server's console lines rather than on local assumptions: a step
// is done when the server says "completed the task: X", not when this task has
// sent some packets.

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Bot/Automation/AutomationManager.hpp"

namespace zephyr::game {
class World;
} // namespace zephyr::game

namespace zephyr::bot {

class Bot;
struct PathNode;
struct TutorialProgress;

class TutorialTask final : public AutomationTask {
public:
    [[nodiscard]] const char* name() const override { return "auto-tutorial"; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t nowMs) override;
    [[nodiscard]] bool restartable() const override { return false; }

    static bool matchesTutorialWorld(std::string_view account, std::string_view world,
                                     bool redirected);

    /// The exact task titles the server prints, in the order it wants them done
    /// (capture lines 229..2736). Stage i is complete once this title has been
    /// read off an OnConsoleMessage line.
    static constexpr std::size_t kStageCount = 15;
    static const std::array<const char*, kStageCount> kStageTitles;

    // -- wire forms ----------------------------------------------------------
    //
    // Static so the capture bytes can be pinned by a test without a socket,
    // the same precedent as Bot::dialogReturnText.

    /// The `buttonClicked|seed_diary_customization` dialog_return fields, with
    /// the netID echoed twice because the WrenchMenu carries it twice:
    /// `netID|<id>|\nnetID|<id>|\nbuttonClicked|seed_diary_customization\n` (capture
    /// line 1386).
    static std::string seedDiaryReturnFields(uint32_t netId);
    /// The lock_edit answer that sets the first world lock as the home world:
    /// `tilex|<x>|\ntiley|<y>|\nbuttonClicked|set_as_home_world\n\ncheckbox_public|0|
    /// ...` (capture line 2730).
    static std::string lockHomeReturnFields(int32_t tileX, int32_t tileY);
    /// Extracts the title from the server's progress lines:
    /// `Congratulations, You have completed the task: `o<Title>``.` becomes
    /// `<Title>` (capture lines 229, 639, 2736), and `You have completed <name>
    /// questline!` becomes `<name> questline` (capture lines 1362, 2740).
    /// Anything else -- chat, broadcasts, collected-item chatter -- is false.
    static bool completionTitleFrom(const std::string& rawLine, std::string& title);
    static bool progressFrom(std::string_view packet, TutorialProgress& progress);

    // -- tile searches -------------------------------------------------------
    //
    // Static so the corridor fixture in GameTests can pin the search rules with
    // no socket and no ImGui.

    /// Nearest tile whose foreground is `fg` within a Chebyshev box of half
    /// width `radius` around (`px`,`py`), clamped to the world. Chebyshev (a
    /// square, diagonals included) is the same rule the collect range and the
    /// AutoFarm ring use. Ties go to the smallest Manhattan distance. False when
    /// nothing matches.
    static bool findNearestForeground(const game::World& world, int32_t px, int32_t py,
                                      int32_t radius, uint16_t fg, int32_t& outX, int32_t& outY);
    /// Select a foreground tile next to a reachable standing position.
    static bool findReachableForeground(const game::World& world, int32_t px, int32_t py,
                                        uint16_t fg, PathNode& target, PathNode& stance);
    /// Find a clear outdoor position to build or plant directly above solid ground.
    static bool findOutdoorPlacement(const game::World& world, int32_t px, int32_t py,
                                     PathNode& target, PathNode& stance);
    /// Find the first breakable block below a clear shaft and its approach.
    static bool findDigTarget(const game::World& world, int32_t px, int32_t py,
                              PathNode& target, PathNode& stance);
    /// Same search, matching the *background* id. A Cave Background is a
    /// background tile with foreground 0, so the foreground search cannot see it.
    static bool findNearestBackground(const game::World& world, int32_t px, int32_t py,
                                      int32_t radius, uint16_t bg, int32_t& outX, int32_t& outY);
    /// Nearest empty tile over a background (`foreground == 0 &&
    /// background != 0`): where a block or a lock can be placed.
    static bool findNearestEmptyOverBackground(const game::World& world, int32_t px, int32_t py,
                                               int32_t radius, int32_t& outX, int32_t& outY);
    /// Scans the whole world downward from row 0. The task uses it to relocate
    /// its own world lock (id 9640) before the home-setting step.
    static bool findForeground(const game::World& world, uint16_t fg, int32_t& outX, int32_t& outY);

    /// Current stage, for the UI and the log.
    [[nodiscard]] std::size_t stage() const noexcept { return stage_; }
    [[nodiscard]] const char* stageTitle() const noexcept;

private:
    /// Which `kStageTitles` index a completed title names, kStageCount for none.
    static std::size_t stageOfTitle(const std::string& title);

    // One action per tick; every act reports whether a packet went out.
    bool actPlaceLock(Bot& bot);
    bool actPunchForeground(Bot& bot, uint16_t fg);
    bool actPunchBackground(Bot& bot, uint16_t bg);
    bool punchFrom(Bot& bot, const PathNode& target, const PathNode& stance);
    bool actCollectDrop(Bot& bot, uint16_t itemId);
    bool actPlaceItem(Bot& bot, uint16_t itemId);
    bool actDigDown(Bot& bot, uint16_t breakItem);
    bool actSeedDiary(Bot& bot);
    bool actSplice(Bot& bot);
    bool actSetHome(Bot& bot, uint64_t nowMs);
    /// Throttled status line: one INFO line per stage and per actual action.
    void note(Bot& bot, const char* fmt, const char* arg = nullptr);

    std::unordered_set<std::string> seenTitles_;
    std::size_t stage_ = 0;
    std::size_t resumeStage_ = 0;
    uint8_t observedCount_ = 0;
    int subStep_ = 0;               // sub-state inside the dialog/splice stages
    bool seedDiaryPending_ = false; // a paced-out complete_seeddiary_tutorial to resend
    bool welcomePopupPending_ = false;
    bool welcomePopupClosed_ = false;
    std::vector<std::pair<int32_t, int32_t>> placedDirt_;
    int32_t spliceTX_ = -1;         // the rock tree that receives the cave-background seed
    int32_t spliceTY_ = -1;
    int32_t lockTX_ = -1;           // own world lock, for the home step
    int32_t lockTY_ = -1;
    bool homeRespawned_ = false;
    uint8_t homeWrenchAttempts_ = 0;
    uint64_t homeDialogSequence_ = 0;
    uint64_t nextHomeActionAtMs_ = 0;
    std::string lastNoted_;         // last log line, so a retry loop stays quiet
    std::string checkpointPath_;
    uint64_t stageStartedAtMs_ = 0;
    uint64_t lastProgressNoteAtMs_ = 0;
};

} // namespace zephyr::bot
