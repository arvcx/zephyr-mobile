#include "Game/Text/ColorCodes.hpp"

#include <utility>

namespace zephyr::game {
namespace {

/// The client's palette, keyed by the character that follows the backtick.
///
/// A switch rather than a map: 27 fixed entries, no allocation, and the
/// compiler checks the whole thing at once. The grouping is the client's own
/// (digits, punctuation, letters) so a value can be diffed against the wiki
/// table by eye.
std::optional<std::uint32_t> lookup(char code) {
    switch (code) {
    case '0': return 0xFFFFFF; // default / white
    case '1': return 0xADF4FF; // light cyan
    case '2': return 0x49FC00; // green
    case '3': return 0xBFDAFF; // light blue
    case '4': return 0xFF271D; // crazy red
    case '5': return 0xEBB7FF; // pinky purple
    case '6': return 0xFFCA6F; // brown
    case '7': return 0xE6E6E6; // light gray
    case '8': return 0xFF9445; // crazy orange
    case '9': return 0xFFEE7D; // yellow
    case '!': return 0xD1FFF9; // bright cyan
    case '@': return 0xFFCDC9; // bright red/pink
    case '#': return 0xFF8FF3; // bright purple
    case '$': return 0xFFFCC5; // pale yellow
    case '^': return 0xB5FF97; // light green
    case '&': return 0xFEEBFF; // very pale pink
    case 'w': return 0xFFFFFF; // white
    case 'o': return 0xFCE6BA; // dreamsicle
    case 'p': return 0xFFDFF1; // pink
    case 'b': return 0x000000; // black
    case 'q': return 0x0C60A4; // dark blue
    case 'e': return 0x19B9FF; // medium blue
    case 'r': return 0x6FD357; // pale green
    case 't': return 0x2F830D; // medium green
    case 'a': return 0x515151; // dark grey
    case 's': return 0x9E9E9E; // medium grey
    case 'c': return 0x50FFFF; // vibrant cyan
    default: return std::nullopt;
    }
}

/// Decodes the UTF-8 codepoint starting at `pos`. Returns the codepoint and
/// its byte length, or `std::nullopt` when the bytes there are not valid
/// UTF-8 (truncated, overlong, a surrogate, or past U+10FFFF). The caller
/// treats a failure as one opaque byte, never as a reason to stop.
std::optional<std::pair<std::uint32_t, std::size_t>> decodeUtf8(std::string_view text, std::size_t pos) {
    const auto byteAt = [&](std::size_t i) -> std::uint32_t {
        return static_cast<unsigned char>(text[i]);
    };
    const std::uint32_t first = byteAt(pos);
    if (first < 0x80) return std::pair{first, std::size_t{1}};

    std::size_t len = 0;
    std::uint32_t cp = 0;
    std::uint32_t minCp = 0;
    if ((first & 0xE0) == 0xC0) { len = 2; cp = first & 0x1F; minCp = 0x80; }
    else if ((first & 0xF0) == 0xE0) { len = 3; cp = first & 0x0F; minCp = 0x800; }
    else if ((first & 0xF8) == 0xF0) { len = 4; cp = first & 0x07; minCp = 0x10000; }
    else return std::nullopt;

    if (pos + len > text.size()) return std::nullopt;
    for (std::size_t k = 1; k < len; ++k) {
        const std::uint32_t cont = byteAt(pos + k);
        if ((cont & 0xC0) != 0x80) return std::nullopt;
        cp = (cp << 6) | (cont & 0x3F);
    }
    if (cp < minCp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return std::nullopt;
    return std::pair{cp, len};
}

} // namespace

std::optional<std::uint32_t> colorCodeRgb(char code) { return lookup(code); }

std::string_view colorCodeAlphabet() { return "0123456789!@#$^&wopbqertasc"; }

std::vector<ColorRun> colorRuns(std::string_view text) {
    std::vector<ColorRun> runs;
    runs.push_back(ColorRun{});

    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c != '`') {
            runs.back().text.push_back(c);
            continue;
        }

