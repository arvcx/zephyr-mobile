#include "UI/Panels/ConsolePanel.hpp"

#include "UI/UIIcons.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UIWidgets.hpp"
#include "UI/PanelSettings.hpp"
#include "UI/Panels/BotStatusText.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <memory>
#include <fstream>
#include <string>
#include <unordered_set>
#include <vector>

#include <imgui.h>

#include "Bot/BotManager.hpp"
#include "Core/Application.hpp"
#include "Core/Logger.hpp"
#include "Game/Text/ColorCodes.hpp"
#include "UI/UIFonts.hpp"
#include "UI/UINotify.hpp"
#include "UI/UITheme.hpp"

namespace zephyr::ui {

ConsolePanel::ConsolePanel() {
    core::Logger::instance().addSink(std::make_shared<core::CallbackLogSink>(
        [this, guard = sinkGuard_](const core::LogRecord& record) {
            const std::lock_guard lock(guard->mutex);
            if (guard->alive) append(record);
        }));
}

ConsolePanel::~ConsolePanel() {
    const std::lock_guard lock(sinkGuard_->mutex);
    sinkGuard_->alive = false;
    core::Logger::instance().removeSink("ui");
}

void ConsolePanel::focusBot(uint32_t botId, std::string name) {
    botFilter_ = botId;
    botFilterName_ = std::move(name);
    // Park at the newest line: arriving at a filtered console and landing at the
    // top of a 5000 line buffer is how a user concludes there is no output.
    atBottom_ = true;
    autoScroll_ = true;
    jumpPending_ = true;
}

void ConsolePanel::append(const core::LogRecord& record) {
    std::lock_guard lock(mutex_);
    // The panel holds every record ever seen unless the user clears it, so a
    // chatty subsystem cannot grow the buffer without bound. When the ring is
    // full the oldest half is dropped in one erase rather than one at a time:
    // a per-record pop_front would memmove the whole vector on every append.
    if (maxRecords_ > 0 && buffer_.size() >= maxRecords_) {
        buffer_.erase(buffer_.begin(),
                      buffer_.begin() + static_cast<std::ptrdiff_t>(buffer_.size() / 2));
    }
    buffer_.push_back(record);
    buffer_.back().seq = nextSeq_++;
    ++ringVersion_;
}

void ConsolePanel::draw(PanelContext& context) {
    beginPanelPage("console");
    if (floating_) {
        if (actionButton(icon::Console, "Focus floating console")) focusFloating();
        ImGui::SameLine();
        if (actionButton("", "Return here")) closeFloating();
    } else if (actionButton(icon::Console, "Float console", true, nullptr, 0, 0.0f,
                            ButtonVariant::Quiet)) {
        openFloating();
    }
    if (!floating_) {
        drawContents(context);
    }
    endPanelPage();
}

bool ConsolePanel::drawFloating(PanelContext& context) {
    if (!floating_) return false;
    const auto* main = ImGui::GetMainViewport();
    const ImVec2 center(main->WorkPos.x + main->WorkSize.x * 0.5f,
                        main->WorkPos.y + main->WorkSize.y * 0.5f);
    ImGui::SetNextWindowPos(center, ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(800.0f, 440.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(480.0f, 280.0f), ImVec2(FLT_MAX, FLT_MAX));
    ImGuiWindowClass windowClass;
    windowClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
    ImGui::SetNextWindowClass(&windowClass);
    if (focusFloating_) {
        ImGui::SetNextWindowFocus();
        focusFloating_ = false;
    }

    bool returnToPage = false;
    if (ImGui::Begin("Zephyr Console###floating_console", &floating_, ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse) && floating_) {
        returnToPage = ImGui::Button("Return to Tools");
        if (!returnToPage) {
            ImGui::Separator();
            drawContents(context);
        }
    }
    ImGui::End();
    if (returnToPage) closeFloating();
    return returnToPage;
}

void ConsolePanel::drawContents(PanelContext& context) {
    core::AppContext& app = *context.app;
    if (!settingsSeeded_) {
        // logging.ui_capacity is the existing documented key for "records kept
        // in the UI ring buffer"; the Console page is that buffer, so this does
        // not get a second key that could disagree with it.
        //
        // Read once. The value is floored rather than trusted: zero would make
        // append() grow the ring without bound, which is the one thing the ring
        // exists to prevent.
        const int64_t configured = app.config.getInt("logging.ui_capacity", 5000);
        {
            const std::lock_guard lock(mutex_);
            maxRecords_ = static_cast<size_t>(std::clamp<int64_t>(configured, 100, 200000));
        }
        // The two view preferences of this page live in the file as well: read
        // once, so a scroll that turns the auto-scroll off is not undone by
        // the next frame.
        autoScroll_ = configBool(app, "logging.ui_autoscroll", autoScroll_);
        settingsSeeded_ = true;
    }

    // Snapshot under the lock: the sink can append from any subsystem thread
    // while this frame is being drawn. Into the member scratch vector so
    // its capacity is reused across frames (no per-frame allocation).
    uint64_t snapshotVersion;
    size_t bufferedRecords;
    {
        std::lock_guard lock(mutex_);
        snapshot_ = paused_ ? frozen_ : buffer_;
        snapshotVersion = ringVersion_;
        bufferedRecords = buffer_.size();
    }
    const std::vector<core::LogRecord>& snapshot = snapshot_;
    std::unordered_set<uint32_t> hiddenBots;
    if (context.hideJammerBotNames) {
        for (const auto& bot : app.bots->snapshots()) {
            if (bot.hiddenBySignalJammer) hiddenBots.insert(bot.id);
        }
    }
    const auto botLabel = [&](uint32_t id, const std::string& name) {
        return "#" + std::to_string(id) + " " + (hiddenBots.contains(id) ? kHiddenBotName : name);
    };

    // One predicate for every consumer — the view, Copy and Export all agree on
    // what "the lines you can see" means. It is defined before the toolbar
    // because Export runs from that row.
    const auto passesRecord = [this](const core::LogRecord& record) {
        if (botFilter_ != 0 && record.botId != botFilter_) {
            return false;
        }
        const std::string_view subsystem = record.subsystem;
        const bool scripting = subsystem == "script" || subsystem.starts_with("script.") ||
                               subsystem.starts_with("scripting.");
        const Source recordSource = scripting ? Source::Script
                                    : subsystem == "game" ? Source::Growtopia
                                                          : Source::Application;
        if (source_ != Source::All && source_ != recordSource) return false;
        // Matched against the text as drawn, not the raw record: the codes are
        // not on screen, so a phrase the user can read must find its line even
        // when a code sits inside it.
        if (!filter_.empty() &&
            game::colorStripped(record.message).find(filter_) == std::string::npos) {
            return false;
        }
        return true;
    };

    const auto visibleText = [&] {
        std::string result;
        for (const auto& record : snapshot) {
            if (!passesRecord(record)) continue;
            if (record.botId != 0) {
                result += "[" + botLabel(record.botId, record.botName) + "] ";
            }
            if (!record.subsystem.empty()) result += record.subsystem + ' ';
            result += game::colorStripped(record.message) + '\n';
        }
        return result;
    };

    const bool wrapFilters = ImGui::GetContentRegionAvail().x < space(241);
    const auto drawLineLimit = [&] {
        ImGui::SetNextItemWidth(space(21));
        int lineLimit = static_cast<int>(maxRecords_);
        if (ImGui::InputInt("Max lines", &lineLimit, 0, 0)) {
            const int clamped = std::clamp(lineLimit, 100, 200000);
            {
                const std::lock_guard lock(mutex_);
                maxRecords_ = static_cast<size_t>(clamped);
            }
            app.config.setInt("logging.ui_capacity", clamped);
            const core::Status saved = app.config.save(app.configPath());
            if (!saved.isOk()) {
                notify(saved.error().toString(), StatusKind::Error);
            }
        }
        setTooltip("Max lines kept in memory (minimum 100). Older lines are dropped once it is full.");
    };
    const auto drawSourceSelector = [&] {
        ImGui::SetNextItemWidth(140.0f);
        const char* labels[] = {"All sources", "Script", "Growtopia", "Application"};
        if (ImGui::BeginCombo("##console_source", labels[static_cast<int>(source_)])) {
            for (int i = 0; i < IM_ARRAYSIZE(labels); ++i) {
                const auto option = static_cast<Source>(i);
                if (ImGui::Selectable(labels[i], source_ == option)) source_ = option;
            }
            ImGui::EndCombo();
        }
    };
    if (beginToolbarRow("console_filters")) {
        ImGui::SetNextItemWidth(112.0f);
        const std::string label = botFilter_ == 0
            ? "All bots"
            : botLabel(botFilter_, botFilterName_.empty() ? "(deleted)" : botFilterName_);
        if (ImGui::BeginCombo("##bot_filter", label.c_str())) {
            if (ImGui::Selectable("All bots", botFilter_ == 0)) focusBot(0, {});
            for (const auto& candidate : app.bots->snapshots()) {
                const std::string option = botLabel(candidate.id, candidate.name);
                if (ImGui::Selectable(option.c_str(), candidate.id == botFilter_)) {
                    focusBot(candidate.id, candidate.name);
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) {
            setTooltip("Show only one bot's lines. From the Bots table, 'Open console' "
                       "arrives here already filtered.");
        }

        ImGui::SameLine();
        if (ImGui::Button(paused_ ? "Resume" : "Pause")) {
            paused_ = !paused_;
            {
                // Freeze what is on screen: records keep arriving in the
                // background, so the view is held rather than the buffer. The
                // version bump invalidates the cached index list, which refers
                // to the *other* snapshot's size.
                std::lock_guard lock(mutex_);
                if (paused_) {
                    frozen_ = buffer_;
                } else {
                    frozen_.clear();
                }
                ++ringVersion_;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear")) {
            std::lock_guard lock(mutex_);
            // Clear what is on screen. Clearing the whole ring while a bot filter
            // is active would throw away every other bot's history on the way to
            // removing one bot's lines, which is not what "Clear" means here.
            if (botFilter_ == 0) {
                buffer_.clear();
                frozen_.clear();
            } else {
                std::erase_if(buffer_, [&](const core::LogRecord& record) {
                    return record.botId == botFilter_;
                });
                std::erase_if(frozen_, [&](const core::LogRecord& record) {
                    return record.botId == botFilter_;
                });
            }
            ++ringVersion_;
            atBottom_ = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("Copy")) {
            ImGui::SetClipboardText(visibleText().c_str());
            notify("Copied the visible lines", StatusKind::Success);
        }
        ImGui::SameLine();
        if (ImGui::Button("Export")) {
            const std::string path = app.storage.path("logs/console-export.txt");
            std::ofstream stream(path);
            if (stream) stream << visibleText();
            notify(stream ? "Exported console to " + path : "Could not write " + path,
                   stream ? StatusKind::Success : StatusKind::Error);
        }
        if (ImGui::IsItemHovered()) {
            setTooltip("Save the lines currently shown to logs/console-export.txt");
        }
        ImGui::SameLine();
        if (actionButton(icon::Settings, "View", true, "Auto scroll and log capacity", 0, 0.0f,
                         ButtonVariant::Quiet)) {
            ImGui::OpenPopup("##console_view");
        }
        if (ImGui::BeginPopup("##console_view", ImGuiWindowFlags_NoMove)) {
            if (toggleSwitch("console_autoscroll_top", "Auto scroll", autoScroll_,
                             toggleSwitchWidth("Auto scroll"))) {
                if (autoScroll_) jumpPending_ = true;
                persistBool(app, "logging.ui_autoscroll", autoScroll_);
            }
            drawLineLimit();
            ImGui::EndPopup();
        }
        if (!wrapFilters) {
            ImGui::SameLine();
            drawSourceSelector();
            ImGui::SameLine();
            searchInput("console_filter", filter_, "Search messages");
        }
    }
    endToolbarRow();
    if (wrapFilters) {
        if (beginToolbarRow("console_search")) {
            drawSourceSelector();
            ImGui::SameLine();
            searchInput("console_filter", filter_, "Search messages");
        }
        endToolbarRow();
    }

    // Indices rather than copies: the ring holds up to 200000 records and copying
    // the whole thing every frame is the allocation C-10 forbids. The index
    // list is a single vector of ints, and the snapshot copy above reuses the
    // member vector's capacity.
    // Cached against the ring's mutation counter and the filter tuple. A frame
    // that changes nothing reuses the previous index list; typing in the search
    // box or a new record invalidates it. The snapshot itself is copied
    // under the lock once per frame, which is a memcpy, not a colour-code walk.
    if (visibleVersion_ != snapshotVersion || visibleFilter_ != filter_ ||
        visibleSource_ != source_ ||
        visibleBot_ != botFilter_) {
        visible_.clear();
        for (size_t i = 0; i < snapshot.size(); ++i) {
            if (passesRecord(snapshot[i])) {
                visible_.push_back(i);
            }
        }
        visibleVersion_ = snapshotVersion;
        visibleFilter_ = filter_;
        visibleSource_ = source_;
        visibleBot_ = botFilter_;
    }

    const size_t total = visible_.size();
    const size_t unseen = bufferedRecords - std::min(bufferedRecords, snapshot.size());
    ImGui::AlignTextToFramePadding();
    if (paused_) {
        coloredText("Paused — " + countLabel(bufferedRecords, "record") + " buffered, " +
                        std::to_string(unseen) + " unseen",
                    StatusKind::Warning);
    } else {
        const std::string scope =
            botFilter_ == 0 ? std::string() : (" of " + std::to_string(botFilter_));
        mutedText(countLabel(total, "record") + scope);
    }
    // PRD C-6: the control that un-parks the view. Auto-scroll switching itself
    // off when the user scrolls up is the behaviour; this is how they turn it back
    // on without hunting for a checkbox.
    if (!autoScroll_ || !atBottom_) {
        ImGui::SameLine();
        if (actionButton("", "Jump to latest", true,
                         "New lines are arriving below. Click to follow them again.",
                          0, 0.0f, ButtonVariant::Quiet)) {
            autoScroll_ = true;
            jumpPending_ = true;
        }
    }
    ImGui::Separator();

    const Palette p = palette();
    ImGui::PushStyleColor(ImGuiCol_ChildBg,
                          ImVec4(p.editorBg.x, p.editorBg.y, p.editorBg.z, 1.0f));
    const bool consoleLogOpen =
        total > 0 && ImGui::BeginChild("##consolelog", ImVec2(0.0f, 0.0f),
                                       ImGuiChildFlags_Borders,
                                       ImGuiWindowFlags_AlwaysVerticalScrollbar);
    if (consoleLogOpen) {
        const bool useMono = monoFont() != nullptr;
        if (useMono) pushMono();
        const float removeWidth = ImGui::CalcTextSize("x").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const float removeX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - removeWidth;

        // C-10: only the rows on screen are drawn. Without this a 5000 line
        // buffer costs 5000 widget submissions every frame, which is the freeze
        // the requirement exists to prevent.
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(total));
        while (clipper.Step()) {
            for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
                const core::LogRecord& record = snapshot[visible_[static_cast<size_t>(index)]];

                StatusKind kind = StatusKind::Neutral;
                switch (record.level) {
                case core::LogLevel::Trace:
                case core::LogLevel::Debug:
                    kind = StatusKind::Idle;
                    break;
                case core::LogLevel::Info:
                    kind = StatusKind::Neutral;
                    break;
                case core::LogLevel::Warn:
                    kind = StatusKind::Warning;
                    break;
                case core::LogLevel::Error:
                case core::LogLevel::Fatal:
                    kind = StatusKind::Error;
                    break;
                default:
                    break;
                }

                // Start each row with an item before SameLine. Otherwise an optional
                // prefix can reposition the first item onto the previous record.
                if (record.botId != 0) {
                    const std::string tag = "[" + botLabel(record.botId, record.botName) + "]";
                    const std::string shown = ellipsize(tag, ImGui::GetFontSize() * 10.0f);
                    ImGui::TextColored(botColor(record.botId), "%s", shown.c_str());
                    if (shown != tag && ImGui::IsItemHovered()) setTooltip(tag);
                    ImGui::SameLine();
                }
                if (!record.subsystem.empty()) {
                    textEllipsized(record.subsystem, ImGui::GetFontSize() * 10.0f, StatusKind::Idle);
                    ImGui::SameLine();
                }
                const float messageWidth = std::max(1.0f, removeX - ImGui::GetCursorPosX() - spacing);
                const bool cut = growtopiaText(record.message, ImGui::GetColorU32(statusColor(kind)),
                                               messageWidth);
                if (cut && ImGui::IsItemHovered()) {
                    setTooltip(game::colorStripped(record.message));
                }
                ImGui::PushID(static_cast<int>(visible_[static_cast<size_t>(index)]));
                ImGui::SameLine(removeX);
                if (ImGui::SmallButton("x")) {
                    // Identity, not a buffer index: records append on other
                    // threads between the snapshot and this click, so an index
                    // into the snapshot would erase the wrong line.
                    removeRecord(record.seq);
                }
                if (ImGui::IsItemHovered()) {
                    setTooltip("Remove this line");
                }
                ImGui::PopID();
            }
        }
        if (useMono) popFont();

        const bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f;
        const bool jump = jumpPending_ || (autoScroll_ && ImGui::IsWindowAppearing());
        if (!jump && atBottom_ && !atBottom) autoScroll_ = false;
        if (jump || (autoScroll_ && atBottom)) {
            // The clipper advances the cursor past all rows, including those
            // outside the viewport. ImGui clamps this target to the new end
            // when it measures the child again next frame.
            ImGui::SetScrollY(ImGui::GetCursorPosY());
        }
        atBottom_ = jump || atBottom;
        jumpPending_ = false;
    }
    if (total > 0) {
        ImGui::EndChild();
    }
    ImGui::PopStyleColor();
    if (total == 0) {
        if (ImGui::GetContentRegionAvail().y < space(24)) {
            mutedText("No lines to show");
        } else {
            emptyState("No lines to show");
        }
    }
}

ImVec4 ConsolePanel::botColor(uint32_t botId) {
    // A fixed golden-ratio hue step: consecutive ids land far apart on the wheel,
    // so bot #1 and bot #2 are never near-identical shades. Hue is the only thing
    // derived from the id, which is what keeps a bot's colour stable across a
    // rename or a restart.
    const float hue = std::fmod(static_cast<float>(botId) * 0.61803398875f, 1.0f) * 6.0f;
    const int sector = static_cast<int>(hue);
    const float fraction = hue - static_cast<float>(sector);
    // A deliberately narrow lightness band: the log body is already dark, and a
    // fully saturated tag is unreadable on it.
    constexpr float lo = 0.62f;
    constexpr float hi = 0.86f;
    auto lerp = [fraction](float a, float b) { return a + (b - a) * fraction; };
    switch (sector) {
    case 0: return ImVec4(hi, lerp(lo, hi), lo, 1.0f);
    case 1: return ImVec4(lerp(hi, lo), hi, lo, 1.0f);
    case 2: return ImVec4(lo, hi, lerp(lo, hi), 1.0f);
    case 3: return ImVec4(lo, lerp(hi, lo), hi, 1.0f);
    case 4: return ImVec4(lerp(lo, hi), lo, hi, 1.0f);
    default: return ImVec4(hi, lo, lerp(hi, lo), 1.0f);
    }
}

void ConsolePanel::removeRecord(uint64_t seq) {
    std::lock_guard lock(mutex_);
    // Both stores: a paused view shows frozen_, and removing only there would
    // resurrect the line the moment the user resumes.
    std::erase_if(buffer_, [seq](const core::LogRecord& record) { return record.seq == seq; });
    std::erase_if(frozen_, [seq](const core::LogRecord& record) { return record.seq == seq; });
    ++ringVersion_;
}

} // namespace zephyr::ui
