#pragma once
#include <windows.h>
#include <d3d11.h>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace preview {
// AviUtl2 copies a cached picture for every object that shows it. Let them use the cached texture itself until
// something is about to write to it. No picture is kept longer than the host keeps it.
class Shares {
public:
    void add(ID3D11Texture2D* t){
        std::lock_guard hold(lock);
        ++users.try_emplace(t,1).first->second;
        t->AddRef();
    }
    bool has(ID3D11Texture2D* t){
        std::lock_guard hold(lock);
        return users.contains(t);
    }
    // One user less. True while others still use the texture, so it must not be handed out for reuse.
    bool leave(ID3D11Texture2D* t){
        std::lock_guard hold(lock);
        const auto found=users.find(t);
        if(found==users.end())return false;
        if(--found->second==1)users.erase(found);
        return true;
    }
private:
    std::mutex lock;
    std::unordered_map<ID3D11Texture2D*,int> users;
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
    std::mutex lock;
    std::unordered_map<ID3D11Texture2D*,Set> all;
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
}
