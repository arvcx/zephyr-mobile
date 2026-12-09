#pragma once

// The Zephyr product mark drawn in the top navigation bar's brand box.
//
// The logo PNG is loaded through Windows Imaging Component (WIC) and uploaded
// as a D3D11 shader resource view, so ImGui can draw it with AddImage(). It is
// owned by UIManager and released before the D3D11 device goes down, exactly
// like the atlas cache.
//
// The PNG is compiled into the executable (see vs\Zephyr.rc) so a lone
// Zephyr.exe still shows the mark; it is the same artwork as Zephyr.ico.

#include <imgui.h>

#include <cstdint>
#include <string>

struct ID3D11Device;
struct ID3D11ShaderResourceView;

namespace zephyr::ui {

class BrandLogo {
public:
    BrandLogo() = default;
    ~BrandLogo();

    BrandLogo(const BrandLogo&) = delete;
    BrandLogo& operator=(const BrandLogo&) = delete;

    // Loads the compiled-in logo resource `resourceName` and uploads it to
    // `device`. Safe to call again: the old view is released first. Returns
    // false when the resource cannot be read or the texture cannot be created;
    // the brand then falls back to the glyph.
    bool init(ID3D11Device* device, const wchar_t* resourceName);
    void release();

    [[nodiscard]] bool ready() const noexcept { return texture_ != nullptr; }
    [[nodiscard]] ImTextureID texture() const noexcept {
        return static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(texture_));
    }
    [[nodiscard]] ImVec2 size() const noexcept {
        return ImVec2(static_cast<float>(width_), static_cast<float>(height_));
    }

private:
    ID3D11Device* device_ = nullptr;
    ID3D11ShaderResourceView* texture_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

} // namespace zephyr::ui
