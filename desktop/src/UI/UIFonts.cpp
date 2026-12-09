#include "UI/UIFonts.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "UI/UIIcons.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace zephyr::ui {

namespace {

FontMetrics g_metrics{};
std::vector<std::string> g_roots{};
std::string g_resolved{};
bool g_icons = false;

ImFont* g_ui = nullptr;
ImFont* g_bold = nullptr;
ImFont* g_title = nullptr;
ImFont* g_mono = nullptr;

std::string directoryOf(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    if (slash == std::string::npos) {
        return ".";
    }
    return path.substr(0, slash);
}

std::string executablePath() {
    char buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
    return std::string(buffer, length);
}

bool fileExists(const std::string& path) {
    std::FILE* handle = std::fopen(path.c_str(), "rb");
    if (handle == nullptr) {
        return false;
    }
    std::fclose(handle);
    return true;
}

ImFontConfig faceConfig() {
    ImFontConfig config;
    config.OversampleH = static_cast<ImS8>(g_metrics.oversample);
    config.OversampleV = static_cast<ImS8>(g_metrics.oversample);
    config.PixelSnapH = true;
    return config;
}

/// Builds one ImFont: a base face followed by the icon glyphs merged into it.
/// Merging keeps an icon on the same face, weight and baseline as the label next
/// to it, instead of leaving ImGui to reach a separate font as a fallback.
ImFont* addFaceWithIcons(const std::string& basePath, const std::string& iconPath, float sizePx) {
    if (!fileExists(basePath)) {
        return nullptr;
    }
    ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
    ImFontConfig config = faceConfig();
    ImFont* font = atlas.AddFontFromFileTTF(basePath.c_str(), sizePx, &config, nullptr);
    if (font == nullptr) {
        return nullptr;
    }
    if (!iconPath.empty() && fileExists(iconPath)) {
        ImFontConfig icons = faceConfig();
        icons.MergeMode = true;
        atlas.AddFontFromFileTTF(iconPath.c_str(), sizePx, &icons, icon::glyphRanges());
        g_icons = true;
    }
    return font;
}

/// Borrows the bytes of an embedded RCDATA resource. The pointer lives in the
/// module's mapped image, so it is valid for the whole process and must never be
/// freed by the font atlas.
bool embeddedResource(const wchar_t* name, const void** data, int* size) {
    HMODULE module = GetModuleHandleW(nullptr);
    HRSRC found = FindResourceW(module, name, RT_RCDATA);
    if (found == nullptr) {
        return false;
    }
    HGLOBAL loaded = LoadResource(module, found);
    if (loaded == nullptr) {
        return false;
    }
    const void* locked = LockResource(loaded);
    const DWORD bytes = SizeofResource(module, found);
    if (locked == nullptr || bytes == 0) {
        return false;
    }
    *data = locked;
    *size = static_cast<int>(bytes);
    return true;
}

/// The in-memory twin of addFaceWithIcons. FontDataOwnedByAtlas is cleared so the
/// atlas only borrows the embedded bytes instead of trying to free them at the
/// next Clear().
ImFont* addFaceWithIconsMemory(const void* baseData, int baseSize, const void* iconData,
                               int iconSize, float sizePx) {
    if (baseData == nullptr || baseSize <= 0) {
        return nullptr;
    }
    ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
    ImFontConfig config = faceConfig();
    config.FontDataOwnedByAtlas = false;
    ImFont* font = atlas.AddFontFromMemoryTTF(const_cast<void*>(baseData), baseSize, sizePx,
                                              &config, nullptr);
    if (font == nullptr) {
        return nullptr;
    }
    if (iconData != nullptr && iconSize > 0) {
        ImFontConfig icons = faceConfig();
        icons.MergeMode = true;
        icons.FontDataOwnedByAtlas = false;
        atlas.AddFontFromMemoryTTF(const_cast<void*>(iconData), iconSize, sizePx, &icons,
                                   icon::glyphRanges());
        g_icons = true;
    }
    return font;
}

/// Builds the same four faces from resources compiled into the executable. This
/// is what makes a lonely Zephyr.exe show the real UI; the disk search above it
/// stays so a folder can still override the look during development.
bool loadEmbedded(float scale) {
    const void* regularData = nullptr;
    int regularBytes = 0;
    if (!embeddedResource(L"FONT_INTER_REGULAR", &regularData, &regularBytes)) {
        return false;
    }
    const void* boldData = nullptr;
    int boldBytes = 0;
    embeddedResource(L"FONT_INTER_SEMIBOLD", &boldData, &boldBytes);
    const void* monoData = nullptr;
    int monoBytes = 0;
    embeddedResource(L"FONT_CASCADIA_CODE", &monoData, &monoBytes);
    const void* iconData = nullptr;
    int iconBytes = 0;
    embeddedResource(L"FONT_FA_SOLID", &iconData, &iconBytes);

    const float uiSize = g_metrics.ui * scale;
    const float monoSize = g_metrics.mono * scale;
    const float titleSize = g_metrics.title * scale;

    ImFont* ui = addFaceWithIconsMemory(regularData, regularBytes, iconData, iconBytes, uiSize);
    if (ui == nullptr) {
        return false;
    }
    ImFont* bold = boldData != nullptr
                       ? addFaceWithIconsMemory(boldData, boldBytes, iconData, iconBytes, uiSize)
                       : nullptr;
    ImFont* mono = monoData != nullptr
                       ? addFaceWithIconsMemory(monoData, monoBytes, iconData, iconBytes, monoSize)
                       : nullptr;
    ImFont* title = addFaceWithIconsMemory(boldData != nullptr ? boldData : regularData,
                                           boldData != nullptr ? boldBytes : regularBytes, iconData,
                                           iconBytes, titleSize);

    g_ui = ui;
    g_bold = bold != nullptr ? bold : ui;
    g_title = title != nullptr ? title : g_bold;
    g_mono = mono != nullptr ? mono : ui;
    g_resolved = "<embedded>";
    return true;
}

void loadFrom(const std::string& directory, float scale) {
    const std::string uiPath = directory + "/Inter-Regular.ttf";
    const std::string boldPath = directory + "/Inter-SemiBold.ttf";
    const std::string monoPath = directory + "/CascadiaCode-Medium.ttf";
    // Font Awesome 7 Free Solid. The file name is the one shipped in
    // assets/fonts; the older fa-solid-900.ttf is Font Awesome 6 and its
    // codepoints differ, so it is only used when the 7 file is absent.
    std::string iconPath = directory + "/Font Awesome 7 Free-Solid-900.otf";
    if (!fileExists(iconPath)) {
        iconPath = directory + "/fa-solid-900.ttf";
    }

    if (!fileExists(uiPath)) {
        return;
    }

    const float uiSize = g_metrics.ui * scale;
    const float monoSize = g_metrics.mono * scale;
    const float titleSize = g_metrics.title * scale;

    ImFont* ui = addFaceWithIcons(uiPath, iconPath, uiSize);
    if (ui == nullptr) {
        return;
    }
    // Three independent faces, each carrying its own icon merge, so bold and
    // monospace text really are bold and monospace.
    ImFont* bold = addFaceWithIcons(boldPath, iconPath, uiSize);
    ImFont* mono = addFaceWithIcons(monoPath, iconPath, monoSize);
    // The display face: the semi-bold UI face at the title size. It falls back
    // to the regular UI face when no semi-bold file is present, which is the
    // same fallback bold uses.
    ImFont* title = addFaceWithIcons(fileExists(boldPath) ? boldPath : uiPath, iconPath, titleSize);

    g_ui = ui;
    g_bold = bold != nullptr ? bold : ui;
    g_title = title != nullptr ? title : g_bold;
    g_mono = mono != nullptr ? mono : ui;
    g_resolved = directory;
}

} // namespace

