#include "UI/Components/ScriptEditor.hpp"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <sstream>

#include <imgui.h>

#include "UI/LuaHighlight.hpp"
#include "UI/UIFonts.hpp"
#include "UI/UITheme.hpp"
#include "UI/UIWidgets.hpp"

namespace zephyr::ui {

namespace {

constexpr float kGutterPadding = 12.0f;
/// Vertical breathing room above the first line and below the last, so text is
/// never flush against the child border.
constexpr float kTopPadding = 6.0f;
constexpr float kLineSpacing = 5.0f;
/// A little extra gap between the gutter and the code, so line numbers do not
/// touch the first column of text.
constexpr float kGutterGap = 10.0f;
/// Editor font zoom (Ctrl + wheel), VSCode style. Bounded so the text cannot be
/// scaled to nothing or to a single word per screen.
constexpr float kMinZoom = 0.7f;
constexpr float kMaxZoom = 3.0f;
constexpr float kZoomStep = 0.1f;

ImFont* editorFont() {
    ImFont* font = monoFont();
    return font != nullptr ? font : ImGui::GetFont();
}

/// The editor's base monospace size, before the zoom factor.
float monoBaseSize() {
    ImFont* font = monoFont();
    return font != nullptr ? font->LegacySize : ImGui::GetFontSize();
}

/// Advance width of one monospace cell at the given render size. Read from the
/// font itself (not scaled by eye) so columns stay aligned at every zoom.
float advanceFor(ImFont* font, float size) {
    if (font == nullptr) {
        return std::max(1.0f, ImGui::CalcTextSize("M").x);
    }
    return std::max(1.0f, font->CalcTextSizeA(size, FLT_MAX, 0.0f, "M").x);
}

float lineHeightFor(float size) { return size + kLineSpacing; }

std::string spaces(int count) { return std::string(static_cast<size_t>(count), ' '); }

/// The characters an identifier can be made of. Used by the occurrence marks:
/// `abc` in `x.abc` is a field name and `abc` in `abcdef` is not a word boundary.
bool isIdentChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

bool isBracket(char c) { return c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}'; }

bool isOpenBracket(char c) { return c == '(' || c == '[' || c == '{'; }

char closingBracket(char open) { return open == '(' ? ')' : (open == '[' ? ']' : '}'); }

std::string encodeUtf8(ImWchar c) {
    std::string out;
    if (c < 0x80) {
        out.push_back(static_cast<char>(c));
    } else if (c < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (c >> 6)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xE0 | (c >> 12)));
        out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
    return out;
}

} // namespace

void ScriptEditor::setSource(std::string source) {
    if (source_ == source) {
        return;
    }
    source_ = std::move(source);
    savedSource_ = source_;
    dirty_ = false;
    cursor_ = 0;
    anchor_ = 0;
    cursorLine_ = 0;
    scrollLines_ = 0.0f;
    caretFollow_ = -1;
    refollow_ = true;
    linesDirty_ = true;
    ++revision_;
    undo_.clear();
    redo_.clear();
    breakUndoCoalesce_ = true;
}

void ScriptEditor::markSaved() {
    savedSource_ = source_;
    dirty_ = false;
}

void ScriptEditor::setDiagnostics(std::vector<Diagnostic> diagnostics) {
    diagnostics_ = std::move(diagnostics);
}

void ScriptEditor::clearDiagnostics() { diagnostics_.clear(); }

void ScriptEditor::rebuildLines() {
    lineStarts_.clear();
    lineStarts_.push_back(0);
    for (size_t i = 0; i < source_.size(); ++i) {
        if (source_[i] == '\n') {
            lineStarts_.push_back(static_cast<int>(i) + 1);
        }
    }
    linesDirty_ = false;
}

int ScriptEditor::lineOf(int offset) const {
    const auto it = std::upper_bound(lineStarts_.begin(), lineStarts_.end(), offset);
    return static_cast<int>(std::distance(lineStarts_.begin(), it)) - 1;
}

int ScriptEditor::lineStart(int line) const {
    if (line <= 0) {
        return 0;
    }
    if (line >= static_cast<int>(lineStarts_.size())) {
        return static_cast<int>(source_.size());
    }
    return lineStarts_[static_cast<size_t>(line)];
}

int ScriptEditor::lineEnd(int line) const {
    const int start = lineStart(line);
    int end = start;
    while (end < static_cast<int>(source_.size()) && source_[static_cast<size_t>(end)] != '\n') {
        ++end;
    }
    return end;
}

float ScriptEditor::maxScrollLines(float viewHeight, float lineHeight) const {
    const float visible = std::max(1.0f, std::floor(viewHeight / lineHeight));
    return std::max(0.0f, static_cast<float>(lineStarts_.size()) - visible);
}

int ScriptEditor::columnToOffset(int line, float x, float textX, float advance) const {
    const int start = lineStart(line);
    const int end = lineEnd(line);
    const float localX = std::max(0.0f, x - textX);
    // Invert the same measured-width mapping the renderer uses: walk the line's
    // characters, measuring each prefix, and stop at the boundary the point is
    // closest to. Byte-times-a-cell (the old method) disagreed with the drawn
    // text, so a click landed the caret a character off mid-word.
    ImFont* font = monoFont();
    if (font == nullptr || end <= start) {
        const int column = static_cast<int>(std::lround(localX / std::max(1.0f, advance)));
        return start + std::max(0, std::min(end - start, column));
    }
    const float size = monoBaseSize() * zoom_;
    const char* data = source_.data() + start;
    const int length = end - start;
    int best = 0;
    float bestDistance = localX;  // distance from start (prefix length 0)
    for (int i = 1; i <= length; ++i) {
        const float width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, data, data + i).x;
        const float distance = std::fabs(width - localX);
        // A later boundary only wins on a strictly smaller distance, so the caret
        // lands on the closer side of the halfway point (standard text behaviour).
        if (distance <= bestDistance) {
            bestDistance = distance;
            best = i;
        }
        if (width > localX) {
            break;
        }
    }
    return start + best;
}

