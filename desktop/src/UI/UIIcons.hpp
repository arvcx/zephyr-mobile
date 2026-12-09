#pragma once

// Icon glyphs, merged into the UI font from Font Awesome 7 Free Solid
// (`assets/fonts/Font Awesome 7 Free-Solid-900.otf`).
//
// The set is deliberately small and geometric. A toolbar icon exists to name a
// verb faster than its label can be read; a themed mascot (robot, gem, crown,
// sparkles) names nothing and only adds noise, which is why none of those are
// here. Every glyph is a private-use codepoint merged into the UI face, so it
// renders at the same weight and baseline as the label beside it.
//
// Every constant was read out of the font's own CFF charset and cmap
// (glyph name -> codepoint), never copied from Font Awesome 6 notes: FA7 moved
// several icons off their FA6 codepoints (gear U+2699, play U+25B6, stop U+23F9,
// power-off U+23FB, check U+2713, xmark U+00D7, map U+F278). A stale constant
// renders as a blank box rather than failing to compile, so `UITests` pins that
// every constant here is one codepoint AND present in the range table below.

#include <imgui.h>

namespace zephyr::ui::icon {

inline constexpr char Bots[] = "\xEF\x86\xB2";  // cube U+F1B2
inline constexpr char User[] = "\xEF\x8A\xBD";  // circle-user U+F2BD
inline constexpr char UserGroup[] = "\xEF\x83\x80";  // users U+F0C0
inline constexpr char List[] = "\xEF\x80\x8B";  // table-list U+F00B
inline constexpr char ListCheck[] = "\xEF\x82\xAE";  // list-check U+F0AE
inline constexpr char Console[] = "\xEF\x84\xA0";  // terminal U+F120
inline constexpr char Executor[] = "\xEF\x84\xA1";  // code U+F121
inline constexpr char Proxy[] = "\xEF\x82\xAC";  // globe U+F0AC
inline constexpr char Switch[] = "\xEF\x8D\xA2";  // right-left U+F362
inline constexpr char Database[] = "\xEF\x87\x80";  // database U+F1C0
inline constexpr char World[] = "\xEF\x89\xB8";  // map U+F278
inline constexpr char Settings[] = "\xE2\x9A\x99";  // gear U+2699
inline constexpr char Run[] = "\xE2\x96\xB6";  // play U+25B6
inline constexpr char RunCircle[] = "\xEF\x80\x9D";  // circle-play U+F01D
inline constexpr char Stop[] = "\xE2\x8F\xB9";  // stop U+23F9
inline constexpr char StopCircle[] = "\xEF\x8A\x8D";  // circle-stop U+F28D
inline constexpr char Save[] = "\xEF\x83\x87";  // floppy-disk U+F0C7
inline constexpr char New[] = "\xEF\x83\xB6";  // file-lines U+F0F6
inline constexpr char Delete[] = "\xEF\x87\xB8";  // trash U+F1F8
inline constexpr char Warning[] = "\xE2\x9A\xA0";  // triangle-exclamation U+26A0
inline constexpr char Info[] = "\xEF\x81\x9A";  // circle-info U+F05A
inline constexpr char Error[] = "\xEF\x81\x97";  // circle-xmark U+F057
inline constexpr char Ok[] = "\xEF\x81\x98";  // circle-check U+F058
inline constexpr char Shield[] = "\xEF\x8F\xAD";  // shield-halved U+F3ED
inline constexpr char ViewError[] = "\xEF\x80\x82";  // magnifying-glass U+F002
inline constexpr char Refresh[] = "\xEF\x80\xA1";  // arrows-rotate U+F021
inline constexpr char Chart[] = "\xEF\x88\x81";  // chart-line U+F201
inline constexpr char Wrench[] = "\xEF\x82\xAD";  // wrench U+F0AD
inline constexpr char Copy[] = "\xEF\x83\x85";  // copy U+F0C5
inline constexpr char Clock[] = "\xEF\x80\x97";  // clock U+F017
inline constexpr char CaretDown[] = "\xEF\x83\x97";  // caret-down U+F0D7
inline constexpr char CaretUp[] = "\xEF\x83\x98";  // caret-up U+F0D8
inline constexpr char Spinner[] = "\xEF\x84\x90";  // spinner U+F110
inline constexpr char Layers[] = "\xEF\x97\xBD";  // layer-group U+F5FD
inline constexpr char SignOut[] = "\xEF\x82\x8B";  // arrow-right-from-bracket U+F08B
inline constexpr char WindowMinimize[] = "\xEF\x8B\x91";  // window-minimize U+F2D1
inline constexpr char WindowMaximize[] = "\xEF\x8B\x90";  // window-maximize U+F2D0
inline constexpr char WindowRestore[] = "\xEF\x8B\x92";  // window-restore U+F2D2
inline constexpr char CircleDot[] = "\xE2\x97\x8F";  // circle U+25CF

/// Glyph ranges every icon above needs.
const ImWchar* glyphRanges();

/// "icon + label" helper. The result is written into a per-call rotating
/// buffer, so it is only valid until the next eight calls (never store it).
const char* label(const char* glyph, const char* text);

/// Draws "icon + label" with a gap between them.
void text(const char* glyph, const char* text);

/// Same as text() but centres the pair on the current cursor line.
} // namespace zephyr::ui::icon
