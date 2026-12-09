#pragma once

// Script editor: monospace surface, line number gutter, Lua highlighting and a
// blinking caret.
//
// The text is drawn by hand rather than through InputTextMultiline because the
// per-line render callback that used to allow colouring each line is gone, and
// the gutter plus current-line band have to share the same layout anyway.

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "UI/LuaHighlight.hpp"

struct ImVec2;

namespace zephyr::ui {

class ScriptEditor {
public:
    struct Callbacks {
        std::function<void()> onRun;
        std::function<void()> onStop;
        std::function<void()> onSave;
        std::function<void()> onReload;
        std::function<void()> onDuplicate;
        std::function<void()> onDelete;
    };

    /// Loads the buffer shown by the editor.
    void setSource(std::string source);
    [[nodiscard]] const std::string& source() const noexcept { return source_; }
    [[nodiscard]] bool dirty() const noexcept { return dirty_; }
    void markSaved();

    /// A single problem to mark in the gutter and the text, VSCode style. `line`
    /// is zero based; a negative line means "no position known", in which case
    /// only the status line carries the message.
    struct Diagnostic {
        int line = -1;
        std::string message;
    };

    /// Replaces the diagnostics drawn over the buffer. Pass the errors parsed
    /// from the last load/run; an empty vector clears the marks. The editor does
    /// not parse anything itself, so it cannot disagree with the runtime about
    /// where an error is.
    void setDiagnostics(std::vector<Diagnostic> diagnostics);
    void clearDiagnostics();
    [[nodiscard]] const std::vector<Diagnostic>& diagnostics() const noexcept {
        return diagnostics_;
    }

    /// Editor body. The toolbar moved up into the page chrome, so this only owns
    /// the text surface. Returns true while the editor has keyboard focus.
    bool draw(const std::string& title, const Callbacks& callbacks, bool running);

    [[nodiscard]] int cursorLine() const noexcept { return cursorLine_; }
    [[nodiscard]] std::string statusText() const;

    /// True for the one frame after Ctrl+S was pressed inside the editor. The
    /// panel owns the save (it has the ScriptManager), so the editor reports the
    /// intent rather than doing it itself.
    [[nodiscard]] bool consumeSaveRequest() noexcept {
        const bool requested = saveRequested_;
        saveRequested_ = false;
        return requested;
    }

    void requestFocus() { focusRequested_ = true; refollow_ = true; }

private:
    void rebuildLines();
    int lineOf(int offset) const;
    int lineStart(int line) const;
    int lineEnd(int line) const;
    int columnToOffset(int line, float x, float textX, float advance) const;
    void insert(std::string_view text);
    void erase(int start, int count);
    void moveCaret(int offset, bool extendSelection);
    void handleKeyboard();
    void handleMouse(const ImVec2& size, float textX, float advance, float height, int firstLine);
    void drawSurface(const ImVec2& size, float textX, float advance, float height, float fontSize,
                     float gutterWidth, int firstLine, int lastLine);

    /// Recomputes the bracket pair and the word occurrences the surface marks.
    ///
    /// Kept out of the draw call because it needs a whole-buffer lex: the editor
    /// draws line by line, but "is the bracket at N real code?" and "is this
    /// occurrence the same identifier?" are whole-file questions. The cache is
    /// keyed on the buffer revision and the caret, so a frame that only scrolls
    /// costs nothing.
    void refreshMarks();

    /// Undo/redo. `coalesce` merges a change into the previous history entry when
    /// it is part of the same typing run (so Ctrl+Z undoes a burst of keystrokes,
    /// not one character), and is broken by a caret jump, a newline or a
    /// structural edit.
    struct Snapshot {
        std::string text;
        int cursor = 0;
    };
    void pushUndo(bool coalesce);
    void undo();
    void redo();

    /// The largest first-line index that still shows content, i.e. how far the
    /// view can scroll before it starts on blank space below the file.
    [[nodiscard]] float maxScrollLines(float viewHeight, float lineHeight) const;