void ScriptEditor::insert(std::string_view text) {
    if (text.empty()) {
        return;
    }
    const int start = std::min(cursor_, anchor_);
    const int end = std::max(cursor_, anchor_);
    source_.replace(static_cast<size_t>(start), static_cast<size_t>(end - start), text);
    cursor_ = anchor_ = start + static_cast<int>(text.size());
    dirty_ = source_ != savedSource_;
    linesDirty_ = true;
    ++revision_;
}

void ScriptEditor::erase(int start, int count) {
    if (count <= 0 || start < 0 || static_cast<size_t>(start) + static_cast<size_t>(count) > source_.size()) {
        return;
    }
    source_.erase(static_cast<size_t>(start), static_cast<size_t>(count));
    cursor_ = anchor_ = start;
    dirty_ = source_ != savedSource_;
    linesDirty_ = true;
    ++revision_;
}

void ScriptEditor::moveCaret(int offset, bool extendSelection) {
    const int clamped = std::max(0, std::min(static_cast<int>(source_.size()), offset));
    cursor_ = clamped;
    if (!extendSelection) {
        anchor_ = clamped;
    }
    cursorLine_ = lineOf(clamped);
}

void ScriptEditor::pushUndo(bool coalesce) {
    constexpr size_t kMaxHistory = 512;
    // A microsecond since the last edit separates two typing runs that happen to
    // be close in time but are different intentions after a pause is handled by
    // breakUndoCoalesce_; here coalesce is decided by the caller.
    if (coalesce && !undo_.empty() && !breakUndoCoalesce_) {
        // Same run: keep the older snapshot, so one undo covers the burst.
        redo_.clear();
        return;
    }
    undo_.push_back(Snapshot{source_, cursor_});
    if (undo_.size() > kMaxHistory) {
        undo_.erase(undo_.begin());
    }
    redo_.clear();
    breakUndoCoalesce_ = false;
}

void ScriptEditor::undo() {
    if (undo_.empty()) {
        return;
    }
    redo_.push_back(Snapshot{source_, cursor_});
    const Snapshot state = undo_.back();
    undo_.pop_back();
    source_ = state.text;
    cursor_ = anchor_ = std::max(0, std::min(static_cast<int>(source_.size()), state.cursor));
    cursorLine_ = lineOf(cursor_);
    dirty_ = source_ != savedSource_;
    linesDirty_ = true;
    ++revision_;
    breakUndoCoalesce_ = true; // the next keystroke is a new entry
}

void ScriptEditor::redo() {
    if (redo_.empty()) {
        return;
    }
    undo_.push_back(Snapshot{source_, cursor_});
    const Snapshot state = redo_.back();
    redo_.pop_back();
    source_ = state.text;
    cursor_ = anchor_ = std::max(0, std::min(static_cast<int>(source_.size()), state.cursor));
    cursorLine_ = lineOf(cursor_);
    dirty_ = source_ != savedSource_;
    linesDirty_ = true;
    ++revision_;
    breakUndoCoalesce_ = true;
}

std::string ScriptEditor::indentOfLine(int line) const {
    const int start = lineStart(line);
    int i = start;
    while (i < static_cast<int>(source_.size()) &&
           (source_[static_cast<size_t>(i)] == ' ' || source_[static_cast<size_t>(i)] == '\t')) {
        ++i;
    }
    return source_.substr(static_cast<size_t>(start), static_cast<size_t>(i - start));
}

