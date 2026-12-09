#include "UI/Render/EmbeddedAtlases.hpp"
#include "Game/Render/SpriteAtlas.hpp"

#include <array>
#include <cwchar>
#include <string_view>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace zephyr::ui {

namespace {

constexpr std::string_view kFilePrefix = "tiles_page";
constexpr std::string_view kFileSuffix = ".rttex";

struct NamedAtlas {
    std::string_view file;
    const wchar_t* resource;
};

constexpr NamedAtlas kNamedAtlases[] = {
    {game::kSeedAtlas, L"ATLAS_SEED"},
    {"player_head.rttex", L"ATLAS_PLAYER_HEAD"},
    {"player_face.rttex", L"ATLAS_PLAYER_FACE"},
    {"player_arm.rttex", L"ATLAS_PLAYER_ARM"},
    {"player_puncharm.rttex", L"ATLAS_PLAYER_PUNCHARM"},
};

const wchar_t* namedResource(std::string_view file) {
    for (const auto& atlas : kNamedAtlases) {
        if (file == atlas.file) return atlas.resource;
    }
    return nullptr;
}

/// The page number `name` refers to, or 0 when it is not "tiles_pageN.rttex"
/// with N inside the embedded range. A leading zero, a sign, a stray character or
/// a path separator all take the not-embedded branch, so the only names that ever
/// reach a resource lookup are the eighteen real ones.
int embeddedPageNumber(std::string_view name) {
    if (name.size() <= kFilePrefix.size() + kFileSuffix.size()) {
        return 0;
    }
    if (name.substr(0, kFilePrefix.size()) != kFilePrefix) {
        return 0;
    }
    if (name.substr(name.size() - kFileSuffix.size()) != kFileSuffix) {
        return 0;
    }
    const std::string_view digits =
        name.substr(kFilePrefix.size(), name.size() - kFilePrefix.size() - kFileSuffix.size());
    if (digits.size() > 2 || (digits.size() > 1 && digits.front() == '0')) {
        return 0;
    }
    int value = 0;
    for (const char c : digits) {
        if (c < '0' || c > '9') {
            return 0;
        }
        value = value * 10 + (c - '0');
    }
    if (value < kEmbeddedTilePageFirst || value > kEmbeddedTilePageLast) {
        return 0;
    }
    return value;
}

#if defined(_WIN32)
/// Borrows the bytes of an RCDATA resource from the running module. The same
/// shape UIFonts.cpp uses for the fonts; kept file-local so the two readers can
/// differ without one becoming the other's contract.
bool lookupResource(const wchar_t* name, const void** data, size_t* size) {
    const HMODULE module = GetModuleHandleW(nullptr);
    const HRSRC found = FindResourceW(module, name, RT_RCDATA);
    if (found == nullptr) {
        return false;
    }
    const HGLOBAL loaded = LoadResource(module, found);
    if (loaded == nullptr) {
        return false;
    }
    const void* locked = LockResource(loaded);
    const DWORD bytes = SizeofResource(module, found);
    if (locked == nullptr || bytes == 0) {
        return false;
    }
    *data = locked;
    *size = static_cast<size_t>(bytes);
    return true;
}
#endif

} // namespace

bool isEmbeddedAtlas(const std::string& name) {
    return namedResource(name) != nullptr || embeddedPageNumber(name) != 0;
}

size_t embeddedAtlasCount() noexcept {
#if defined(_WIN32)
    // The resources exist because vs\ZephyrAtlases.rc is compiled into the
    // module. On any other platform there is no .rc and no FindResource, so the
    // honest answer is none -- claiming eighteen would make the pages that
    // report this state lie.
    return static_cast<size_t>(kEmbeddedTilePageLast - kEmbeddedTilePageFirst + 1) +
           std::size(kNamedAtlases);
#else
    return 0;
#endif
}

bool loadEmbeddedAtlas(const std::string& name, std::span<const uint8_t>& out) {
#if defined(_WIN32)
    const int page = embeddedPageNumber(name);
    const wchar_t* resource = namedResource(name);
    if (page == 0 && resource == nullptr) {
        return false;
    }
    // The casing here and in ZephyrAtlases.rc has to agree; PE resource names
    // are matched case-insensitively but keeping them identical stops a rename in
    // one file from looking correct while the other silently misses.
    std::array<wchar_t, 32> resourceName{};
    if (resource == nullptr) {
        std::swprintf(resourceName.data(), resourceName.size(), L"ATLAS_TILES_PAGE%d", page);
        resource = resourceName.data();
    }
    const void* data = nullptr;
    size_t bytes = 0;
    if (!lookupResource(resource, &data, &bytes)) {
        return false;
    }
    out = std::span<const uint8_t>(static_cast<const uint8_t*>(data), bytes);
    return true;
#else
    (void)name;
    (void)out;
    return false;
#endif
}

} // namespace zephyr::ui
