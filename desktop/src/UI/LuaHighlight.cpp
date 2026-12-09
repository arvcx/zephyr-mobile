#include "UI/LuaHighlight.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <iterator>

#include "UI/UITheme.hpp"

namespace zephyr::ui {

namespace {

constexpr std::array<std::string_view, 22> kKeywords = {
    "and", "break", "do", "else", "elseif", "end",  "false", "for",  "function", "goto",
    "if",   "in",    "local", "nil", "not", "or", "repeat", "return", "then", "true",
    "until", "while"};

bool isKeyword(std::string_view word) {
    return std::find(kKeywords.begin(), kKeywords.end(), word) != kKeywords.end();
}

bool isWordStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool isWordChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool isBracket(char c) {
    return c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}';
}

/// The names the runtime already provides.
///
/// Two groups, merged and sorted once on first use. Hand sorting one flat list
/// is how a name quietly goes missing; keeping the groups readable and letting
/// `std::sort` do the ordering means the only rule to remember is "add it here
/// when you register it in `Scripting/Bindings`".
const std::vector<std::string_view>& apiNames() {
    static const std::vector<std::string_view> names = [] {
        // Lua's own globals and standard library tables (Lua 5.4 as embedded by
        // third_party/lua). `bit32` is 5.2 legacy but the runtime exposes it.
        static constexpr std::array<std::string_view, 35> kLuaVm = {
            "_G",       "_VERSION", "assert", "bit32",     "collectgarbage",
            "coroutine", "debug",   "dofile", "error",     "getmetatable",
            "io",       "ipairs",   "load",   "loadfile",  "math",
            "next",     "os",       "pairs",  "pcall",     "print",
            "rawequal", "rawget",   "rawlen", "rawset",    "require",
            "select",   "setmetatable", "string", "table", "tonumber",
            "tostring", "type",     "unpack", "utf8",      "xpcall"};

        // Everything `src/Scripting/Bindings/*.cpp` installs as a global or as an
        // enum/class table. A binding that is not listed here still runs; it just
        // draws in the plain colour, so this list going stale is cosmetic.
        static constexpr std::array<std::string_view, 62> kZephyr = {
            "BotStatus",   "Event",        "GameUpdatePacket", "Platform",
            "Proxy",       "RTVAR",        "VariantType",      "Vector2",
            "Vector3",     "Webhook",      "addBot",           "addEvent",
            "after",       "clearConsole", "every",            "file",
            "findItem",    "findPath",     "findPlayer",       "getBot",
            "getBotId",    "getBots",      "getInfo",          "getInfos",
            "getInventory", "getItem",     "getItemCount",     "getItems",
            "getLocal",    "getNPC",       "getNPCs",          "getObject",
            "getObjects",  "getPlayer",    "getPlayerCount",   "getPlayers",
            "getProxyManager", "getTile",  "getTiles",         "getTilesSafe",
            "getWorld",    "http",         "isWalkable",       "itemName",
            "listen",      "listeners",    "listenEvents",     "log",
            "now",         "packetNames",  "packetStats",      "removeColor",
            "removeEvent", "removeEvents", "runThread",        "searchItems",
            "selectItem",  "sendAction",   "sendPacket",       "sleep",
            "stopTimer",   "zephyrVersion"};

        std::vector<std::string_view> merged;
        merged.reserve(kLuaVm.size() + kZephyr.size());
        merged.insert(merged.end(), kLuaVm.begin(), kLuaVm.end());
        merged.insert(merged.end(), kZephyr.begin(), kZephyr.end());
        std::sort(merged.begin(), merged.end());
        merged.erase(std::unique(merged.begin(), merged.end()), merged.end());
        return merged;
    }();
    return names;
}

bool isApiName(std::string_view word) {
    const std::vector<std::string_view>& names = apiNames();
    return std::binary_search(names.begin(), names.end(), word);
}

/// The tables whose fields are part of the standard library. `string.format`
/// is an API call; `bot.format` is the script's own field and stays plain.
bool isStdLibTable(std::string_view name) {
    static constexpr std::array<std::string_view, 9> kTables = {
        "bit32", "coroutine", "debug", "io", "math", "os", "string", "table", "utf8"};
    return std::find(kTables.begin(), kTables.end(), name) != kTables.end();
}

/// True when `at` is the start of a long bracket (`[`, N `=`, `[`). The return
/// value is the number of `=` signs, i.e. the bracket's level, or -1 when this
/// is an ordinary `[`.
int longBracketLevel(std::string_view line, size_t at) {
    if (at >= line.size() || line[at] != '[') {
        return -1;
    }
    size_t cursor = at + 1;
    int level = 0;
    while (cursor < line.size() && line[cursor] == '=') {
        ++cursor;
        ++level;
    }
    return (cursor < line.size() && line[cursor] == '[') ? level : -1;
}

/// Index of the `]` that opens the closer matching `level`, or npos.
size_t findLongBracketClose(std::string_view line, size_t from, int level) {
    const size_t width = static_cast<size_t>(level);
    for (size_t i = from; i + width + 1 < line.size(); ++i) {
        if (line[i] != ']') {
            continue;
        }
        size_t cursor = i + 1;
        int seen = 0;
        while (cursor < line.size() && line[cursor] == '=') {
            ++cursor;
            ++seen;
        }
        if (seen == level && cursor < line.size() && line[cursor] == ']') {
            return i;
        }
    }
    return std::string_view::npos;
}

/// Index one past the closing quote, or npos when the string runs on.
size_t findQuotedEnd(std::string_view line, size_t from, char quote) {
    size_t cursor = from;
    while (cursor < line.size()) {
        const char c = line[cursor];
        if (c == '\\') {
            cursor += 2;
            continue;
        }
        if (c == quote) {
            return cursor + 1;
        }
        ++cursor;
    }
    return std::string_view::npos;
}

/// True when the word at `at` follows a `.` whose own receiver is a standard
/// library table, i.e. `string.` in `string.format`.
bool followsStdLibTable(std::string_view line, int at) {
    int cursor = at - 1;
    while (cursor >= 0 && (line[static_cast<size_t>(cursor)] == ' ' ||
                           line[static_cast<size_t>(cursor)] == '\t')) {
        --cursor;
    }
    if (cursor < 0 || line[static_cast<size_t>(cursor)] != '.') {
        return false;
    }
    --cursor;
    while (cursor >= 0 && (line[static_cast<size_t>(cursor)] == ' ' ||
                           line[static_cast<size_t>(cursor)] == '\t')) {
        --cursor;
    }
    const int end = cursor + 1;
    while (cursor >= 0 && isWordChar(line[static_cast<size_t>(cursor)])) {
        --cursor;
    }
    const auto tail = static_cast<size_t>(end - cursor - 1);
    if (tail == 0) {
        return false;
    }
    return isStdLibTable(line.substr(static_cast<size_t>(cursor + 1), tail));
}

void push(std::vector<LuaSpan>& spans, int start, int length, LuaToken token) {
    if (length <= 0) {
        return;
    }
    // Merge with the previous run when the class matches, so a line of keywords
    // becomes one span instead of twenty.
    if (!spans.empty() && spans.back().token == token &&
        spans.back().start + spans.back().length == start) {
        spans.back().length += length;
        return;
    }
    spans.push_back(LuaSpan{start, length, token});
}

} // namespace

