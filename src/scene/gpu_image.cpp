#include "gpu_image.h"

#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "log.h"

using Microsoft::WRL::ComPtr;
extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace nsb {

std::atomic<uint64_t> gpuImages, budgetFallbacks, createFallbacks;

namespace {

const wchar_t* cacheIniPath() {
    static const auto ini = [] {
        std::wstring path(32768, L'\0');
        DWORD length = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), path.data(), DWORD(path.size()));
        if (!length || length >= path.size()) return std::filesystem::path{};
        std::filesystem::path file(path.substr(0, length));
        file.replace_extension(L".ini");
        return file;
    }();
    return ini.empty() ? nullptr : ini.c_str();
}

std::optional<uint64_t> cacheLimitBytes(const wchar_t* iniPath) {
    wchar_t value[64]{};
    constexpr DWORD capacity = _countof(value);
    if (!iniPath) return std::nullopt;
    const DWORD length = GetPrivateProfileStringW(L"Cache", L"LimitMB", L"auto", value, capacity, iniPath);
    if (length && length < capacity - 1) {
        if (_wcsicmp(value, L"auto") == 0) return std::nullopt;
        std::wstring_view text(value, length);
        if (text.find_first_not_of(L"0123456789") == text.npos) {
            uint64_t mb = std::wcstoull(value, nullptr, 10);
            if (mb <= UINT32_MAX) return mb << 20;
        }
    }
    log(L"NestedSceneBoost: GPU画像の上限指定が無効なため自動設定を使用します");
    return std::nullopt;
}

std::mutex& issuedMutex() {
    static auto* m = new std::mutex;
    return *m;
}

std::unordered_set<const void*>& issued() {
    static auto* s = new std::unordered_set<const void*>;
    return *s;
}

std::mutex settingsMutex;
uint64_t automaticLimit = 0;
Budget* activeBudget = nullptr;

std::optional<uint64_t>& chosenLimit() {
    static auto limit = cacheLimitBytes(cacheIniPath());
    return limit;
}

// Render targets that scenes have given up, for the next scene of that size. One of each kind, the oldest first.
struct Spare {
    ComPtr<ID3D11Texture2D> texture;
    D3D11_TEXTURE2D_DESC desc;
    uint64_t bytes;
};
constexpr size_t mostSpares = 4;

std::vector<Spare>& spares() {
    static auto* all = new std::vector<Spare>;
    return *all;
}

std::vector<Spare>::iterator spareLike(const D3D11_TEXTURE2D_DESC& desc) {
    return std::find_if(spares().begin(), spares().end(), [&](const Spare& s) { return !memcmp(&s.desc, &desc, sizeof desc); });
}

// Returns its texture.
ComPtr<ID3D11Texture2D> takeSpare(std::vector<Spare>::iterator at) {
    activeBudget->give(at->bytes);
    auto texture = std::move(at->texture);
    spares().erase(at);
    return texture;
}

void applyLimit() {
    auto limit = chosenLimit().value_or(automaticLimit);
    while (!spares().empty()) takeSpare(spares().begin());
    activeBudget->setLimit(limit);
    log(L"NestedSceneBoost: GPU 画像の上限 %llu MiB", (unsigned long long)(limit >> 20));
}

Budget& budgetFor(ID3D11Device* dev) {
    static Budget* budget = [dev] {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)))
            adapter->GetDesc(&desc);
        std::lock_guard lock(settingsMutex);
        automaticLimit = desc.DedicatedVideoMemory / 4;
        activeBudget = new Budget(0);
        applyLimit();
        return activeBudget;
    }();
    return *budget;
}

uint32_t bytesPerPixel(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_SNORM: return 8;
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM: return 4;
        case DXGI_FORMAT_YUY2: return 2;
        default: return 0;
    }
}

std::shared_ptr<void> fallback(std::atomic<uint64_t>& count, const wchar_t* why) {
    if (count++ == 0) log(L"NestedSceneBoost: %ls。このフレームは元の読み戻しに任せます", why);
    return {};
}

template <class T>
void put(GpuImage* g, int32_t offset, T v) {
    memcpy(g->head + offset, &v, sizeof v);
}

}

std::optional<uint64_t> cacheLimit() {
    std::lock_guard lock(settingsMutex);
    return chosenLimit();
}

