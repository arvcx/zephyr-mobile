#include "UI/Render/BrandLogo.hpp"

#include <d3d11.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <vector>

#include <windows.h>

#pragma comment(lib, "windowscodecs.lib")

namespace zephyr::ui {

namespace {

/// Reads `resourceName` (RT_RCDATA) out of the module and decodes it as a PNG
/// into premultiplied-ish RGBA bytes (WIC 32bppRGBA, which matches the
/// DXGI_FORMAT_R8G8B8A8_UNORM texture below).
bool decodeLogoResource(const wchar_t* resourceName, std::vector<uint8_t>& outRgba,
                        int& outWidth, int& outHeight) {
    HMODULE module = GetModuleHandleW(nullptr);
    if (module == nullptr) {
        return false;
    }
    HRSRC found = FindResourceW(module, resourceName, RT_RCDATA);
    if (found == nullptr) {
        return false;
    }
    HGLOBAL loaded = LoadResource(module, found);
    if (loaded == nullptr) {
        return false;
    }
    const void* data = LockResource(loaded);
    const DWORD bytes = SizeofResource(module, found);
    if (data == nullptr || bytes == 0) {
        return false;
    }

    // COM is best-effort here: WIC only needs it initialised once, and the
    // host may already have done that (WebView2, license service, …). A failed
    // CoInitializeEx does not fail the load as long as COM is already live.
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory)))) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream))) {
        return false;
    }
    if (FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<void*>(data)), bytes))) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr,
                                                WICDecodeMetadataCacheOnDemand,
                                                &decoder))) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) {
        return false;
    }

    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (w == 0 || h == 0) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter))) {
        return false;
    }
    if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0f,
                                     WICBitmapPaletteTypeCustom))) {
        return false;
    }

    const UINT stride = w * 4u;
    outRgba.resize(static_cast<size_t>(stride) * static_cast<size_t>(h));
    if (FAILED(converter->CopyPixels(nullptr, stride,
                                     static_cast<UINT>(outRgba.size()),
                                     outRgba.data()))) {
        return false;
    }

    outWidth = static_cast<int>(w);
    outHeight = static_cast<int>(h);
    return true;
}

} // namespace

BrandLogo::~BrandLogo() { release(); }

void BrandLogo::release() {
    if (texture_ != nullptr) {
        texture_->Release();
        texture_ = nullptr;
    }
    device_ = nullptr;
    width_ = 0;
    height_ = 0;
}

bool BrandLogo::init(ID3D11Device* device, const wchar_t* resourceName) {
    release();
    if (device == nullptr) {
        return false;
    }
    device_ = device;

    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (!decodeLogoResource(resourceName, rgba, w, h) || rgba.empty()) {
        device_ = nullptr;
        return false;
    }

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = static_cast<UINT>(w);
    desc.Height = static_cast<UINT>(h);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    const UINT stride = static_cast<UINT>(w) * 4u;
    D3D11_SUBRESOURCE_DATA initial = {};
    initial.pSysMem = rgba.data();
    initial.SysMemPitch = stride;

    ID3D11Texture2D* tex = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, &initial, &tex)) || tex == nullptr) {
        device_ = nullptr;
        return false;
    }

    ID3D11ShaderResourceView* view = nullptr;
    if (FAILED(device->CreateShaderResourceView(tex, nullptr, &view))) {
        tex->Release();
        device_ = nullptr;
        return false;
    }
    tex->Release();

    texture_ = view;
    width_ = w;
    height_ = h;
    return true;
}

} // namespace zephyr::ui
