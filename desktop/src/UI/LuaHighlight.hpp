#pragma once

// Lua tokenizer used by the script editor.
//
// A tiny hand written lexer: it classifies a source line into coloured runs and
// nothing else. Keeping it out of the editor means the editor stays a layout
// concern and the palette stays a single place to change.
//
// The editor draws a frame at a time and only tokenises the lines that are on
// screen, so the lexer is line based with the multi-line constructs carried
// across calls in `LuaLexState`. That model is what keeps a large script cheap
// to render; anything added here has to survive being called once per line, out
// of order (the editor replays the lines above the viewport to rebuild state).

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

namespace zephyr::ui {

enum class LuaToken : uint8_t {
    Plain = 0,
    Keyword,
    Number,
    String,
    Comment,
    Function,
    Operator,
    /// A name the runtime already provides: a Lua standard library global, a
    /// Zephyr binding registered from `Scripting/Bindings`, or a field of a
    /// standard library table (`string.format`). This is the distinction between
    /// "the script calls something that exists" and "the script defines this
    /// itself", which the plain green function colour cannot make.
    Api,
};

struct LuaSpan {
    int start = 0;
    int length = 0;
    LuaToken token = LuaToken::Plain;
};

/// Multi-line lexer state, carried from one line to the next.
///
/// A quoted string and a long bracket cannot be open at the same time (the first
/// one that opens swallows everything after it), so the three fields are
/// mutually exclusive in practice. `-1` means "not open".
struct LuaLexState {
    /// `--[==[` opened a comment at level 2; `-1` when no comment is open.
    int longCommentLevel = -1;
    /// `[==[` opened a string at level 2; `-1` when no string is open.
    int longStringLevel = -1;
    /// The quote character of an unterminated quoted string, or `'\0'`.
    ///
    /// Storing the character rather than a bool is the whole point: the old
    /// state was `bool inString` and the continuation always looked for `"`, so a
    /// single-quoted string carried across a line ended on the wrong character.
    char stringQuote = '\0';

    void reset() noexcept { *this = LuaLexState{}; }
    [[nodiscard]] bool inComment() const noexcept { return longCommentLevel >= 0; }
    [[nodiscard]] bool inString() const noexcept {
        return longStringLevel >= 0 || stringQuote != '\0';
    }
};

/// Muted syntax colours, tuned to sit next to the dark navy editor background
/// without competing with the text itself.
struct LuaPalette {
    float keyword[4];
    float number[4];
    float string[4];
    float comment[4];
    float function[4];
    float operator_[4];
    float api[4];
    /// Background of a bracket and its partner, and the (quieter) background of
    /// the other occurrences of the word under the caret. Both read as marks
    /// under the text, not as a second colour for it.
    float bracketMatch[4];
    float wordOccurrence[4];
};

const LuaPalette& luaPalette();

/// Tokenises one line. Long comments (`--[==[ … ]==]`), long strings
/// (`[[ … ]]`, `[=[ … ]=]`) and quoted strings that do not close on the line are
/// carried across calls through `state`, which is updated in place.
std::vector<LuaSpan> tokenizeLua(std::string_view line, LuaLexState& state);

/// Tokenises the whole of `source` and returns one class per byte, so a caller
/// can ask "is the bracket at offset N real code?" without re-lexing. Line
/// breaks are Plain. Used by the editor for bracket matching and for deciding
/// which occurrences of a word may be highlighted.
std::vector<LuaToken> classifyLua(std::string_view source);

/// Colour for a token, as an ImVec4.
ImVec4 luaTokenColor(LuaToken token);

} // namespace zephyr::ui