bool ScriptEditor::blockOpener(std::string_view text, bool& isRepeat) {
    isRepeat = false;
    // Trim the trailing comment and whitespace so `for i=1,3 do -- x` counts.
    const size_t comment = text.find("--");
    if (comment != std::string_view::npos) {
        text = text.substr(0, comment);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    auto endsWithWord = [](std::string_view s, std::string_view word) {
        if (s.size() < word.size() || s.substr(s.size() - word.size()) != word) {
            return false;
        }
        return s.size() == word.size() ||
               !(std::isalnum(static_cast<unsigned char>(s[s.size() - word.size() - 1])) ||
                 s[s.size() - word.size() - 1] == '_');
    };
    if (endsWithWord(text, "then") || endsWithWord(text, "do")) {
        return true; // if/elseif/for/while … then|do
    }
    if (endsWithWord(text, "function")) {
        return true;
    }
    if (endsWithWord(text, "repeat")) {
        isRepeat = true;
        return true;
    }
    return false;
}

void ScriptEditor::insertNewlineWithAutoClose() {
    const std::string currentLine =
        source_.substr(static_cast<size_t>(lineStart(cursorLine_)),
                       static_cast<size_t>(lineEnd(cursorLine_) - lineStart(cursorLine_)));
    const std::string indent = indentOfLine(cursorLine_);
    bool isRepeat = false;

    if (blockOpener(currentLine, isRepeat)) {
        // Open a block: indent the new line one level and drop the closer below.
        const std::string inner = indent + spaces(tabWidth_);
        const std::string closer = isRepeat ? "until " : "end";
        insert("\n" + inner + "\n" + indent + closer);
        // Put the caret at the end of the indented (middle) line.
        cursor_ = anchor_ = static_cast<int>(source_.size()) - static_cast<int>(closer.size()) - 1;
        cursorLine_ = lineOf(cursor_);
        breakUndoCoalesce_ = true;
        return;
    }
    // Plain newline that keeps the current indentation.
    insert("\n" + indent);
    breakUndoCoalesce_ = true;
}

bool ScriptEditor::handleAutoPair(char32_t c) {
    // Only when there is no selection: with one, the pair would replace it.
    const bool hasSelection = cursor_ != anchor_;
    auto charAtCaret = [&]() -> char {
        return cursor_ < static_cast<int>(source_.size()) ? source_[static_cast<size_t>(cursor_)] : '\0';
    };
    const char close = charAtCaret();

    // Typing the closer when it is already right there just steps over it.
    const char typed = static_cast<char>(c);
    if (!hasSelection && (typed == ')' || typed == ']' || typed == '}' || typed == '"' ||
                          typed == '\'') &&
        close == typed) {
        moveCaret(cursor_ + 1, false);
        breakUndoCoalesce_ = true;
        return true;
    }
    if (hasSelection) {
        return false;
    }
    const char* opener = nullptr;
    switch (typed) {
    case '(': opener = ")"; break;
    case '[': opener = "]"; break;
    case '{': opener = "}"; break;
    case '"': opener = "\""; break;
    case '\'': opener = "'"; break;
    default: return false;
    }
    // For quotes, do not auto-close in the middle of a word (e.g. don't).
    if ((typed == '"' || typed == '\'') && cursor_ > 0) {
        const char prev = source_[static_cast<size_t>(cursor_ - 1)];
        if (std::isalnum(static_cast<unsigned char>(prev)) || prev == '_') {
            return false;
        }
    }
    std::string pair;
    pair.push_back(typed);
    pair += opener;
    insert(pair);
    // Leave the caret between the two characters.
    cursor_ = anchor_ = cursor_ - 1;
    return true;
}

void ScriptEditor::handleKeyboard() {
    ImGuiIO& io = ImGui::GetIO();
    const bool ctrl = io.KeyCtrl;

    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
        if (io.KeyShift) {
            redo();
        } else {
            undo();
        }
        return;
    }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
        redo();
        return;
    }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) {
        anchor_ = 0;
        cursor_ = static_cast<int>(source_.size());
        cursorLine_ = lineOf(cursor_);
        breakUndoCoalesce_ = true;
        return;
    }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        // Report the intent; the panel performs the save next frame.
        saveRequested_ = true;
        return;
    }
    const bool copyPressed = ctrl && ImGui::IsKeyPressed(ImGuiKey_C, false);
    const bool cutPressed = ctrl && ImGui::IsKeyPressed(ImGuiKey_X, false);
    if (copyPressed || cutPressed) {
        const int start = std::min(cursor_, anchor_);
        const int end = std::max(cursor_, anchor_);
        if (end > start) {
            ImGui::SetClipboardText(source_.substr(static_cast<size_t>(start),
                                               static_cast<size_t>(end - start))
                                    .c_str());
            if (cutPressed) {
                erase(start, end - start);
            }
        }
        return;
    }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) {
        const char* clipboard = ImGui::GetClipboardText();
        if (clipboard != nullptr && *clipboard != '\0') {
            pushUndo(false);
            insert(clipboard);
        }
        return;
    }

    const int column = cursor_ - lineStart(cursorLine_);
    bool navigated = false;
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false)) {
        moveCaret(cursor_ > 0 ? cursor_ - 1 : 0, io.KeyShift);
        navigated = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, false)) {
        moveCaret(cursor_ + 1, io.KeyShift);
        navigated = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false)) {
        moveCaret(lineStart(cursorLine_ - 1) + column, io.KeyShift);
        navigated = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, false)) {
        moveCaret(lineStart(cursorLine_ + 1) + column, io.KeyShift);
        navigated = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Home, false)) {
        moveCaret(lineStart(cursorLine_), io.KeyShift);
        navigated = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_End, false)) {
        moveCaret(lineEnd(cursorLine_), io.KeyShift);
        navigated = true;
    }
    if (navigated) {
        // A caret jump ends the current typing run, so the next keystroke is its
        // own undo entry rather than merging back into the text before the move.
        breakUndoCoalesce_ = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
        ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
        pushUndo(false);
        insertNewlineWithAutoClose();
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Backspace, true)) {
        // `true` enables key repeat, so holding backspace deletes continuously
        // rather than once. Ctrl+Backspace deletes the previous word, the way an
        // editor does.
        pushUndo(true);
        if (cursor_ != anchor_) {
            erase(std::min(cursor_, anchor_), std::abs(cursor_ - anchor_));
        } else if (cursor_ > 0) {
            int count = 1;
            if (io.KeyCtrl) {
                // Consume the run of whitespace, then the run of word characters.
                int i = cursor_;
                while (i > 0 && (source_[static_cast<size_t>(i - 1)] == ' ' ||
                                 source_[static_cast<size_t>(i - 1)] == '\t')) {
                    --i;
                }
                while (i > 0 && source_[static_cast<size_t>(i - 1)] != ' ' &&
                       source_[static_cast<size_t>(i - 1)] != '\t' &&
                       source_[static_cast<size_t>(i - 1)] != '\n') {
                    --i;
                }
                count = cursor_ - i;
            }
            erase(cursor_ - count, count);
        }
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, true)) {
        pushUndo(true);
        if (cursor_ != anchor_) {
            erase(std::min(cursor_, anchor_), std::abs(cursor_ - anchor_));
        } else if (cursor_ < static_cast<int>(source_.size())) {
            erase(cursor_, 1);
        }
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
        // Spaces rather than a tab character, so the caret maths stays exact.
        pushUndo(false);
        insert(spaces(tabWidth_));
        return;
    }

    // Whatever the backend queued this frame. The queue is cleared on the next
    // NewFrame, so nothing accumulates while the editor has focus. While Ctrl is
    // held the shortcuts above own the keys, so the queue is skipped: otherwise a
    // Ctrl+C that did not match would leak the bare 'c' into the buffer.
    if (io.KeyCtrl || io.KeySuper) {
        return;
    }
    for (int i = 0; i < io.InputQueueCharacters.Size; ++i) {
        const ImWchar c = io.InputQueueCharacters[i];
        if (c < 32 || c == 127) {
            continue;
        }
        pushUndo(true);
        if (!handleAutoPair(c)) {
            insert(encodeUtf8(c));
        }
    }
}

