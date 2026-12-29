#include "pictures.h"
#include "host.h"
#include "log.h"
#include "textures.h"
#include "lookup.h"
#include "scene.hooks.h"
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>
using Microsoft::WRL::ComPtr;
namespace buffers { // in pictures.cpp. Objects show the picture of a scene itself until something is about to write to it
bool share(ID3D11Texture2D*); // one user more, false if it must not be shared
bool leave(ID3D11Texture2D*); // one user less, true while there are others
}
std::optional<uint64_t> readLimit(const wchar_t* key) {
    wchar_t value[64]{};
    constexpr DWORD capacity = _countof(value);
    if (iniFile().empty()) return std::nullopt;
    const DWORD length = GetPrivateProfileStringW(L"Cache", key, L"auto", value, capacity, iniFile().c_str());
    if (length && length < capacity - 1) {
        if (_wcsicmp(value, L"auto") == 0) return std::nullopt;
        std::wstring_view text(value, length);
        if (text.find_first_not_of(L"0123456789") == text.npos) {
            uint64_t mb = std::wcstoull(value, nullptr, 10);
            if (mb <= UINT32_MAX) return mb << 20;
        }
    }
    host::log(L"%ls の指定が無効なため自動設定を使用します", key);
    return std::nullopt;
}
bool writeLimit(const wchar_t* key, std::optional<unsigned> mib) {
    return !iniFile().empty() && WritePrivateProfileStringW(L"Cache", key, mib ? std::to_wstring(*mib).c_str() : L"auto", iniFile().c_str());
}
// The picture of a nested scene stays on the GPU on its way into the host's cache and out of it again.
namespace scene {
struct FileImage {
    void (*release)(void*);
    void* instance;
    const void* buffer;
    int width, height, pitch, format;
};

namespace {

std::atomic<uint64_t> gpuImages, budgetFallbacks, createFallbacks, formatFallbacks, transferred, returned;

struct Budget { // under settingsMutex
    uint64_t limit = 0, used = 0;
    bool take(uint64_t bytes) {
        if (used > limit || bytes > limit - used) return false;
        used += bytes;
        return true;
    }
};

struct GpuImage {
    uint8_t head[136]; // a Picture of the host, which may have grown
    ID3D11Texture2D* texture;
    uint64_t bytes;
    pictures::Picture* picture() { return reinterpret_cast<pictures::Picture*>(head); }
    memories::Memory* memory() { return reinterpret_cast<memories::Memory*>(&picture()->data()); }
};

std::shared_mutex& issuedMutex() { // faster than std::mutex
    static auto* m = new std::shared_mutex;
    return *m;
}

std::unordered_set<const void*, preview::AddressHash>& issued() {
    static auto* s = new std::unordered_set<const void*, preview::AddressHash>;
    return *s;
}

std::shared_mutex settingsMutex;
uint64_t automaticLimit = 0;
Budget* activeBudget = nullptr;

std::optional<uint64_t>& chosenLimit() {
    static auto limit = readLimit(L"LimitMB");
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
    activeBudget->used -= at->bytes;
    auto texture = std::move(at->texture);
    spares().erase(at);
    return texture;
}

// After a texture was let go here instead of by the host. The views kept for it would hold it until the playback ends.
void released(uint64_t bytes) {
    if (preview::views.on) preview::views.released(bytes);
}

void dropSpare() {
    const auto bytes = spares().front().bytes;
    takeSpare(spares().begin()).Reset();
    released(bytes);
}

void applyLimit() {
    auto limit = chosenLimit().value_or(automaticLimit);
    while (!spares().empty()) dropSpare();
    activeBudget->limit = limit;
    host::log(L"GPU 画像の上限 %llu MiB", (unsigned long long)(limit >> 20));
}

Budget& budgetFor(ID3D11Device* dev) {
    static Budget* budget = [dev] {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIAdapter3> memory;
        DXGI_ADAPTER_DESC desc{};
        DXGI_QUERY_VIDEO_MEMORY_INFO info{}; // a GPU that is part of the CPU has little memory of its own, but Windows grants it more
        if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter))) {
            adapter->GetDesc(&desc);
            if (SUCCEEDED(adapter.As(&memory))) memory->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info);
        }
        std::lock_guard lock(settingsMutex);
        automaticLimit = std::max<uint64_t>(desc.DedicatedVideoMemory, info.Budget) / 4;
        activeBudget = new Budget;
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
    if (count++ == 0) host::log(L"%ls。このフレームは元の読み戻しに任せます", why);
    return {};
}