bool saveCacheLimit(std::optional<unsigned> mib) {
    auto value = mib ? std::to_wstring(*mib) : L"auto";
    std::lock_guard lock(settingsMutex);
    chosenLimit() = mib ? std::optional(uint64_t(*mib) << 20) : std::nullopt;
    if (activeBudget) applyLimit();
    auto path = cacheIniPath();
    return path && WritePrivateProfileStringW(L"Cache", L"LimitMB", value.c_str(), path);
}

std::atomic<uint64_t> transferred, returned;
Sharing sharing;

std::shared_ptr<void> makeGpuImage(ID3D11Texture2D* source, const Found& f, ID3D11Texture2D** finished) {
    D3D11_TEXTURE2D_DESC d;
    source->GetDesc(&d);
    const uint32_t bpp = bytesPerPixel(d.Format), pitch = (d.Width * bpp + 31) & ~31u;
    const uint64_t bytes = uint64_t(pitch) * d.Height;
    ComPtr<ID3D11Device> dev;
    source->GetDevice(&dev);
    Budget& budget = budgetFor(dev.Get());
    if (!bpp || d.MipLevels != 1 || d.ArraySize != 1 || d.SampleDesc.Count != 1)
        return fallback(createFallbacks, L"GPU 画像にできない形式のテクスチャです");
    bool take = finished && *finished == source && d.Usage == D3D11_USAGE_DEFAULT && !d.CPUAccessFlags && !d.MiscFlags;
    ComPtr<ID3D11Texture2D> previous;
    {
        std::lock_guard lock(settingsMutex);
        if (take)
            if (const auto same = spareLike(d); same != spares().end()) previous = takeSpare(same);
        while (!budget.take(bytes)) {
            if (spares().empty()) return fallback(budgetFallbacks, L"GPU 画像の合計が上限に達しました");
            takeSpare(spares().begin());
        }
    }
    if (previous) {
        ComPtr<ID3D11Device> previousDevice;
        previous->GetDevice(&previousDevice);
        if (previousDevice.Get() != dev.Get()) previous.Reset();
    }
    ComPtr<ID3D11Texture2D> tex;
    if (!take) {
        D3D11_TEXTURE2D_DESC t = d;
        t.Usage = D3D11_USAGE_DEFAULT;
        t.BindFlags = t.CPUAccessFlags = t.MiscFlags = 0;
        if (FAILED(dev->CreateTexture2D(&t, nullptr, &tex))) {
            budget.give(bytes);
            return fallback(createFallbacks, L"GPU 画像のテクスチャを作れません");
        }
        ComPtr<ID3D11DeviceContext> ctx;
        dev->GetImmediateContext(&ctx);
        ctx->CopyResource(tex.Get(), source);
    }

    auto* g = new GpuImage{};
    put<uint32_t>(g, f.imageWidth, d.Width);
    put<uint32_t>(g, f.imageHeight, d.Height);
    put<uint32_t>(g, f.imagePitch, pitch);
    put<uint32_t>(g, f.imageFormat, d.Format);
    put<void*>(g, f.imagePixels, nullptr);
    put<uint32_t>(g, f.imageSize, uint32_t(bytes));
    g->texture = tex.Detach();
    g->bytes = bytes;
    ++gpuImages;
    {
        std::lock_guard l(issuedMutex());
        issued().insert(g);
    }
    auto image = std::shared_ptr<void>(g, [b = &budget, take](void* p) {
        auto* g = static_cast<GpuImage*>(p);
        {
            std::lock_guard l(issuedMutex());
            issued().erase(g);
        }
        {
            std::lock_guard lock(settingsMutex);
            b->give(g->bytes);
            // An object may still show it. Then the last one of them hands it back to the host.
            const bool shared = g->texture && sharing.leave && sharing.leave(g->texture);
            D3D11_TEXTURE2D_DESC desc;
            if (take && g->texture && !shared && (g->texture->GetDesc(&desc), spareLike(desc) == spares().end())) {
                if (spares().size() == mostSpares) takeSpare(spares().begin());
                if (b->take(g->bytes)) {
                    spares().push_back({{}, desc, g->bytes});
                    spares().back().texture.Attach(std::exchange(g->texture, nullptr));
                }
            }
        }
        if (g->texture) g->texture->Release();
        delete g;
    });
    if (take) {
        g->texture = source;
        *finished = previous.Detach();
        if (*finished) ++returned;
        ++transferred;
    }
    return image;
}

bool isGpuImage(const void* image) {
    std::lock_guard l(issuedMutex());
    return issued().contains(image);
}

}