void ScriptEditor::handleMouse(const ImVec2& size, float textX, float advance, float height,
                               int firstLine) {
    const ImGuiIO& io = ImGui::GetIO();

    // An invisible button over the surface makes the region a real focusable
    // item, which is how a click hands keyboard focus to the editor.
    ImGui::InvisibleButton("##surface", size);

    // A click on the surface is what grants keyboard focus. Reading it from the
    // item is what makes typing work: IsWindowFocused on the child was the old
    // test, and a mouse click on an InvisibleButton activates the *item* without
    // ever giving the child nav focus, so the window read as unfocused and every
    // keystroke went nowhere. Once the user clicks, the editor keeps focus until
    // they click another widget.
    if (ImGui::IsItemClicked()) {
        focused_ = true;
    }
    if (ImGui::IsItemActive()) {
        focused_ = true;
    }

    // Drag-to-select. The test is on the *active* item, not the hovered one:
    // while the button is held and the pointer moves, the surface can stop
    // reporting itself hovered (fast drags, or the pointer leaving the child), and
    // hovering as the gate is exactly what made a drag select only the first
    // character and then stop. Active stays true for the whole drag, so the
    // selection follows the pointer to the edge and beyond.
    const int maxLine = static_cast<int>(lineStarts_.size()) - 1;
    if (ImGui::IsItemActive() && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
                                  ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f))) {
        const ImVec2 mouse = ImGui::GetMousePos();
        const ImVec2 pos = ImGui::GetItemRectMin();
        const int line =
            std::max(0, std::min(maxLine, firstLine + static_cast<int>((mouse.y - pos.y) / height)));
        // The anchor is captured by the click itself (moveCaret sets it when the
        // selection is not being extended); every drag frame after that extends
        // from it. The drag test uses the default movement threshold, so the
        // initial press anchors the selection and only real movement extends it —
        // with a zero threshold the very first frame already counted as a drag
        // and the anchor was never set, which made a drag select nothing.
        const bool extend =
            ImGui::IsMouseDragging(ImGuiMouseButton_Left) || io.KeyShift;
        moveCaret(columnToOffset(line, mouse.x, textX, advance), extend);
        breakUndoCoalesce_ = true; // a click ends the typing run
        // Auto-scroll when dragging past the top or bottom edge, so a selection
        // can run beyond what is on screen. Bounded at the same place the wheel
        // is: past the last line there is nothing to reveal.
        if (mouse.y < pos.y && scrollLines_ > 0.0f) {
            scrollLines_ -= 1.0f;
        } else if (mouse.y > pos.y + size.y) {
            scrollLines_ = std::min(scrollLines_ + 1.0f, maxScrollLines(size.y, height));
        }
        return;
    }

    if (ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
        // Claim the wheel while the pointer is over the code. The child asks for
        // NoScrollWithMouse, so ImGui forwards a wheel it considers unclaimed to
        // the page behind it, and a scroll inside the editor moved the whole
        // page as well. Owning the wheel key stops that forwarding; the scroll
        // below reads io.MouseWheel directly, so it keeps working.
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        const ImVec2 mouse = ImGui::GetMousePos();
        const ImVec2 pos = ImGui::GetItemRectMin();
        if (io.MouseWheel != 0.0f) {
            if (io.KeyCtrl) {
                // Ctrl + wheel zooms the editor font, the way every code editor
                // does it. The caret line is kept roughly in place by adjusting
                // the scroll proportionally.
                const float before = zoom_;
                zoom_ = std::clamp(zoom_ + io.MouseWheel * kZoomStep, kMinZoom, kMaxZoom);
                if (zoom_ != before) {
                    scrollLines_ = std::floor(scrollLines_ * (zoom_ / before));
                    // The visible line count changed under the caret, but the
                    // caret did not move, so the follow has to be asked for.
                    refollow_ = true;
                }
            } else if (!io.KeyShift) {
                // Shift + wheel is the horizontal scroll, handled in draw(); it
                // must not also move the view vertically. The bound is the last
                // line that can sit at the top of the view: scrolling past it
                // only reveals blank space below the file, which reads as a
                // scroll that never reaches the bottom.
                scrollLines_ = std::clamp(scrollLines_ - io.MouseWheel * 3.0f, 0.0f,
                                          maxScrollLines(size.y, height));
            }
        }
    }
}