    /// Returns the leading whitespace of `line`, for auto-indent.
    [[nodiscard]] std::string indentOfLine(int line) const;
    /// True for the Lua keyword at the end of `text` that opens a block needing
    /// an `end` (or `until`). `buddy` is the closer to auto-insert.
    static bool blockOpener(std::string_view text, bool& doBlock);
    /// Inserts `end`/`then`-aware newline at the caret and auto-closes the block.
    void insertNewlineWithAutoClose();
    /// When the just-typed char is a pair opener, inserts its closer. When it is
    /// the same as the char already to the right, it is skipped instead.
    /// Returns true when the character was consumed (skip or pair insert).
    bool handleAutoPair(char32_t codepoint);

    std::string source_;
    std::string savedSource_;
    std::vector<int> lineStarts_;
    std::vector<Diagnostic> diagnostics_;

    /// Undo history. `undo_` is the stack of states before each change; `redo_`
    /// is filled as the user undoes. Bounded so a long session cannot grow it
    /// without limit.
    std::vector<Snapshot> undo_;
    std::vector<Snapshot> redo_;
    /// Set after an undo/redo or a structural edit, so the next typed character
    /// starts a fresh history entry instead of merging into the wrong one.
    bool breakUndoCoalesce_ = false;

    int cursor_ = 0;
    int anchor_ = 0;
    int cursorLine_ = 0;
    /// Bumped by every edit, so the mark cache knows when a re-lex is needed.
    int revision_ = 0;
    /// The revision and caret the cached marks were computed from. `-1` means
    /// "nothing computed yet".
    int marksRevision_ = -1;
    int marksCursor_ = -1;
    int marksAnchor_ = -1;
    /// One class per byte of `source_`, rebuilt with the marks. `classifyLua`
    /// returns exactly this, and the editor needs it to tell a bracket in code
    /// from one inside a string.
    std::vector<LuaToken> tokens_;
    /// Byte offsets of the matched bracket pair, or -1. The pair is only drawn
    /// when both ends were found, so an unmatched bracket shows no mark rather
    /// than half of one.
    int matchOpen_ = -1;
    int matchClose_ = -1;
    /// The word the occurrences belong to, and every offset it appears at.
    /// Empty when there is nothing worth marking (a one letter name, a keyword,
    /// a word inside a comment).
    int wordStart_ = -1;
    int wordLength_ = 0;
    std::vector<int> occurrences_;
    float scrollLines_ = 0.0f;
    float scrollbarDragOffset_ = -1.0f;
    /// Horizontal scroll of the text area, in pixels. A long line used to run off
    /// the right edge with no way to reach its tail. Shift + wheel (or a
    /// horizontal wheel) moves it; it is also nudged to keep the caret in view.
    float scrollX_ = 0.0f;
    /// The caret offset the view was last scrolled to follow, plus a one-shot for
    /// the cases where the caret did not move but the view must still snap to it
    /// (a freshly loaded buffer, a new focus, a font zoom). Following the caret on
    /// every frame instead is what made the file unscrollable: the wheel moved the
    /// view and the next frame's caret clamp moved it straight back.
    int caretFollow_ = -1;
    bool refollow_ = true;
    /// How many lines fitted on the last follow. A resize changes that without
    /// moving the caret, and the caret it left off-screen has to come back.
    float lastVisibleLines_ = -1.0f;
    /// Editor font zoom, changed by Ctrl + wheel. Multiplies the base mono size;
    /// the column advance is read from the font at the scaled size, so the grid
    /// stays aligned.
    float zoom_ = 1.0f;
    int tabWidth_ = 2;
    double blinkAccumulator_ = 0.0;
    bool caretVisible_ = true;

    bool dirty_ = false;
    bool linesDirty_ = true;
    bool focusRequested_ = false;
    bool focused_ = false;
    bool saveRequested_ = false;
};

} // namespace zephyr::ui
