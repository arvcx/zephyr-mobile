#pragma once

// Script panel: the Executor page.
//
// Layout: a toolbar row naming the open script and its state, the file-level
// verbs and the bot binding; a split of the file list (search, list, New
// script) and the editor; and a bottom action bar with the lifecycle verbs and
// the hot-reload switch.

#include "UI/Components/ScriptEditor.hpp"
#include "UI/PanelContext.hpp"

namespace zephyr::ui {

class ScriptPanel {
public:
    void draw(PanelContext& context);
    /// Draws the panel as a standalone floating window. Returns true when the
    /// user asks to bring it back to the Executor page.
    bool drawFloating(PanelContext& context);
    [[nodiscard]] bool floating() const noexcept { return floating_; }
    void openFloating() noexcept { floating_ = focusFloating_ = true; }
    void focusFloating() noexcept { focusFloating_ = true; }
    void closeFloating() noexcept { floating_ = focusFloating_ = false; }

private:
    void drawContents(PanelContext& context);
    void drawActions(PanelContext& context);
    void drawList(PanelContext& context);
    void drawEditor(PanelContext& context);
    /// The bot binding combo. Drawn in the toolbar row, always visible: it used
    /// to sit under the editor, which the editor's own height pushed off the
    /// page.
    void drawBotBinding(PanelContext& context, float comboWidth = 150.0f);
    void createScript(PanelContext& context);
    void importScript(PanelContext& context);
    void exportScript(PanelContext& context);

    [[nodiscard]] bool isRunning(PanelContext& context) const;

    ScriptEditor editor_;
    /// The script whose source is in the editor buffer. Compared against the
    /// selection to decide whether a reload would discard typing.
    std::string loadedScript_;
    /// The script the user is trying to switch to while the buffer is dirty, and
    /// whether that question is still on screen (PRD E-10). Kept as state because
    /// draw() cannot return a choice.
    std::string pendingSwitch_;
    bool confirmSwitch_ = false;
    std::string newScriptName_;
    /// The list's own search box. Session state: a filter that survives a
    /// restart would hide a script the user forgot they filtered out.
    std::string scriptFilter_;
    std::string status_;

    /// Pending confirmation for the destructive action bar button.
    bool confirmDelete_ = false;

    /// Whether the script list column is shown. Toggled from the toolbar so the
    /// editor can take the whole width when the user is actually writing code
    /// rather than switching files; the list otherwise costs a fixed 270px that
    /// made the editor feel cramped.
    bool showList_ = true;

    /// Whether the panel is drawn as its own floating window so the user can
    /// keep the Executor open while navigating elsewhere, the way the Console
    /// already does. focusFloating_ requests a focus the next frame.
    bool floating_ = false;
    bool focusFloating_ = false;
};

} // namespace zephyr::ui
