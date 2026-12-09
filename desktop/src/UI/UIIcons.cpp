#include "UI/UIIcons.hpp"

namespace zephyr::ui::icon {

namespace {

// Exactly the codepoints declared in UIIcons.hpp, one run per glyph. Handing
// ImGui this list instead of the whole private use block keeps the merged atlas
// small. A constant added above without its range here draws nothing, silently;
// UITests checks the two agree.
const ImWchar kRanges[] = {
    0x23F9, 0x23F9,
    0x25B6, 0x25B6,
    0x25CF, 0x25CF,
    0x2699, 0x2699,
    0x26A0, 0x26A0,
    0xF002, 0xF002,
    0xF00B, 0xF00B,
    0xF017, 0xF017,
    0xF01D, 0xF01D,
    0xF021, 0xF021,
    0xF057, 0xF057,
    0xF058, 0xF058,
    0xF05A, 0xF05A,
    0xF08B, 0xF08B,
    0xF0AC, 0xF0AC,
    0xF0AD, 0xF0AD,
    0xF0AE, 0xF0AE,
    0xF0C0, 0xF0C0,
    0xF0C5, 0xF0C5,
    0xF0C7, 0xF0C7,
    0xF0D7, 0xF0D7,
    0xF0D8, 0xF0D8,
    0xF0F6, 0xF0F6,
    0xF110, 0xF110,
    0xF120, 0xF120,
    0xF121, 0xF121,
    0xF1B2, 0xF1B2,
    0xF1C0, 0xF1C0,
    0xF1F8, 0xF1F8,
    0xF201, 0xF201,
    0xF278, 0xF278,
    0xF28D, 0xF28D,
    0xF2BD, 0xF2BD,
    0xF2D0, 0xF2D0,
    0xF2D1, 0xF2D1,
    0xF2D2, 0xF2D2,
    0xF362, 0xF362,
    0xF3ED, 0xF3ED,
    0xF5FD, 0xF5FD,
    0,
};

} // namespace

const ImWchar* glyphRanges() { return kRanges; }

const char* label(const char* glyphChar, const char* text) {
    static thread_local char slots[8][128];
    static thread_local size_t next = 0;

    char* out = slots[next];
    next = (next + 1) % (sizeof(slots) / sizeof(slots[0]));

    size_t glyphLength = 0;
    while (glyphChar[glyphLength] != '\0') {
        ++glyphLength;
    }
    size_t textLength = 0;
    while (text[textLength] != '\0') {
        ++textLength;
    }
    // Glyphs are at most four UTF-8 bytes; clamping keeps a bad caller from
    // running off the buffer instead of trusting the lengths.
    if (glyphLength + 1 + textLength >= sizeof(slots[0])) {
        textLength = sizeof(slots[0]) - glyphLength - 2;
    }
    for (size_t i = 0; i < glyphLength; ++i) {
        out[i] = glyphChar[i];
    }
    out[glyphLength] = ' ';
    for (size_t i = 0; i < textLength; ++i) {
        out[glyphLength + 1 + i] = text[i];
    }
    out[glyphLength + 1 + textLength] = '\0';
    return out;
}


void text(const char* glyphChar, const char* text_) {
    ImGui::TextUnformatted(label(glyphChar, text_));
}



} // namespace zephyr::ui::icon
