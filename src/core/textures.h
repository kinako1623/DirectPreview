#pragma once
#include <windows.h>
#include <d3d11.h>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include "lookup.h"

namespace preview {
// AviUtl2 copies a cached picture for every object that shows it. Let them use the cached texture itself until
// something is about to write to it. No picture is kept longer than the host keeps it.
class Shares {
public:
    void add(ID3D11Texture2D* t){
        std::lock_guard hold(lock);
        // Those with only their owner left stay for the next time, which is the next frame.
        if(users.size()>=4096)std::erase_if(users,[](auto& e){return e.second==1;});
        if(++users.try_emplace(t,1).first->second==2)some.add(t);
        t->AddRef();
    }
    bool has(ID3D11Texture2D* t){
        if(!some.may(t))return false;
        std::lock_guard hold(lock);
        const auto found=users.find(t);
        return found!=users.end() && found->second>1;
    }
    // One user less. True while others still use the texture, so it must not be handed out for reuse.
    bool leave(ID3D11Texture2D* t){
        if(!some.may(t))return false;
        std::lock_guard hold(lock);
        const auto found=users.find(t);
        if(found==users.end() || found->second==1)return false;
        if(--found->second==1)some.remove(t);
        return true;
    }
private:
    std::shared_mutex lock; // faster than std::mutex
    ByAddress<ID3D11Texture2D*,int> users;
    Hint some;
};
// The host reuses released textures but makes their views again each time. Keep the views with the texture.
class Views {
public:
    std::atomic<bool> on{false};
    // The kept view, or the one make creates.
    template<class View,class Make>void get(ID3D11Texture2D* t,View** out,Make make){
        if(!on || !t || *out)return make(out);
        std::lock_guard hold(lock);
        if(!on)return make(out);
        const auto found=all.find(t);
        if(found!=all.end() && slot(found->second,out))*out=slot(found->second,out);
        else{
            make(out);
            if(!*out)return;
            if(found==all.end())t->AddRef();
            slot(all[t],out)=*out;
        }
        (*out)->AddRef();
    }
    // The host has let go of this much. Views would keep those textures in memory, so drop what only we hold.
    void released(uint64_t bytes){
        std::lock_guard hold(lock);
        if((waiting+=bytes)<64u<<20)return;
        waiting=0;
        std::erase_if(all,[](auto& e){
            e.first->AddRef();
            const bool ours=e.first->Release()==1;
            if(ours)drop(e);
            return ours;
        });
    }
    void clear(){
        std::lock_guard hold(lock);
        for(auto& e:all)drop(e);
        all.clear();
        waiting=0;
    }
    size_t size(){std::lock_guard hold(lock);return all.size();}
private:
    struct Set { ID3D11RenderTargetView* target{}; ID3D11ShaderResourceView* resource{}; ID3D11UnorderedAccessView* access{}; };
    std::shared_mutex lock;
    ByAddress<ID3D11Texture2D*,Set> all;
    uint64_t waiting=0;
    static ID3D11RenderTargetView*& slot(Set& s,ID3D11RenderTargetView**){return s.target;}
    static ID3D11ShaderResourceView*& slot(Set& s,ID3D11ShaderResourceView**){return s.resource;}
    static ID3D11UnorderedAccessView*& slot(Set& s,ID3D11UnorderedAccessView**){return s.access;}
    static void drop(std::pair<ID3D11Texture2D* const,Set>& e){
        if(e.second.target)e.second.target->Release();
        if(e.second.resource)e.second.resource->Release();
        if(e.second.access)e.second.access->Release();
        e.first->Release();
    }
};
inline Views views;
// The host keeps released textures for reuse up to the size in its options, 512 MB at first, and drops the oldest.
// When a frame needs more than that, every texture is gone just before the next frame asks for it. Tells how much
// room was missing: the size of each texture that had to be made although one like it was released a moment ago.
class Room {
public:
    static constexpr uint64_t moment=250; // ms, some frames even at 20 fps
    static uint64_t bytes(const D3D11_TEXTURE2D_DESC& d){return uint64_t(d.Width)*d.Height*8;} // as the host counts
    bool recent(uint64_t now) const {const uint64_t at=lastDrop;return at && now-at<=moment;} // the store has dropped something
    void released(const D3D11_TEXTURE2D_DESC& d,bool dropped,uint64_t now){
        if(dropped)lastDrop=now;
        else if(!recent(now))return; // there is room for all of them
        std::lock_guard hold(lock);
        if(seen.size()>=4096)seen.clear();
        seen[key(d)]=now;
    }
    uint64_t missed(const D3D11_TEXTURE2D_DESC& d,uint64_t now){
        if(!recent(now))return 0;
        std::lock_guard hold(lock);
        const auto found=seen.find(key(d));
        return found!=seen.end() && now-found->second<=moment?bytes(d):0;
    }
    // While the store may hold more than usual: how much of it was in use. That is what the textures take that came back to
    // it in the last second, or in the one before if that was more. Tells it once a second. Must be longer than any frame,
    // or the store gets too small for the frame and is not told to grow again.
    static constexpr uint64_t span=1000;
    std::optional<uint64_t> needed(const void* texture,const D3D11_TEXTURE2D_DESC& d,uint64_t now){
        std::lock_guard hold(lock);
        std::optional<uint64_t> most;
        if(now-began>=span){
            const bool fresh=now-began>=2*span; // it has just grown
            if(!fresh)most=std::max(earlier,sum);
            earlier=fresh?0:sum;sum=0;came.clear();began=now;
        }
        if(came.insert(texture).second)sum+=bytes(d);
        return most;
    }
    template<class Ask>uint64_t most(Ask ask,uint64_t now){ // asks once a second
        std::lock_guard hold(lock);
        if(!limit || now-asked>=1000){limit=ask();asked=now;}
        return limit;
    }
    void clear(){std::lock_guard hold(lock);seen.clear();came.clear();lastDrop=0;limit=began=0;}
private:
    std::shared_mutex lock;
    std::unordered_map<uint64_t,uint64_t,decltype([](uint64_t key){return size_t(key>>32);})> seen;
    std::atomic<uint64_t> lastDrop{0};
    uint64_t limit=0,asked=0;
    std::unordered_set<const void*,AddressHash> came;
    uint64_t began=0,sum=0,earlier=0;
    static uint64_t key(const D3D11_TEXTURE2D_DESC& d){
        const auto two=[](UINT a,UINT b){return a|uint64_t(b)<<32;};
        return two(d.Width,d.Height)*0x9e3779b97f4a7c15+two(d.Format,d.BindFlags)*0xc2b2ae3d27d4eb4f+
               two(d.MipLevels,d.ArraySize)*0x165667b19e3779f9+two(d.SampleDesc.Count,d.Usage)*0xd6e8feb86659fd93+d.MiscFlags*0xff51afd7ed558ccd;
    }
};
inline Room room;
}