        // A backtick with nothing after it is a literal backtick, which is what
        // the game does with a trailing one rather than dropping it.
        if (i + 1 >= text.size()) {
            runs.back().text.push_back(c);
            continue;
        }

        const char code = text[i + 1];
        if (code == '`') {
            // A doubled backtick closes the colour: everything after it is
            // uncoloured until a new `` `x `` code. The wire sends it at the
            // end of every coloured span (`` `wADAS`` ``, `` `w1 Dirt Seed``. ``),
            // so rendering it as a literal backtick is the stray "`" the log
            // shows after a word or a number. Only this — a backtick before an
            // unknown character stays literal below, so player text like
            // "`Trade" or "`xxx`" is untouched.
            if (runs.back().colored) {
                if (runs.back().text.empty()) {
                    // A code immediately closed: reuse the still-empty run
                    // instead of emitting a zero-length coloured one.
                    runs.back().colored = false;
                    runs.back().rgb = 0;
                } else {
                    runs.push_back(ColorRun{});
                }
            }
            // Already uncoloured (plain text, or a second `` in a row): both
            // backticks are markup, not text.
            ++i;
            continue;
        }

        if (const std::optional<std::uint32_t> rgb = lookup(code); rgb.has_value()) {
            if (runs.back().text.empty() && !runs.back().colored) {
                // The string opened with a code, or a code directly follows
                // another: reuse the still-empty run instead of emitting a
                // zero-length one.
                runs.back().colored = true;
                runs.back().rgb = *rgb;
            } else {
                ColorRun run;
                run.colored = true;
                run.rgb = *rgb;
                runs.push_back(std::move(run));
            }
            ++i;
            continue;
        }

        // Not a code this build knows: the backtick is text, and the character
        // after it gets its own chance to be a code on the next round.
        runs.back().text.push_back(c);
    }

    return runs;
}

std::string colorStripped(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const ColorRun& run : colorRuns(text)) {
        out += run.text;
    }
    return out;
}

bool isEmojiCodepoint(std::uint32_t codepoint) {
    if (codepoint >= 0x1F000 && codepoint <= 0x1FAFF) return true;
    if (codepoint >= 0x2600 && codepoint <= 0x27BF) return true;
    if (codepoint >= 0x2300 && codepoint <= 0x23FF) return true;
    if (codepoint >= 0x2B00 && codepoint <= 0x2BFF) return true;
    switch (codepoint) {
    case 0x00A9: case 0x00AE: // (c), (r)
    case 0x203C: case 0x2049: case 0x2122: case 0x2139:
    case 0x2194: case 0x2195: case 0x2196: case 0x2197: case 0x2198: case 0x2199:
    case 0x21A9: case 0x21AA: case 0x24C2: case 0x3030: case 0x303D:
    case 0x3297: case 0x3299:
    case 0x200D: case 0xFE0F: case 0x20E3: // ZWJ, VS16, keycap combiner
        return true;
    default:
        return false;
    }
}

std::vector<EmojiToken> splitEmojiTokens(std::string_view text) {
    std::vector<EmojiToken> tokens;
    std::size_t runStart = 0; // start of the pending ordinary-text run
    std::size_t i = 0;
    const auto flushRun = [&](std::size_t end) {
        if (end > runStart) tokens.push_back(EmojiToken{text.substr(runStart, end - runStart), false, 0});
    };
    while (i < text.size()) {
        const std::optional<std::pair<std::uint32_t, std::size_t>> decoded = decodeUtf8(text, i);
        if (decoded.has_value() && isEmojiCodepoint(decoded->first)) {
            flushRun(i);
            tokens.push_back(EmojiToken{text.substr(i, decoded->second), true, decoded->first});
            i += decoded->second;
            runStart = i;
            continue;
        }
        // Ordinary character, or a byte that is not valid UTF-8: keep it in
        // the text run and move on by one codepoint (or one byte on failure).
        i += decoded.has_value() ? decoded->second : std::size_t{1};
    }
    flushRun(text.size());
    return tokens;
}

} // namespace zephyr::game
