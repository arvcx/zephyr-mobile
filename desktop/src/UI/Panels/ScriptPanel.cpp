#include "UI/Panels/ScriptPanel.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UIWidgets.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include "Core/Application.hpp"
#include "Scripting/LuaScript.hpp"
#include "Scripting/LuaManager.hpp"
#include "UI/Components/DataTable.hpp"
#include "UI/Components/ScriptEditor.hpp"
#include "UI/Panels/BotStatusText.hpp"
#include "UI/UIIcons.hpp"
#include "UI/UINotify.hpp"
#include "UI/UITheme.hpp"

namespace zephyr::ui {

namespace {

/// Turns a Lua error string into editor diagnostics.
///
/// Lua reports a position as `<chunkname>:<line>: <message>`, where the chunk is
/// `=name` for a named chunk (chunks named with a leading `=` show the name
/// verbatim). The parse is deliberately loose: a message with no recognisable
/// position becomes a single position-less diagnostic so the text still reaches
/// the error notification, and a message with several positions marks each line it
/// names. It does not try to be a compiler; the runtime already said where the
/// problem is, this only reads that back.
std::vector<ScriptEditor::Diagnostic> parseLuaDiagnostics(const std::string& error) {
    std::vector<ScriptEditor::Diagnostic> out;
    if (error.empty()) {
        return out;
    }

    size_t pos = 0;
    while (pos < error.size()) {
        // Find the next `:<digits>:` run, which is the line marker in every Lua
        // position string.
        const size_t colon = error.find(':', pos);
        if (colon == std::string::npos) {
            break;
        }
        size_t digits = colon + 1;
        while (digits < error.size() && error[digits] >= '0' && error[digits] <= '9') {
            ++digits;
        }
        if (digits == colon + 1 || digits >= error.size() || error[digits] != ':') {
            pos = colon + 1;
            continue;
        }
        const int line = std::atoi(error.substr(colon + 1, digits - colon - 1).c_str());
        // The rest of the string from after the marker is the message for this
        // position, up to the next `:` line marker or the end.
        size_t nextColon = error.find(':', digits + 1);
        // Skip forward past a token that is itself a position, so the message
        // does not get cut at a colon inside ordinary text.
        while (nextColon != std::string::npos) {
            size_t look = nextColon + 1;
            while (look < error.size() && error[look] >= '0' && error[look] <= '9') {
                ++look;
            }
            if (look > nextColon + 1 && look < error.size() && error[look] == ':') {
                break;
            }
            nextColon = error.find(':', nextColon + 1);
        }
        const std::string message =
            error.substr(digits + 1, (nextColon == std::string::npos ? error.size() : nextColon) -
                                         (digits + 1));
        ScriptEditor::Diagnostic diagnostic;
        // Lua lines are 1 based; the editor is 0 based. Negative guards a
        // nonsense position rather than marking line 0 by accident.
        diagnostic.line = line > 0 ? line - 1 : -1;
        diagnostic.message = message.empty() ? error : message;
        out.push_back(std::move(diagnostic));
        if (nextColon == std::string::npos) {
            break;
        }
        pos = nextColon;
    }

    if (out.empty()) {
        // No position anywhere: show the whole message as one diagnostic, which
        // the status line beneath the editor renders.
        out.push_back(ScriptEditor::Diagnostic{-1, error});
    }
    return out;
}

/// Keeps the selection valid. The file list is the only picker now (there used
/// to be a combo here that could disagree with it), so an empty selection would
/// leave the page with nothing to edit when the list is hidden.
void ensureSelectedScript(PanelContext& context, core::AppContext& app) {
    if (!context.selectedScript.empty()) {
        return;
    }
    const std::vector<scripting::ScriptInfo> infos = app.scripts->infos();
    if (!infos.empty()) {
        context.selectedScript = infos.front().name;
    }
}

const char* scriptStateLabel(scripting::ScriptState state) {
    switch (state) {
    case scripting::ScriptState::Running:
        return "running";
    case scripting::ScriptState::Error:
        return "error";
    case scripting::ScriptState::Stopped:
        return "stopped";
    default:
        return "loaded";
    }
}

StatusKind scriptStateKind(scripting::ScriptState state) {
    switch (state) {
    case scripting::ScriptState::Running:
        return StatusKind::Running;
    case scripting::ScriptState::Error:
        return StatusKind::Error;
    case scripting::ScriptState::Stopped:
        return StatusKind::Idle;
    default:
        // "loaded" used to come back as StatusKind::Neutral, which colorFor()
        // renders in the plain `text` colour -- the same brightness as every
        // label on the row. On a list where every script sits in this state
        // most of the time, the badge stopped reading as a status at all: it
        // was just a bright white pill repeated eight times, as loud as the
        // file name next to it. "loaded" is a passive state (ready, not doing
        // anything) exactly like "stopped", so it now shares Idle's muted
        // colour -- quiet by default, so the cyan "running" badge is the thing
        // that actually draws the eye when a script is doing something.
        return StatusKind::Idle;
    }
}

} // namespace

void ScriptPanel::importScript(PanelContext& context) {
    std::string path;
    if (!pickLuaFile("Import Lua script", path)) {
        return;
    }

    namespace fs = std::filesystem;
    auto& scripts = *context.app->scripts;
    try {
        const fs::path source(std::u8string(path.begin(), path.end()));
        const std::string name = source.filename().string();
        if (source.extension() != ".lua") {
            notify("Choose a .lua file to import", StatusKind::Error);
            return;
        }
        const auto valid = scripting::LuaManager::validateScriptName(name);
        if (!valid.isOk()) {
            notify(valid.error().toString(), StatusKind::Error);
            return;
        }

        std::error_code error;
        constexpr std::uintmax_t kMaxScriptBytes = 8 * 1024 * 1024;
        const auto size = fs::file_size(source, error);
        if (error || size > kMaxScriptBytes) {
            notify(error ? "Could not read the Lua file" : "The Lua file exceeds 8 MB",
                   StatusKind::Error);
            return;
        }

        const fs::path destination = fs::path(scripts.scriptsDirectory()) / source.filename();
        if (scripts.find(name) != nullptr ||
            !fs::copy_file(source, destination, fs::copy_options::none, error)) {
            notify(!error || error == std::errc::file_exists
                       ? "A script named " + name + " already exists"
                       : "Import failed: " + error.message(),
                   StatusKind::Error);
            return;
        }
        const auto loaded = scripts.loadScript(name);
        if (loaded.hasError()) {
            fs::remove(destination, error);
            notify(error ? "Import failed and the copied file could not be removed"
                         : loaded.error().toString(),
                   StatusKind::Error);
            return;
        }
        if (!editor_.dirty()) {
            context.selectedScript = name;
        }
        notify("Imported " + name, StatusKind::Success);
    } catch (const fs::filesystem_error& error) {
        notify("Import failed: " + error.code().message(), StatusKind::Error);
    }
}

void ScriptPanel::exportScript(PanelContext& context) {
    namespace fs = std::filesystem;
    auto& scripts = *context.app->scripts;
    const auto* script = scripts.find(context.selectedScript);
    if (script == nullptr) {
        return;
    }

    try {
        const fs::path directory(scripts.scriptsDirectory());
        const fs::path source = script->info().path.empty()
                                    ? directory / script->info().name
                                    : fs::path(script->info().path);
        std::string path;
        if (!pickLuaFile("Export saved Lua script", path, source.filename().string())) {
            return;
        }
        const fs::path destination(std::u8string(path.begin(), path.end()));
        std::error_code error;
        if (destination.extension() != ".lua") {
            notify("Use the .lua extension for the export", StatusKind::Error);
            return;
        }
        if (fs::equivalent(destination.parent_path(), directory, error)) {
            notify("Choose a destination outside Zephyr's scripts folder", StatusKind::Error);
            return;
        }
        if (!fs::copy_file(source, destination, fs::copy_options::overwrite_existing, error)) {
            notify("Export failed: " + error.message(), StatusKind::Error);
            return;
        }
        notify("Exported " + script->info().name, StatusKind::Success);
    } catch (const fs::filesystem_error& error) {
        notify("Export failed: " + error.code().message(), StatusKind::Error);
    }
}

bool ScriptPanel::isRunning(PanelContext& context) const {
    if (context.app == nullptr || context.app->scripts == nullptr) {
        return false;
    }
    scripting::LuaScript* script = context.app->scripts->find(context.selectedScript);
    return script != nullptr && script->info().state == scripting::ScriptState::Running;
}

void ScriptPanel::draw(PanelContext& context) {
    // Reserve the action bar so the editor never runs under it. While the panel
    // floats, the page keeps only the return affordance, so the bar is not
    // reserved there.
    const float barHeight = floating_ ? 0.0f
                                      : actionBarHeight() + ImGui::GetStyle().ItemSpacing.y;
    const bool pageVisible = beginPanelPage("executor", ImVec2(0.0f, -barHeight));

    if (pageVisible && floating_) {
        // The page stays the anchor for the navigation; the panel itself is in
        // its own window. These two buttons are how it is brought back.
        if (actionButton(icon::WindowRestore, "Focus floating executor")) focusFloating();
        ImGui::SameLine();
        if (actionButton("", "Return here")) closeFloating();
    } else if (pageVisible) {
        drawContents(context);
    }
    endPanelPage();

    // The action bar is the page's toolbar row. While floating, its copy is
    // drawn inside the floating window instead, so it is not drawn twice.
    if (!floating_) {
        drawActions(context);
    }
    if (!status_.empty()) {
        std::string lowered = status_;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const bool failed = lowered.find("error") != std::string::npos ||
                            lowered.find("fail") != std::string::npos ||
                            lowered.find("cannot") != std::string::npos ||
                            lowered.find("could not") != std::string::npos ||
                            lowered.find("invalid") != std::string::npos ||
                            lowered.find("denied") != std::string::npos;
        notify(std::exchange(status_, {}), failed ? StatusKind::Error : StatusKind::Neutral);
    }
}

void ScriptPanel::drawContents(PanelContext& context) {
    core::AppContext& app = *context.app;
    if (app.scripts == nullptr) {
        emptyState("scripting is not available");
        return;
    }
    ensureSelectedScript(context, app);
    if (!showList_) {
        drawEditor(context);
        return;
    }
    const bool splitVisible = ImGui::BeginTable(
        "##scriptsplit", 2, ImGuiTableFlags_SizingStretchProp,
        ImVec2(0.0f, ImGui::GetContentRegionAvail().y));
    if (splitVisible) {
        const float listWidth = std::clamp(ImGui::GetContentRegionAvail().x * 0.27f,
                                           space(51), space(66));
        ImGui::TableSetupColumn("##list", ImGuiTableColumnFlags_WidthFixed, listWidth);
        ImGui::TableSetupColumn("##editor", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableNextColumn();
        drawList(context);
        ImGui::TableNextColumn();
        drawEditor(context);
        // Only when BeginTable() returned true; see DataTable::begin().
        ImGui::EndTable();
    }
}

bool ScriptPanel::drawFloating(PanelContext& context) {
    if (!floating_) {
        return false;
    }
    const auto* main = ImGui::GetMainViewport();
    const ImVec2 center(main->WorkPos.x + main->WorkSize.x * 0.5f,
                        main->WorkPos.y + main->WorkSize.y * 0.5f);
    ImGui::SetNextWindowPos(center, ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(920.0f, 560.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(520.0f, 320.0f), ImVec2(FLT_MAX, FLT_MAX));
    ImGuiWindowClass windowClass;
    windowClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
    ImGui::SetNextWindowClass(&windowClass);
    if (focusFloating_) {
        ImGui::SetNextWindowFocus();
        focusFloating_ = false;
    }

    bool returnToPage = false;
    // The action bar sits at the bottom of the window, so the body is drawn into
    // a child that reserves its height, exactly as the page does.
    const float barHeight = actionBarHeight() + ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::Begin("Zephyr Executor###floating_executor", &floating_, ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse) && floating_) {
        returnToPage = ImGui::Button("Return to Tools");
        if (!returnToPage) {
            ImGui::Separator();
            ImGui::BeginChild("##floating_executor_body", ImVec2(0.0f, -barHeight));
            drawContents(context);
            ImGui::EndChild();
            drawActions(context);
        }
    }
    ImGui::End();
    if (returnToPage) closeFloating();
    return returnToPage;
}

void ScriptPanel::createScript(PanelContext& context) {
    core::AppContext& app = *context.app;
    if (app.scripts == nullptr || newScriptName_.empty()) {
        status_ = newScriptName_.empty() ? "Type a script name first" : "Scripting unavailable";
        return;
    }
    const core::Result<scripting::LuaScriptPtr> created =
        app.scripts->registerScript(newScriptName_, "-- " + newScriptName_ + "\n");
    if (created.hasError()) {
        status_ = created.error().toString();
    } else {
        // Write the file to disk now. Registration only puts the script in the
        // in-memory map; without this the new script exists until the app closes
        // and never appears in scripts/ on disk, which is what a user means by
        // "create a script".
        const core::Status saved = app.scripts->saveScript(newScriptName_, created.value()->info().source);
        context.selectedScript = newScriptName_;
        loadedScript_.clear();
        status_ = saved.isOk() ? "Created " + newScriptName_
                               : "Created in memory, but saving failed: " + saved.error().toString();
    }
    newScriptName_.clear();
}

void ScriptPanel::drawActions(PanelContext& context) {
    core::AppContext& app = *context.app;
    if (app.scripts == nullptr) {
        return;
    }
    scripting::LuaScript* script = app.scripts->find(context.selectedScript);
    const bool running = isRunning(context);
    const std::string name = context.selectedScript;

    bool run = false;
    bool save = false;
    bool remove = false;
    bool viewError = false;
    bool showConsole = false;
    bool importFile = false;
    bool exportFile = false;

    if (beginActionBar("executor_actions")) {
        const bool includeConsole = ImGui::GetContentRegionAvail().x >= space(138);

        const char* runTooltip = running ? "Stop the running script" : "Run the editor buffer";

        run = actionButton(running ? icon::Stop : icon::Run, running ? "Stop" : "Run",
                           script != nullptr && (running || loadedScript_ == name), runTooltip, 0, space(24),
                           running ? ButtonVariant::Secondary : ButtonVariant::Primary);
        ImGui::SameLine();
        save = actionButton(icon::Save, editor_.dirty() ? "Save *" : "Save",
                            script != nullptr && loadedScript_ == name,
                            "Write the buffer back to disk", 0, space(22),
                            ButtonVariant::Secondary);
        ImGui::SameLine(0.0f, space(4));
        remove = actionButton(icon::Delete, confirmDelete_ ? "Sure?" : "Delete",
                              script != nullptr,
                              confirmDelete_ ? "Click again to confirm removing this script"
                                             : "Remove the script",
                              0, space(23), confirmDelete_ ? ButtonVariant::Destructive
                                                          : ButtonVariant::Quiet);
        ImGui::SameLine();
        viewError = actionButton(icon::ViewError, "Error", script != nullptr,
                                 "Last error reported by the script", 0, 0.0f,
                                 ButtonVariant::Quiet);
        if (includeConsole) {
            ImGui::SameLine();
            showConsole = actionButton(icon::Console, "Console", true,
                                       "Open the Console page", 0, 0.0f,
                                       ButtonVariant::Quiet);
        }

        ImGui::SameLine();
        if (actionButton(icon::Settings, "Options", true, nullptr, 0, 0.0f,
                         ButtonVariant::Quiet)) {
            ImGui::OpenPopup("##executor_options");
        }
        if (ImGui::BeginPopup("##executor_options", ImGuiWindowFlags_NoMove)) {
            if (script != nullptr) {
                textEllipsized(name, space(56));
                drawBotBinding(context, space(38));
                ImGui::Separator();
            }
            importFile = ImGui::MenuItem("Import .lua...");
            exportFile = ImGui::MenuItem("Export saved .lua...", nullptr, false, script != nullptr);
            if (!includeConsole) showConsole = ImGui::MenuItem("Console");
            ImGui::Separator();
            if (ImGui::MenuItem("Show files", nullptr, showList_)) showList_ = !showList_;
            if (ImGui::MenuItem("Scan scripts")) {
                const auto scanned = app.scripts->scanScriptsDirectory();
                if (!scanned.isOk()) status_ = scanned.error().toString();
            }
            if (ImGui::MenuItem("Hot reload", nullptr, app.scripts->hotReload())) {
                app.scripts->setHotReload(!app.scripts->hotReload());
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (floating_) {
            if (actionButton(icon::WindowRestore, "Restore", true,
                             "Return the Executor to its page", 0, 0.0f, ButtonVariant::Quiet)) {
                closeFloating();
            }
        } else if (actionButton(icon::WindowRestore, "Float Executor", true,
                                "Open the Executor in a floating window", 0, 0.0f,
                                ButtonVariant::Quiet)) {
            openFloating();
        }
    }
    endActionBarRow();

    if (importFile) {
        importScript(context);
    }
    if (exportFile) {
        exportScript(context);
    }
    if (run) {
        const core::Status result = running ? app.scripts->stop(name)
                                            : app.scripts->run(name, 0, editor_.source());
        status_ = result.isOk() ? (running ? "Stopped " + name : "Ran " + name)
                                : name + ": " + result.error().toString();
    }
    if (save) {
        const core::Status result = app.scripts->saveScript(name, editor_.source());
        if (result.isOk()) {
            editor_.markSaved();
            status_ = "Saved " + name;
        } else {
            status_ = result.error().toString();
        }
    }
    if (remove) {
        if (confirmDelete_) {
            const core::Status result = app.scripts->removeScript(name);
            status_ = result.isOk() ? "Deleted " + name : result.error().toString();
            confirmDelete_ = false;
            if (result.isOk()) {
                context.selectedScript.clear();
                loadedScript_.clear();
            }
        } else {
            confirmDelete_ = true;
            status_ = "Press Delete again to confirm removing " + name;
        }
    }
    if (viewError) {
        const std::string error = script != nullptr ? script->info().lastError : std::string();
        status_ = error.empty() ? "No error reported by " + name : error;
    }
    if (showConsole) {
        // Console is a page of its own now, so this asks for the nav to move
        // rather than flipping a local sub-tab.
        context.requestPage = static_cast<int>(Page::Console);
    }
}

void ScriptPanel::drawList(PanelContext& context) {
    core::AppContext& app = *context.app;
    const ImGuiStyle& style = ImGui::GetStyle();

    searchInput("script_filter", scriptFilter_, "Filter scripts");
    // The create row lives at the bottom of the list: a new file belongs with
    // the files, not between Run and Delete in the page's action bar.
    const float createHeight = ImGui::GetFrameHeight() + style.ItemSpacing.y;

    // E-2: Name and State are both fixed columns, and both are sortable.
    // Through the shared table so the fixed-column rules, the ellipsising and
    // the guarded EndTable are the same as every other list (G-4, G-6).
    DataTable table("##scriptlist",
                    {{"Name", 0.0f, true, true, false, false},
                     {"State", 92.0f, false, true, false, false}},
                    ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                        ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit);

    // Sorted before begin(), so the click that changed the order last frame
    // takes effect on this frame's rows.
    std::vector<scripting::ScriptInfo> rows = app.scripts->infos();
    if (!scriptFilter_.empty()) {
        rows.erase(std::remove_if(rows.begin(), rows.end(),
                                  [&](const scripting::ScriptInfo& info) {
                                      return info.name.find(scriptFilter_) == std::string::npos;
                                  }),
                   rows.end());
    }
    if (table.sortedColumn() >= 0) {
        const bool byState = table.sortedColumn() == 1;
        const bool ascending = table.ascending();
        std::stable_sort(rows.begin(), rows.end(),
                         [&](const scripting::ScriptInfo& a, const scripting::ScriptInfo& b) {
                             if (!byState) {
                                 const int c = _stricmp(a.name.c_str(), b.name.c_str());
                                 return ascending ? c < 0 : c > 0;
                             }
                             // State sorts by lifecycle, not alphabetically:
                             // a user sorting by state wants the broken ones
                             // together, and "Error" first ascending is that.
                             return ascending
                                        ? static_cast<int>(a.state) < static_cast<int>(b.state)
                                        : static_cast<int>(a.state) > static_cast<int>(b.state);
                         });
    }

    if (table.begin(ImVec2(0.0f, std::max(80.0f, ImGui::GetContentRegionAvail().y -
                                                      createHeight)))) {
        for (const scripting::ScriptInfo& info : rows) {
            ImGui::PushID(info.name.c_str());
            if (table.nextRow()) {
                const float nameWidth = table.nextColumn(0);
                // E-8's counterpart for the list: a long script name is
                // ellipsised with the full name on hover rather than clipped.
                const std::string shown = ellipsize(info.name, nameWidth);
                if (ImGui::Selectable(shown.c_str(), info.name == context.selectedScript,
                                      ImGuiSelectableFlags_None, ImVec2(nameWidth, 0.0f))) {
                    context.selectedScript = info.name;
                    confirmDelete_ = false;
                }
                if (shown != info.name && ImGui::IsItemHovered()) {
                    setTooltip(info.name);
                }
                static_cast<void>(table.nextColumn(1));
                badge(scriptStateLabel(info.state), scriptStateKind(info.state));
            }
            ImGui::PopID();
        }
    }
    table.end();

    // Create, at the foot of the list. E-5: the button is refused while the
    // typed name cannot be a file name, and the tooltip says which rule it
    // broke (PRD G-9: a disabled control explains itself).
    const core::Status nameCheck = newScriptName_.empty()
                                       ? core::Status::ok()
                                       : scripting::LuaManager::validateScriptName(newScriptName_);
    const bool canCreate = !newScriptName_.empty() && nameCheck.isOk();
    constexpr float kCreateWidth = 86.0f;
    const float fieldWidth =
        std::max(80.0f, ImGui::GetContentRegionAvail().x - kCreateWidth - style.ItemSpacing.x);
    textField("new_script_name", newScriptName_, "New script name", 0, fieldWidth);
    ImGui::SameLine();
    ImGui::BeginDisabled(!canCreate);
    if (ImGui::Button("Create", ImVec2(kCreateWidth, 0.0f))) {
        createScript(context);
    }
    ImGui::EndDisabled();
    if (!canCreate && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled |
                                          ImGuiHoveredFlags_DelayShort)) {
        const std::string_view createHint = newScriptName_.empty()
            ? "Enter a script name."
            : nameCheck.error().message();
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(createHint.data(), createHint.data() + createHint.size());
        ImGui::EndTooltip();
    }
}

void ScriptPanel::drawEditor(PanelContext& context) {
    core::AppContext& app = *context.app;
    scripting::LuaScript* script = app.scripts->find(context.selectedScript);
    if (script == nullptr) {
        if (ImGui::BeginChild("##empty_editor", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders)) {
            emptyState("No script open", {}, icon::Executor);
        }
        ImGui::EndChild();
        return;
    }

    const scripting::ScriptInfo info = script->info();
    // Mark the error line(s) in the buffer (PRD2 §7.3: errors shown like an
    // IDE). Recomputed every frame from the runtime's own message, so the marks
    // can never disagree with what Run reported.
    editor_.setDiagnostics(parseLuaDiagnostics(info.lastError));
    // Load the file into the buffer only when the selected script actually
    // CHANGES. This used to run every frame (the guard compared the pending
    // name, which is empty while nothing is pending), so setSource reloaded the
    // file over the buffer on every keystroke: the cursor jumped to 0 and the
    // typed character was discarded the moment it was entered.
    if (pendingSwitch_ != info.name) {
        if (editor_.dirty() && !loadedScript_.empty() && loadedScript_ != info.name) {
            pendingSwitch_ = info.name;
            confirmSwitch_ = true;
        } else if (loadedScript_ != info.name) {
            loadedScript_ = info.name;
            editor_.setSource(info.source);
        }
    }
    if (confirmSwitch_) {
        // The decision comes FIRST. It used to be drawn under a full-height
        // editor, so the Discard/Save buttons were below the page and the only
        // visible thing was a disabled buffer. The editor stays below (disabled)
        // as context, but the choice is reachable without scrolling anything.
        coloredText("Unsaved changes in " + loadedScript_, StatusKind::Warning);
        ImGui::SameLine();
        if (ImGui::SmallButton("Discard")) {
            loadedScript_ = info.name;
            editor_.setSource(info.source);
            pendingSwitch_.clear();
            confirmSwitch_ = false;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Save and open")) {
            const core::Status saved = app.scripts->saveScript(loadedScript_, editor_.source());
            if (saved.isOk()) {
                editor_.markSaved();
                loadedScript_ = info.name;
                editor_.setSource(info.source);
                status_ = "Saved " + loadedScript_;
            } else {
                status_ = saved.error().toString();
            }
            pendingSwitch_.clear();
            confirmSwitch_ = false;
        }
        ImGui::Separator();
        ImGui::BeginDisabled();
        editor_.draw(info.name, ScriptEditor::Callbacks{}, isRunning(context));
        ImGui::EndDisabled();
        return;
    }

    if (!info.lastError.empty()) coloredText(info.name + ": " + info.lastError, StatusKind::Error, true);
    editor_.draw(info.name, ScriptEditor::Callbacks{}, isRunning(context));
    // Ctrl+S inside the editor reports the intent; save here, where the
    // ScriptManager is reachable.
    if (editor_.consumeSaveRequest() && !loadedScript_.empty()) {
        const core::Status saved = app.scripts->saveScript(loadedScript_, editor_.source());
        if (saved.isOk()) {
            editor_.markSaved();
            status_ = "Saved " + loadedScript_;
        } else {
            status_ = saved.error().toString();
        }
    }
}

void ScriptPanel::drawBotBinding(PanelContext& context, float comboWidth) {
    core::AppContext& app = *context.app;
    scripting::LuaScript* script = app.scripts->find(context.selectedScript);
    if (script == nullptr) {
        return;
    }

    std::vector<std::string> names;
    std::vector<uint32_t> ids;
    if (app.bots != nullptr) {
        for (const auto& bot : app.bots->snapshots()) {
            std::string label = botDisplayName(bot, context.hideJammerBotNames);
            if (context.hideJammerBotNames && bot.hiddenBySignalJammer) {
                label += " #" + std::to_string(bot.id);
            }
            names.push_back(std::move(label));
            ids.push_back(bot.id);
        }
    }
    std::string boundName = "None";
    for (size_t i = 0; i < ids.size(); ++i) {
        if (ids[i] == script->botId()) {
            boundName = names[i];
            break;
        }
    }

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Bot");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::max(120.0f, comboWidth));
    if (ImGui::BeginCombo("##bindbot", boundName.c_str())) {
        if (ImGui::Selectable("None", script->botId() == 0)) {
            static_cast<void>(app.scripts->bindBot(context.selectedScript, 0));
        }
        for (size_t i = 0; i < names.size(); ++i) {
            ImGui::PushID(static_cast<int>(ids[i]));
            if (ImGui::Selectable(names[i].c_str(), ids[i] == script->botId())) {
                static_cast<void>(app.scripts->bindBot(context.selectedScript, ids[i]));
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) {
        setTooltip("The bot this script drives. None means it is not bound to one.");
    }
}

} // namespace zephyr::ui