void ScriptEditor::refreshMarks() {
    if (revision_ == marksRevision_ && cursor_ == marksCursor_ && anchor_ == marksAnchor_ &&
        tokens_.size() == source_.size()) {
        return;
    }
    // The lex is the expensive half, so it follows the buffer only; moving the
    // caret reuses it.
    const bool bufferChanged = revision_ != marksRevision_ || tokens_.size() != source_.size();
    marksRevision_ = revision_;
    marksCursor_ = cursor_;
    marksAnchor_ = anchor_;
    if (bufferChanged) {
        tokens_ = classifyLua(source_);
    }

    const auto tokenAt = [this](int offset) {
        if (offset < 0 || static_cast<size_t>(offset) >= tokens_.size()) {
            return LuaToken::Plain;
        }
        return tokens_[static_cast<size_t>(offset)];
    };
    const auto charAt = [this](int offset) -> char {
        if (offset < 0 || static_cast<size_t>(offset) >= source_.size()) {
            return '\0';
        }
        return source_[static_cast<size_t>(offset)];
    };
    // A bracket is only a bracket when the lexer called it an operator: one
    // inside a string or a comment is text, and pairing it would move the marks
    // to a place the user cannot see.
    const auto codeBracket = [&](int offset) {
        return isBracket(charAt(offset)) && tokenAt(offset) == LuaToken::Operator;
    };

    matchOpen_ = -1;
    matchClose_ = -1;
    // The caret sits between two characters, so the bracket it means is the one
    // under it when there is one, else the one it was just typed past. Reading
    // only the first is what makes matching look broken right after typing `(`.
    int bracketAt = -1;
    if (codeBracket(cursor_)) {
        bracketAt = cursor_;
    } else if (codeBracket(cursor_ - 1)) {
        bracketAt = cursor_ - 1;
    }
    if (bracketAt >= 0) {
        const char bracket = charAt(bracketAt);
        int partner = -1;
        if (isOpenBracket(bracket)) {
            const char closer = closingBracket(bracket);
            int depth = 0;
            for (int i = bracketAt + 1; i < static_cast<int>(source_.size()); ++i) {
                if (!codeBracket(i)) {
                    continue;
                }
                const char c = charAt(i);
                if (isOpenBracket(c)) {
                    ++depth;
                    continue;
                }
                if (depth > 0) {
                    --depth;
                    continue;
                }
                partner = (c == closer) ? i : -1;
                break;
            }
        } else {
            const char opener = bracket == ')' ? '(' : (bracket == ']' ? '[' : '{');
            int depth = 0;
            for (int i = bracketAt - 1; i >= 0; --i) {
                if (!codeBracket(i)) {
                    continue;
                }
                const char c = charAt(i);
                if (!isOpenBracket(c)) {
                    ++depth;
                    continue;
                }
                if (depth > 0) {
                    --depth;
                    continue;
                }
                partner = (c == opener) ? i : -1;
                break;
            }
        }
        if (partner >= 0) {
            matchOpen_ = std::min(bracketAt, partner);
            matchClose_ = std::max(bracketAt, partner);
        }
    }

    occurrences_.clear();
    wordStart_ = -1;
    wordLength_ = 0;

    const int selectionStart = std::min(cursor_, anchor_);
    const int selectionEnd = std::max(cursor_, anchor_);
    const auto expand = [&](int offset) {
        int left = offset;
        while (left > 0 && isIdentChar(charAt(left - 1))) {
            --left;
        }
        int right = offset;
        while (right < static_cast<int>(source_.size()) && isIdentChar(charAt(right))) {
            ++right;
        }
        return std::pair<int, int>{left, right};
    };

    int begin = -1;
    int end = -1;
    if (selectionStart != selectionEnd) {
        bool allIdent = true;
        for (int i = selectionStart; i < selectionEnd && allIdent; ++i) {
            allIdent = isIdentChar(charAt(i));
        }
        if (allIdent) {
            begin = selectionStart;
            end = selectionEnd;
        }
    }
    if (begin < 0) {
        // `cursor_` is normally inside the word being typed, but at the end of
        // one it points at the character after it, which is the common case.
        if (isIdentChar(charAt(cursor_))) {
            const auto span = expand(cursor_);
            begin = span.first;
            end = span.second;
        } else if (cursor_ > 0 && isIdentChar(charAt(cursor_ - 1))) {
            const auto span = expand(cursor_ - 1);
            begin = span.first;
            end = span.second;
        }
    }
    if (begin < 0 || end - begin < 2) {
        return;
    }
    // Only a name the script itself uses: a keyword, a number or a word inside a
    // comment has no "other occurrences" worth pointing at.
    const LuaToken wordToken = tokenAt(begin);
    if (wordToken != LuaToken::Plain && wordToken != LuaToken::Api &&
        wordToken != LuaToken::Function) {
        return;
    }
    wordStart_ = begin;
    wordLength_ = end - begin;
    const std::string_view word(source_.data() + wordStart_, static_cast<size_t>(wordLength_));
    constexpr size_t kMaxOccurrences = 200;
    for (int i = 0; i + wordLength_ <= static_cast<int>(source_.size()); ++i) {
        if (source_[static_cast<size_t>(i)] != word.front()) {
            continue;
        }
        const LuaToken token = tokenAt(i);
        if (token != LuaToken::Plain && token != LuaToken::Api && token != LuaToken::Function) {
            continue;
        }
        if (i > 0 && isIdentChar(source_[static_cast<size_t>(i - 1)])) {
            continue;
        }
        if (i + wordLength_ < static_cast<int>(source_.size()) &&
            isIdentChar(source_[static_cast<size_t>(i + wordLength_)])) {
            continue;
        }
        if (std::string_view(source_.data() + i, static_cast<size_t>(wordLength_)) != word) {
            continue;
        }
        occurrences_.push_back(i);
        if (occurrences_.size() >= kMaxOccurrences) {
            break;
        }
    }
}