std::shared_ptr<void> makeGpuImage(ID3D11Texture2D* source, ID3D11Texture2D** finished) {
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
            dropSpare();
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
            std::lock_guard lock(settingsMutex);
            budget.used -= bytes;
            return fallback(createFallbacks, L"GPU 画像のテクスチャを作れません");
        }
        ComPtr<ID3D11DeviceContext> ctx;
        dev->GetImmediateContext(&ctx);
        ctx->CopyResource(tex.Get(), source);
    }

    auto* g = new GpuImage{};
    g->picture()->w() = d.Width;
    g->picture()->h() = d.Height;
    g->picture()->stride() = pitch;
    g->picture()->format() = d.Format;
    g->memory()->used() = uint32_t(bytes);
    g->texture = tex.Detach();
    g->bytes = bytes;
    ++gpuImages;
    {
        std::lock_guard l(issuedMutex());
        issued().insert(g);
    }
    auto image = std::shared_ptr<void>(g, [b = &budget, take](void* p) {
        auto* g = static_cast<GpuImage*>(p);
        bool shared;
        {
            std::lock_guard l(issuedMutex());
            issued().erase(g);
        }
        {
            std::lock_guard lock(settingsMutex);
            b->used -= g->bytes;
            // An object may still show it. Then the last one of them hands it back to the host.
            shared = g->texture && buffers::leave(g->texture);
            D3D11_TEXTURE2D_DESC desc;
            if (take && g->texture && !shared && (g->texture->GetDesc(&desc), spareLike(desc) == spares().end())) {
                if (spares().size() == mostSpares) dropSpare();
                if (b->take(g->bytes)) {
                    spares().push_back({{}, desc, g->bytes});
                    spares().back().texture.Attach(std::exchange(g->texture, nullptr));
                }
            }
        }
        if (g->texture) {
            g->texture->Release();
            if (!shared) released(g->bytes);
        }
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
    std::shared_lock l(issuedMutex());
    return issued().contains(image);
}

FigureBuffer* readBack(FigureBuffer* out, const GpuImage* g, const void* colors) {
    if (formatFallbacks++ == 0) host::log(L"GPU 画像の形式が描画の形式と違うため、CPU へ読み戻しました");
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> staging;
    g->texture->GetDevice(&dev);
    dev->GetImmediateContext(&ctx);
    D3D11_TEXTURE2D_DESC d;
    g->texture->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = d.MiscFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    GpuImage copy = *g;
    const auto picture = copy.picture();
    std::vector<uint8_t> pixels;
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &staging))) {
        ctx->CopyResource(staging.Get(), g->texture);
        if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) {
            picture->stride() = m.RowPitch;
            pixels.assign(static_cast<uint8_t*>(m.pData), static_cast<uint8_t*>(m.pData) + size_t(m.RowPitch) * d.Height);
            ctx->Unmap(staging.Get(), 0);
        }
    }
    if (pixels.empty()) {
        host::log(L"GPU 画像を読み戻せませんでした");
        pixels.resize(size_t(picture->stride()) * d.Height);
    }
    picture->data() = pixels.data();
    copy.memory()->used() = UINT(pixels.size());
    return original::makeTexture(out, picture, colors);
}

FileImage* notCached(FileImage* r) {
    if (r->instance && !r->buffer) {
        r->release(r->instance);
        *r = {};
    }
    return r;
}

void logFallbacks() {
    if (!added) return;
    host::log(L"テクスチャの移管 %llu 枚、返却 %llu 枚", (unsigned long long)transferred.load(), (unsigned long long)returned.load());
    host::log(L"GPU 画像 %llu 枚、元の処理に任せた回数 上限=%llu 作成=%llu 形式=%llu", (unsigned long long)gpuImages.load(),
             (unsigned long long)budgetFallbacks.load(), (unsigned long long)createFallbacks.load(), (unsigned long long)formatFallbacks.load());
}

}

std::optional<uint64_t> cacheLimit() {
    std::lock_guard lock(settingsMutex);
    return chosenLimit();
}

bool saveCacheLimit(std::optional<unsigned> mib) {
    std::lock_guard lock(settingsMutex);
    chosenLimit() = mib ? std::optional(uint64_t(*mib) << 20) : std::nullopt;
    if (activeBudget) applyLimit();
    return writeLimit(L"LimitMB", mib);
}

uint64_t drawn(Drawn* self) {
    const auto then = self->then();
    const auto& target = self->target();
    if (!then || !target || !target->texture()) return original::drawn(self);
    auto image = makeGpuImage(target->texture(), target.use_count() == 1 ? &target->texture() : nullptr);
    if (!image) return original::drawn(self);
    return reinterpret_cast<uint64_t (*)(void*, std::shared_ptr<void>*)>((*then)[2])(then, &image);
}

FigureBuffer* makeTexture(FigureBuffer* out, const Picture* picture, const void* colors) {
    if (!picture || picture->data() || !isGpuImage(picture)) return original::makeTexture(out, picture, colors);
    const auto g = reinterpret_cast<const GpuImage*>(picture);
    const UINT w = picture->w(), h = picture->h(), format = service()->format();
    if (picture->format() != format) return readBack(out, g, colors);
    const D3D11_TEXTURE2D_DESC desc{w, h, 1, 1, DXGI_FORMAT(format), {1, 0}, D3D11_USAGE_DEFAULT,
                                    D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS, 0, 0};
    D3D11_TEXTURE2D_DESC own;
    g->texture->GetDesc(&own);
    if (!memcmp(&own, &desc, sizeof desc) && buffers::share(g->texture)) {
        makeFigureBuffer(out, 0, 0, format); // without a texture
        out->w() = w;
        out->h() = h;
        out->texture() = g->texture;
        out->desc() = desc;
        return out;
    }
    makeFigureBuffer(out, w, h, format);
    service()->context()->CopyResource(out->texture(), g->texture);
    return out;
}

FileImage* imageFile(FileImage* out, const wchar_t* file) { return notCached(original::imageFile(out, file)); }
FileImage* videoFile(FileImage* out, const wchar_t* file, int track, int frame) { return notCached(original::videoFile(out, file, track, frame)); }
FileImage* videoFileAt(FileImage* out, const wchar_t* file, int track, double time) { return notCached(original::videoFileAt(out, file, track, time)); }

bool working() { return added; }
const Feature feature{.add = add, .closed = logFallbacks};
}