const LuaPalette& luaPalette() {
    // Named `result`, not `palette`: a local named `palette` would be in scope
    // inside its own initializer and shadow the theme accessor used below.
    static const LuaPalette result = [] {
        LuaPalette p{};
        // Tuned to the Zephyr editor well (#0D0D10) on the graphite theme.
        // Syntax is content, not chrome, so it keeps real hues; the one rule is
        // that the UI's status colours are not reused here. Functions were violet
        // because they sat beside the old violet accent, and that accent is gone:
        // green is the one hue that neither the other token classes nor the
        // status family uses, so a function name cannot be read as "this line
        // succeeded". The comment stays dimmer than code on purpose, but does not
        // fade into the background.
        colorFromHex("#8CBEFF", p.keyword);
        colorFromHex("#F0B76A", p.number);
        colorFromHex("#5FD3E0", p.string);
        colorFromHex("#8A93A6", p.comment);
        colorFromHex("#8CD6A6", p.function);
        colorFromHex("#A9B4C6", p.operator_);
        // What is left of the wheel once keyword, number, string, comment and
        // function own theirs: a muted periwinkle, close enough to the keyword
        // blue to read as "the same family of provided names" and far enough to
        // never be mistaken for one.
        colorFromHex("#B7A6E8", p.api);

        // The two marks are the theme's own accent at a low alpha rather than a
        // hue: they sit under the text and must not compete with it. `colorFromHex`
        // writes alpha 1.0, so the alpha is assigned rather than parsed.
        const Palette base = palette();
        p.bracketMatch[0] = base.accent.x;
        p.bracketMatch[1] = base.accent.y;
        p.bracketMatch[2] = base.accent.z;
        p.bracketMatch[3] = 0.16f;
        p.wordOccurrence[0] = base.accent.x;
        p.wordOccurrence[1] = base.accent.y;
        p.wordOccurrence[2] = base.accent.z;
        p.wordOccurrence[3] = 0.08f;
        return p;
    }();
    return result;
}