void ScriptEditor::drawSurface(const ImVec2& size, float textX, float advance, float height,
                               float fontSize, float gutterWidth, int firstLine, int lastLine) {
    const Palette p = palette();
    // The mark colours live in the Lua palette, next to the syntax hues they have
    // to sit beside; the editor palette owns only the selection and the chrome.
    const LuaPalette& lp = luaPalette();
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();

    ImFont* font = editorFont();
    const ImU32 plainColor = ImGui::GetColorU32(ImVec4(p.textPrimary.x, p.textPrimary.y,
                                                        p.textPrimary.z, 1.0f));
    const ImU32 gutterColor =
        ImGui::GetColorU32(ImVec4(p.editorGutter.x, p.editorGutter.y, p.editorGutter.z, 1.0f));
    const ImU32 lineColor =
        ImGui::GetColorU32(ImVec4(p.border.x, p.border.y, p.border.z, 1.0f));

    // Maps a byte offset within a line to its x, by measuring the real text
    // before it. Byte-offset-times-a-cell used to be good enough for a pure
    // monospace face, but Cascadia Code is not perfectly uniform and any
    // multi-byte character drifts, so the text, the selection and the caret could
    // each land a fraction of a cell apart — that is the gap that showed up once
    // auto-pair put the caret mid-line. One function for all three means they
    // cannot disagree.
    const auto xForOffset = [&](int lineBegin, int offsetInLine) -> float {
        if (offsetInLine <= 0) {
            return 0.0f;
        }
        const char* data = source_.data() + lineBegin;
        return font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, data, data + offsetInLine).x;
    };

    // Fills a byte range across however many lines it spans. The selection and
    // the two mark kinds all share it, so every mark maps offsets to x exactly
    // the way the text does.
    const auto fillRange = [&](int start, int end, const ImVec4& color) {
        if (end <= start) {
            return;
        }
        const int from = std::max(start, lineStart(firstLine));
        for (int line = lineOf(from); line <= std::min(lineOf(end), lastLine); ++line) {
            const float y = pos.y + static_cast<float>(line - firstLine) * height;
            const int rowStart =
                line == lineOf(from) ? std::max(start, lineStart(line)) : lineStart(line);
            const int rowEnd = line == lineOf(end) ? end : lineEnd(line);
            const int lb = lineStart(line);
            const float x0 = textX + xForOffset(lb, rowStart - lb);
            const float x1 = textX + xForOffset(lb, rowEnd - lb);
            drawList->AddRectFilled(ImVec2(x0, y), ImVec2(std::max(x1, x0 + 1.0f), y + height),
                                    ImGui::GetColorU32(color));
        }
    };

    // Current line band, underneath everything else.
    if (cursorLine_ >= firstLine && cursorLine_ <= lastLine) {
        const float y = pos.y + static_cast<float>(cursorLine_ - firstLine) * height;
        drawList->AddRectFilled(ImVec2(pos.x, y), ImVec2(pos.x + size.x, y + height),
                                ImGui::GetColorU32(ImVec4(p.editorCurrentLine.x,
                                                          p.editorCurrentLine.y,
                                                          p.editorCurrentLine.z, 1.0f)));
    }

    // Errors, as a red line tint across the row plus a red gutter number. Drawn
    // under the text so the glyphs stay readable; the underline goes on top of
    // the text, below.
    for (const Diagnostic& diagnostic : diagnostics_) {
        const int line = diagnostic.line;
        if (line < firstLine || line > lastLine) {
            continue;
        }
        const float y = pos.y + static_cast<float>(line - firstLine) * height;
        drawList->AddRectFilled(ImVec2(pos.x, y), ImVec2(pos.x + size.x, y + height),
                                ImGui::GetColorU32(ImVec4(p.error.x, p.error.y, p.error.z, 0.15f)));
    }

    if (cursor_ != anchor_) {
        fillRange(std::min(cursor_, anchor_), std::max(cursor_, anchor_), p.editorSelection);
    }

    const auto lineHasError = [this](int line) {
        for (const Diagnostic& diagnostic : diagnostics_) {
            if (diagnostic.line == line) {
                return true;
            }
        }
        return false;
    };

    // Line numbers, in their own column and outside the text clip below -- the
    // numbers start where the text stops, and clipping the whole surface is what
    // erased every one of them. A line with an error gets a red number, which is
    // the marker a reader scans for before reading the squiggle.
    for (int line = firstLine; line <= lastLine; ++line) {
        const std::string number = std::to_string(line + 1);
        const ImU32 numberColor =
            lineHasError(line)
                ? ImGui::GetColorU32(ImVec4(p.error.x, p.error.y, p.error.z, 1.0f))
                : gutterColor;
        drawList->AddText(font, fontSize,
                          ImVec2(pos.x + gutterWidth - kGutterPadding -
                                     ImGui::CalcTextSize(number.c_str()).x,
                                 pos.y + static_cast<float>(line - firstLine) * height +
                                     kLineSpacing * 0.5f),
                          numberColor, number.c_str());
    }

    LuaLexState lexState;
    for (int line = 0; line < firstLine; ++line) {
        // The tokenizer is line based, so replay the block state of the skipped
        // lines before drawing the first visible one.
        const int start = lineStart(line);
        const int end = lineEnd(line);
        static_cast<void>(tokenizeLua(
            std::string_view(source_).substr(static_cast<size_t>(start),
                                             static_cast<size_t>(end - start)),
            lexState));
    }

    // The code only is clipped, to the column right of the gutter, so a line
    // scrolled left cannot draw back over the line numbers.
    ImGui::PushClipRect(ImVec2(pos.x + gutterWidth + kGutterGap, pos.y),
                        ImVec2(pos.x + size.x, pos.y + size.y), true);

    // Marks, under the glyphs: every other use of the word at the caret, then
    // the bracket pair. A mark inside the selection is skipped rather than
    // stacked -- two translucent fills paint a darker patch, which reads as a
    // third kind of mark.
    {
        const int selectionStart = std::min(cursor_, anchor_);
        const int selectionEnd = std::max(cursor_, anchor_);
        for (const int occurrence : occurrences_) {
            const int occurrenceEnd = occurrence + wordLength_;
            if (occurrence >= selectionStart && occurrenceEnd <= selectionEnd) {
                continue;
            }
            fillRange(occurrence, occurrenceEnd,
                       ImVec4(lp.wordOccurrence[0], lp.wordOccurrence[1], lp.wordOccurrence[2],
                              lp.wordOccurrence[3]));
        }
        if (matchOpen_ >= 0) {
            const ImVec4 bracket(lp.bracketMatch[0], lp.bracketMatch[1], lp.bracketMatch[2],
                                 lp.bracketMatch[3]);
            fillRange(matchOpen_, matchOpen_ + 1, bracket);
            fillRange(matchClose_, matchClose_ + 1, bracket);
        }
    }

    for (int line = firstLine; line <= lastLine; ++line) {
        const float y = pos.y + static_cast<float>(line - firstLine) * height + kLineSpacing * 0.5f;
        const int start = lineStart(line);
        const int end = lineEnd(line);
        const bool hasError = lineHasError(line);

        if (end <= start) {
            if (hasError) {
                // An error on an empty line (e.g. an unexpected <eof>) still
                // needs a visible mark, so a short squiggle is drawn at the
                // margin.
                const float uy = pos.y + static_cast<float>(line - firstLine + 1) * height - 3.0f;
                drawList->AddLine(ImVec2(textX, uy), ImVec2(textX + advance * 3.0f, uy),
                                  ImGui::GetColorU32(ImVec4(p.error.x, p.error.y, p.error.z, 1.0f)),
                                  1.5f);
            }
            continue;
        }
        const std::string_view view(source_.data() + start, static_cast<size_t>(end - start));
        for (const LuaSpan& span : tokenizeLua(view, lexState)) {
            const char* from = view.data() + span.start;
            drawList->AddText(font, fontSize,
                              ImVec2(textX + xForOffset(start, span.start), y),
                              span.token == LuaToken::Plain
                                  ? plainColor
                                  : ImGui::GetColorU32(luaTokenColor(span.token)),
                              from, from + span.length);
        }

        // The underline (VSCode's squiggle is a wave; a straight red rule is the
        // same signal without a per-pixel wave, which the draw list has no
        // primitive for).
        if (hasError) {
            const float uy = pos.y + static_cast<float>(line - firstLine + 1) * height - 2.0f;
            const float ux1 = textX + xForOffset(start, end - start);
            drawList->AddLine(ImVec2(textX, uy), ImVec2(ux1, uy),
                              ImGui::GetColorU32(ImVec4(p.error.x, p.error.y, p.error.z, 1.0f)),
                              1.5f);
        }
    }
    ImGui::PopClipRect();

    drawList->AddLine(ImVec2(pos.x + gutterWidth, pos.y), ImVec2(pos.x + gutterWidth, pos.y + size.y),
                      lineColor);
    drawList->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), lineColor);

    if (focused_ && caretVisible_ && cursorLine_ >= firstLine && cursorLine_ <= lastLine) {
        const int lineBegin = lineStart(cursorLine_);
        const float x = textX + xForOffset(lineBegin, cursor_ - lineBegin);
        const float y = pos.y + static_cast<float>(cursorLine_ - firstLine) * height;
        drawList->AddLine(ImVec2(x, y + 1.0f), ImVec2(x, y + height - 1.0f),
                          ImGui::GetColorU32(ImVec4(p.editorCaret.x, p.editorCaret.y,
                                                    p.editorCaret.z, p.editorCaret.w)),
                          2.0f);
    }
}

