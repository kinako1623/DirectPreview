#pragma once
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <mutex>
#include <shared_mutex>
#include <utility>

namespace preview {
// The host writes the four corners of every rectangle to one vertex buffer just before it draws it. New contents mean new
// memory for the buffer each time, which costs more than the draw. A picture keeps its size over many frames, and its
// place is not in the corners, so keep a buffer for each of the last contents.
class Rectangles {
public:
    static constexpr UINT most=160;
    // Puts a buffer with these corners in place of the one there. False if it cannot.
    bool put(ID3D11DeviceContext* dc,const void* corners,UINT bytes,ID3D11Buffer** at){
        if(bytes>most || bytes%16)return false;
        std::lock_guard hold(lock); // faster than std::mutex
        if(context!=dc){drop();context=dc;}
        const auto place=[&](UINT corner){uint64_t v;memcpy(&v,static_cast<const BYTE*>(corners)+corner*(bytes/4),8);return v;};
        Set& set=sets[(place(0)*0x9e3779b97f4a7c15+place(1)*0xc2b2ae3d27d4eb4f+place(2)*0x165667b19e3779f9+place(3)*0xd6e8feb86659fd93)>>58];
        auto found=set.slots;
        while(found!=std::end(set.slots) && (found->bytes!=bytes || memcmp(found->corners,corners,bytes)))found++;
        const bool there=found!=std::end(set.slots);
        Slot& s=there?*found:set.slots[set.next++%std::size(set.slots)];
        if(!there && !fill(s,corners,bytes)){
            s={};
            if(*at)std::exchange(*at,nullptr)->Release(); // the caller may write to what it has there, so not to one of these
            return false;
        }
        if(*at!=s.buffer.Get()){
            if(*at)(*at)->Release();
            *at=s.buffer.Get();
            (*at)->AddRef();
        }
        return true;
    }
    void clear(){std::lock_guard hold(lock);drop();}
private:
    struct Slot { Microsoft::WRL::ComPtr<ID3D11Buffer> buffer; UINT bytes=0; BYTE corners[most]; };
    struct Set { Slot slots[4]; UINT next=0; } sets[64];
    std::shared_mutex lock;
    ID3D11DeviceContext* context{};
    void drop(){for(auto& s:sets)s={};context=nullptr;}
    bool fill(Slot& s,const void* corners,UINT bytes){
        memcpy(s.corners,corners,bytes);
        if(s.bytes==bytes){
            D3D11_MAPPED_SUBRESOURCE to;
            if(FAILED(context->Map(s.buffer.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&to)))return false;
            memcpy(to.pData,corners,bytes);
            context->Unmap(s.buffer.Get(),0);
            return true;
        }
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        const D3D11_BUFFER_DESC d{bytes,D3D11_USAGE_DYNAMIC,D3D11_BIND_VERTEX_BUFFER,D3D11_CPU_ACCESS_WRITE,0,0};
        const D3D11_SUBRESOURCE_DATA data{corners};
        s.bytes=bytes;
        return SUCCEEDED(device->CreateBuffer(&d,&data,s.buffer.ReleaseAndGetAddressOf()));
    }
};
}