ImVec4 luaTokenColor(LuaToken token) {
    const LuaPalette& p = luaPalette();
    const float* color = p.operator_;
    switch (token) {
    case LuaToken::Keyword:
        color = p.keyword;
        break;
    case LuaToken::Number:
        color = p.number;
        break;
    case LuaToken::String:
        color = p.string;
        break;
    case LuaToken::Comment:
        color = p.comment;
        break;
    case LuaToken::Function:
        color = p.function;
        break;
    case LuaToken::Api:
        color = p.api;
        break;
    case LuaToken::Operator:
        color = p.operator_;
        break;
    case LuaToken::Plain:
        break;
    }
    return ImVec4(color[0], color[1], color[2], 1.0f);
}

std::vector<LuaSpan> tokenizeLua(std::string_view line, LuaLexState& state) {
    std::vector<LuaSpan> spans;
    const int length = static_cast<int>(line.size());
    int index = 0;

    // Continuation of a construct opened on an earlier line covers the head of
    // this one; normal scanning resumes after its closer.
    if (state.longCommentLevel >= 0) {
        const size_t close = findLongBracketClose(line, 0, state.longCommentLevel);
        if (close == std::string_view::npos) {
            push(spans, 0, length, LuaToken::Comment);
            return spans;
        }
        const int end = static_cast<int>(close) + state.longCommentLevel + 2;
        push(spans, 0, end, LuaToken::Comment);
        index = end;
        state.longCommentLevel = -1;
    } else if (state.longStringLevel >= 0) {
        const size_t close = findLongBracketClose(line, 0, state.longStringLevel);
        if (close == std::string_view::npos) {
            push(spans, 0, length, LuaToken::String);
            return spans;
        }
        const int end = static_cast<int>(close) + state.longStringLevel + 2;
        push(spans, 0, end, LuaToken::String);
        index = end;
        state.longStringLevel = -1;
    } else if (state.stringQuote != '\0') {
        const size_t end = findQuotedEnd(line, 0, state.stringQuote);
        if (end == std::string_view::npos) {
            push(spans, 0, length, LuaToken::String);
            return spans;
        }
        push(spans, 0, static_cast<int>(end), LuaToken::String);
        index = static_cast<int>(end);
        state.stringQuote = '\0';
    }

    while (index < length) {
        const char c = line[static_cast<size_t>(index)];

        if (c == '-' && index + 1 < length && line[static_cast<size_t>(index + 1)] == '-') {
            const int level = longBracketLevel(line, static_cast<size_t>(index) + 2);
            if (level >= 0) {
                const auto open = static_cast<size_t>(index) + 2;
                const size_t close =
                    findLongBracketClose(line, open + static_cast<size_t>(level) + 2, level);
                if (close == std::string_view::npos) {
                    push(spans, index, length - index, LuaToken::Comment);
                    state.longCommentLevel = level;
                    return spans;
                }
                const int end = static_cast<int>(close) + level + 2;
                push(spans, index, end - index, LuaToken::Comment);
                index = end;
                continue;
            }
            // Line comment: runs to the end of the line.
            push(spans, index, length - index, LuaToken::Comment);
            return spans;
        }

        // A long string. Lua's lexer treats `[[` as one wherever it appears, so
        // `t[[key]]` really is a call with a string argument, and colouring it as
        // a string is the truth rather than a guess.
        if (c == '[') {
            const int level = longBracketLevel(line, static_cast<size_t>(index));
            if (level >= 0) {
                const size_t close = findLongBracketClose(
                    line, static_cast<size_t>(index) + static_cast<size_t>(level) + 2, level);
                if (close == std::string_view::npos) {
                    push(spans, index, length - index, LuaToken::String);
                    state.longStringLevel = level;
                    return spans;
                }
                const int end = static_cast<int>(close) + level + 2;
                push(spans, index, end - index, LuaToken::String);
                index = end;
                continue;
            }
        }

        if (c == '"' || c == '\'') {
            const size_t end = findQuotedEnd(line, static_cast<size_t>(index) + 1, c);
            if (end == std::string_view::npos) {
                push(spans, index, length - index, LuaToken::String);
                state.stringQuote = c;
                return spans;
            }
            push(spans, index, static_cast<int>(end) - index, LuaToken::String);
            index = static_cast<int>(end);
            continue;
        }

        if (std::isdigit(static_cast<unsigned char>(c)) != 0) {
            int cursor = index;
            while (cursor < length) {
                const char d = line[static_cast<size_t>(cursor)];
                const bool numeric = std::isalnum(static_cast<unsigned char>(d)) != 0 || d == '.' ||
                                     d == 'x' || d == 'X';
                if (!numeric) {
                    break;
                }
                ++cursor;
            }
            push(spans, index, cursor - index, LuaToken::Number);
            index = cursor;
            continue;
        }

        if (isWordStart(c)) {
            int cursor = index;
            while (cursor < length && isWordChar(line[static_cast<size_t>(cursor)])) {
                ++cursor;
            }
            const std::string_view word = line.substr(static_cast<size_t>(index),
                                                      static_cast<size_t>(cursor - index));
            if (isKeyword(word)) {
                push(spans, index, cursor - index, LuaToken::Keyword);
            } else if (isApiName(word) || followsStdLibTable(line, index)) {
                // A provided name is coloured as provided even when it is not
                // being called: `print` and `print(...)` are the same thing.
                push(spans, index, cursor - index, LuaToken::Api);
            } else if (cursor < length && line[static_cast<size_t>(cursor)] == '(') {
                push(spans, index, cursor - index, LuaToken::Function);
            } else {
                push(spans, index, cursor - index, LuaToken::Plain);
            }
            index = cursor;
            continue;
        }

        const bool isOperator = std::strchr("+-*/%^#=<>~:;&|.,(){}[]", c) != nullptr;
        push(spans, index, 1, isOperator ? LuaToken::Operator : LuaToken::Plain);
        ++index;
    }

    return spans;
}

std::vector<LuaToken> classifyLua(std::string_view source) {
    std::vector<LuaToken> tokens(source.size(), LuaToken::Plain);
    if (source.empty()) {
        return tokens;
    }
    LuaLexState state;
    size_t lineBegin = 0;
    while (lineBegin <= source.size()) {
        size_t lineEnd = source.find('\n', lineBegin);
        if (lineEnd == std::string_view::npos) {
            lineEnd = source.size();
        }
        const std::string_view line = source.substr(lineBegin, lineEnd - lineBegin);
        for (const LuaSpan& span : tokenizeLua(line, state)) {
            const size_t from = lineBegin + static_cast<size_t>(span.start);
            const size_t to = std::min(source.size(), from + static_cast<size_t>(span.length));
            for (size_t i = from; i < to; ++i) {
                tokens[i] = span.token;
            }
        }
        if (lineEnd >= source.size()) {
            break;
        }
        lineBegin = lineEnd + 1;
    }
    return tokens;
}

} // namespace zephyr::ui