std::string ScriptEditor::statusText() const {
    std::istringstream stream(source_);
    std::string line;
    int count = 1;
    while (std::getline(stream, line)) {
        ++count;
    }
    std::string text = std::to_string(std::max(1, count - 1)) + " lines";
    if (dirty_) {
        text += " • modified";
    }
    return text;
}

bool ScriptEditor::draw(const std::string& title, const Callbacks& callbacks, bool running) {
    static_cast<void>(title);
    static_cast<void>(callbacks);
    static_cast<void>(running);

    if (linesDirty_) {
        rebuildLines();
    }
    cursor_ = std::max(0, std::min(static_cast<int>(source_.size()), cursor_));
    anchor_ = std::max(0, std::min(static_cast<int>(source_.size()), anchor_));
    cursorLine_ = lineOf(cursor_);

    const Palette p = palette();
    const float fontSize = monoBaseSize() * zoom_;
    ImFont* font = editorFont();
    const float advance = advanceFor(font, fontSize);
    const float height = lineHeightFor(fontSize);

    ImGui::PushStyleColor(ImGuiCol_ChildBg,
                          ImVec4(p.editorBg.x, p.editorBg.y, p.editorBg.z, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, activeTheme().rounding);
    const bool visible =
        ImGui::BeginChild("##editor", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    if (visible) {
        // A little space above the first line so the code is not flush with the
        // child border; the same inset is applied to the surface and to the hit
        // test, because both read the cursor position.
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + kTopPadding);
        const ImVec2 area = ImGui::GetContentRegionAvail();
        const ImVec2 contentPos = ImGui::GetCursorScreenPos();
        const float viewHeight = std::max(1.0f, area.y - kTopPadding);
        const float maxScroll = maxScrollLines(viewHeight, height);
        const bool showScrollbar = maxScroll > 0.0f;
        constexpr float scrollbarWidth = 16.0f;
        const ImVec2 size(std::max(1.0f, area.x - (showScrollbar ? scrollbarWidth : 0.0f)),
                          viewHeight);
        const int lineCount = static_cast<int>(lineStarts_.size());
        const std::string counter = std::to_string(std::max(lineCount, 1));
        const float gutterWidth = ImGui::CalcTextSize(counter.c_str()).x + kGutterPadding * 2.0f;
        const float textX = ImGui::GetCursorScreenPos().x + gutterWidth + kGutterGap;
        const int firstLine = std::max(0, std::min(static_cast<int>(scrollLines_), lineCount - 1));
        const int lastLine = std::min(lineCount - 1, firstLine + static_cast<int>(size.y / height));

        // The text is drawn shifted left by the horizontal scroll, and clipped so
        // it cannot run over the gutter. `surfaceX` is what the drawing and the
        // hit test both use, so a click still lands on the character it looks
        // like it landed on.
        const float gutterRight = ImGui::GetCursorScreenPos().x + gutterWidth;
        const float textAreaX = gutterRight + kGutterGap;
        const float textWidth = std::max(1.0f, size.x - (textAreaX - ImGui::GetCursorScreenPos().x));
        const float surfaceX = textX - scrollX_;

        // The clip around the code lives inside drawSurface, around the text
        // only: the gutter sits left of the text column, so clipping the whole
        // surface here clipped the line numbers away with it.
        //
        // The marks are refreshed first because they are whole-buffer questions
        // (a bracket's partner and a word's other uses can be off screen), and
        // the surface only knows the lines it paints.
        refreshMarks();
        drawSurface(size, surfaceX, advance, height, fontSize, gutterWidth, firstLine, lastLine);
        handleMouse(size, surfaceX, advance, height, firstLine);

        // Horizontal scroll: Shift + wheel, or a genuine horizontal wheel. Plain
        // wheel stays vertical. Applied before the caret nudge so both agree this
        // frame.
        {
            const ImGuiIO& io = ImGui::GetIO();
            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) {
                float dx = 0.0f;
                if (io.KeyShift) {
                    dx = io.MouseWheel;
                } else if (io.MouseWheelH != 0.0f) {
                    dx = io.MouseWheelH;
                }
                if (dx != 0.0f) {
                    scrollX_ = std::max(0.0f, scrollX_ - dx * advance * 6.0f);
                }
            }
        }

        // Keep the caret in view horizontally. Without this, typing past the right
        // edge (or clicking it) left the caret off screen with no scroll to reach
        // it. The margin keeps the caret a cell away from the edge rather than
        // flush against it.
        {
            const float caretX = surfaceX +
                                 font
                                         ->CalcTextSizeA(fontSize, FLT_MAX, 0.0f,
                                                         source_.data() + lineStart(cursorLine_),
                                                         source_.data() + cursor_)
                                         .x;
            const float marginPx = advance * 2.0f;
            if (caretX < textAreaX + marginPx) {
                scrollX_ = std::max(0.0f, scrollX_ - (textAreaX + marginPx - caretX));
            } else if (caretX > textAreaX + textWidth - marginPx) {
                scrollX_ += caretX - (textAreaX + textWidth - marginPx);
            }
        }

        // Keep the caret in view, but only when it actually moved (or when a
        // fresh buffer, a new focus, a font zoom or a resize changed the room it
        // has). This block used to run on every frame, which is what made the
        // file unscrollable: the wheel moved the view, and the next frame's caret
        // clamp moved it straight back, so neither end was reachable. The margin
        // keeps the caret off the edge instead of flush against it.
        const float visibleLines = std::max(1.0f, size.y / height);
        const float margin = 2.0f;
        if (refollow_ || cursor_ != caretFollow_ || visibleLines != lastVisibleLines_) {
            if (static_cast<float>(cursorLine_) < scrollLines_ + margin) {
                scrollLines_ = std::max(0.0f, static_cast<float>(cursorLine_) - margin);
            } else if (static_cast<float>(cursorLine_) > scrollLines_ + visibleLines - margin - 1.0f) {
                scrollLines_ = static_cast<float>(cursorLine_) - visibleLines + margin + 1.0f;
            }
            scrollLines_ = std::clamp(std::floor(std::max(0.0f, scrollLines_)), 0.0f,
                                      maxScrollLines(size.y, height));
            caretFollow_ = cursor_;
            lastVisibleLines_ = visibleLines;
            refollow_ = false;
        }

        if (showScrollbar) {
            const ImVec2 trackMin(contentPos.x + area.x - scrollbarWidth, contentPos.y);
            const float trackHeight = size.y;
            const float thumbHeight = std::min(
                trackHeight, std::max(24.0f, trackHeight *
                                                  (static_cast<float>(lineCount) - maxScroll) /
                                                  static_cast<float>(lineCount)));
            const float maxThumbTop = std::max(0.0f, trackHeight - thumbHeight);
            const float thumbTop = trackMin.y + (maxScroll > 0.0f
                                                     ? scrollLines_ / maxScroll * maxThumbTop
                                                     : 0.0f);
            const float trackCenter = trackMin.x + scrollbarWidth * 0.5f;
            ImDrawList* drawList = ImGui::GetWindowDrawList();
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::InvisibleButton("##vertical_scrollbar", ImVec2(scrollbarWidth, trackHeight));
            const bool hovered = ImGui::IsItemHovered();
            const bool active = ImGui::IsItemActive();
            if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (ImGui::IsItemActivated()) {
                const float mouseY = ImGui::GetMousePos().y;
                scrollbarDragOffset_ = mouseY >= thumbTop && mouseY <= thumbTop + thumbHeight
                                           ? mouseY - thumbTop
                                           : thumbHeight * 0.5f;
            }
            if (active && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const float mouseY = ImGui::GetMousePos().y;
                const float top = std::clamp(mouseY - scrollbarDragOffset_ - trackMin.y,
                                             0.0f, maxThumbTop);
                scrollLines_ = maxThumbTop > 0.0f
                                   ? std::floor(top / maxThumbTop * maxScroll)
                                   : 0.0f;
                refollow_ = false;
            } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                scrollbarDragOffset_ = -1.0f;
            }
            const float updatedTop = trackMin.y + (maxScroll > 0.0f
                                                       ? scrollLines_ / maxScroll * maxThumbTop
                                                       : 0.0f);
            const ImGuiCol thumbColor = active ? ImGuiCol_ScrollbarGrabActive
                                               : hovered ? ImGuiCol_ScrollbarGrabHovered
                                                         : ImGuiCol_ScrollbarGrab;
            drawList->AddLine(ImVec2(trackCenter, trackMin.y),
                              ImVec2(trackCenter, trackMin.y + trackHeight),
                              ImGui::GetColorU32(
                                  ImVec4(p.border.x, p.border.y, p.border.z, 1.0f)),
                              8.0f);
            drawList->AddRectFilled(ImVec2(trackCenter - 5.0f, updatedTop),
                                    ImVec2(trackCenter + 5.0f, updatedTop + thumbHeight),
                                    ImGui::GetColorU32(thumbColor), 4.0f);
        }

        if (focusRequested_) {
            ImGui::SetKeyboardFocusHere(-1);
            focusRequested_ = false;
            focused_ = true;
        }
        // A click anywhere that is not the editor surface takes focus away, so a
        // user can click a button and stop typing into the buffer. `focused_` is
        // otherwise set by handleMouse when the surface is clicked.
        if (focused_ && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            !ImGui::IsItemHovered() && !ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) {
            focused_ = false;
        }
        // IsWindowFocused keeps the caret alive while the child genuinely holds
        // nav focus (keyboard navigation, not a click).
        focused_ = focused_ || ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        if (focused_) {
            // Claim keyboard ownership while focused. Without this the page can
            // consume arrow keys and scroll, which reads as the text jumping
            // ("ke atas") as you type and leaves Ctrl+C/V unrouted.
            ImGui::SetNextFrameWantCaptureKeyboard(true);
            handleKeyboard();
            blinkAccumulator_ += ImGui::GetIO().DeltaTime;
            if (blinkAccumulator_ >= 0.5) {
                blinkAccumulator_ = 0.0;
                caretVisible_ = !caretVisible_;
            }
        }
    } else {
        focused_ = false;
    }

    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    return focused_;
}

} // namespace zephyr::ui