const FontMetrics& fontMetrics() { return g_metrics; }

void addFontSearchRoot(std::string root) {
    if (root.empty()) {
        return;
    }
    if (std::find(g_roots.begin(), g_roots.end(), root) == g_roots.end()) {
        g_roots.push_back(std::move(root));
    }
}


const std::string& resolvedFontDirectory() { return g_resolved; }


ImFont* uiFont() { return g_ui; }
ImFont* boldFont() { return g_bold; }
ImFont* titleFont() { return g_title; }
ImFont* monoFont() { return g_mono; }

void pushMono() {
    if (g_mono != nullptr) {
        ImGui::PushFont(g_mono);
    }
}
void popFont() { ImGui::PopFont(); }


bool loadFonts(const std::vector<std::string>& searchRoots, float scale) {
    for (const std::string& root : searchRoots) {
        addFontSearchRoot(root);
    }

    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    io.FontDefault = nullptr;

    g_ui = nullptr;
    g_bold = nullptr;
    g_title = nullptr;
    g_mono = nullptr;
    g_icons = false;
    g_resolved.clear();

    // Probe order: explicit roots, then the directory holding the binary, then
    // the process working directory.
    std::vector<std::string> candidates = g_roots;
    const std::string exe = executablePath();
    if (!exe.empty()) {
        const std::string exeDir = directoryOf(exe);
        candidates.push_back(exeDir + "/assets/fonts");
        candidates.push_back(exeDir + "/fonts");
    }
    candidates.push_back("assets/fonts");

    const float clamped = std::max(0.5f, std::min(4.0f, scale));

    for (const std::string& directory : candidates) {
        if (directory.empty()) {
            continue;
        }
        loadFrom(directory, clamped);
        if (g_ui != nullptr) {
            break;
        }
    }

    // No folder next to the binary: fall back to the fonts compiled into it, so
    // a single .exe still gets the real UI and icons.
    if (g_ui == nullptr) {
        loadEmbedded(clamped);
    }

    if (g_ui == nullptr) {
        // Last resort: the engine default face still gives a usable UI, it just
        // has no icons and no monospace face.
        io.Fonts->AddFontDefault();
        g_ui = ImGui::GetFont();
        g_bold = g_ui;
        g_title = g_ui;
        g_mono = g_ui;
        return false;
    }

    io.FontDefault = g_ui;
    return true;
}

} // namespace zephyr::ui
