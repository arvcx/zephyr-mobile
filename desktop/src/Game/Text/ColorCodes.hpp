#pragma once

// Growtopia's own text colour codes, and the splitter that turns a string that
// carries them into drawable runs.
//
// The game writes colour into chat, console messages, item names and world
// names as a backtick followed by one character, ended by a doubled backtick:
// `` `4Sorry, this account is currently banned ``. The palette is the client's, not ours — these are the
// exact 27 codes the game ships, with the RGB the client uses. Do not "improve"
// a value here; a colour that disagrees with the game is a lie told in 8-bit.
//
// Typography, not protocol: nothing on the wire changes, so this lives in the
// engine rather than the UI (the scripting layer and any future renderer want
// the same table) and knows nothing about ImGui.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zephyr::game {

/// One stretch of text in one colour.
struct ColorRun {
    /// The characters, with the codes themselves removed.
    std::string text;
    /// `0xRRGGBB`, meaningful only when `colored` is true.
    std::uint32_t rgb = 0;
    /// False for text no code introduced. A caller draws those in its own
    /// colour, which is what keeps a warning line yellow and a packet line
    /// neutral instead of forcing the palette everywhere.
    bool colored = false;
};

/// The colour the code `code` selects, or `std::nullopt` when `code` is not a
/// colour code at all.
[[nodiscard]] std::optional<std::uint32_t> colorCodeRgb(char code);

/// The palette, for tests and for anything that wants to offer the colours a
/// user can type. Ordered by code, not by colour.
[[nodiscard]] std::string_view colorCodeAlphabet();

/// Splits `text` on colour codes.
///
/// A backtick followed by a palette character starts a new run and is not part
/// of any run's text. A doubled backtick ends the colour: the text after it
/// is uncoloured until the next code. A backtick followed by anything else
/// (or by nothing at all) is literal too — the game's renderer only
/// consumes codes it knows, so swallowing an unknown one would eat a character
/// the player typed.
///
/// Always returns at least one run. A run's text can be empty when `text`
/// starts with a code or when two codes are adjacent, so a painter skips an
/// empty run rather than assuming every one has characters.
[[nodiscard]] std::vector<ColorRun> colorRuns(std::string_view text);

/// `text` with every colour code removed: exactly the characters a painter
/// draws, and therefore what a search box or a copy button has to match. A
/// filter that ran on the raw string would fail on any phrase that spans a code
/// — `` `4Sorry, `9this `` shows as `Sorry, this`, which `find` cannot see.
[[nodiscard]] std::string colorStripped(std::string_view text);

// --- Emoji / growmoji codepoints ---------------------------------------
//
// The wire carries emoji as ordinary UTF-8 codepoints in the text itself;
// there is no placeholder, token, or colour code for them. A painter that
// wants to draw one inline (a sprite, an image) instead of a font glyph
// therefore has to spot them itself. These two helpers are that spotter.
// They do not touch the colour layer above: run `colorStripped` /
// `colorRuns` first, then split the plain text if inline drawing matters.

/// True when `codepoint` lies in a Unicode emoji block. Block-based on
/// purpose, not the exact Emoji_Presentation table: that table is hundreds
/// of ranges and vendors a second copy of someone else's data for a painter
/// heuristic. The blocks below cover the pictographs a chat line actually
/// carries (1F000-1FAFF, 2600-27BF, 2300-23FF, 2B00-2BFF, plus the
/// singletons the emoji list names: (c), (r), arrows, stars, keycap parts).
/// ZWJ (U+200D), VS16 (U+FE0F) and the keycap combiner (U+20E3) count too,
/// so a sequence is never cut in half by a lone continuation codepoint.
[[nodiscard]] bool isEmojiCodepoint(std::uint32_t codepoint);

/// One piece of `splitEmojiTokens` output.
struct EmojiToken {
    /// The bytes of this piece, a view into the input string.
    std::string_view text;
    /// True when this piece is exactly one emoji codepoint.
    bool emoji = false;
    /// That codepoint. Meaningful only when `emoji` is true.
    std::uint32_t codepoint = 0;
};

/// Splits plain `text` (already colour-stripped) into alternating runs of
/// ordinary text and single emoji codepoints, so a painter can draw emoji
/// tokens inline and text tokens as text. Every emoji codepoint is its own
/// token; consecutive ordinary characters (including invalid UTF-8 bytes,
/// kept as single bytes) stay merged. Empty input yields an empty vector.
/// A multi-codepoint sequence (ZWJ family, keycap, skin-tone modifier)
/// arrives as one token per codepoint, not one joined token: grouping a
/// sequence into a single picture is the painter's call, not the tokenizer's.
[[nodiscard]] std::vector<EmojiToken> splitEmojiTokens(std::string_view text);

} // namespace zephyr::game
