#pragma once
#include "signature.h"
#include <MinHook.h>
#include <array>
#include <cstring>
#include <type_traits>

namespace avihook {
// The groups of a plugin share its statically linked MinHook. Use them from one thread and call close() while callbacks are idle.
class Group {
    struct Item {
        void* target;
        void* replacement;
        std::vector<uint8_t> entry;
        std::array<unsigned char,5> installed{};
        void* trampoline=nullptr;
        void* volatile* destination=nullptr; // Where MinHook's relay jumps to.
        bool enabled=false,bypassed=false;
    };
    struct Library { int groups=0; bool keep=false; };
    static inline Library library;
    std::vector<Item> items;
    std::optional<nsb::Image> host;
    bool joined=false,active=false;

    static void require(MH_STATUS status) {
        if(status!=MH_OK) throw std::runtime_error(MH_StatusToString(status));
    }
    void join() {
        if(joined) return;
        if(!library.groups) {
            auto status=MH_Initialize();
            // The plugin runs MinHook itself, or a bypassed hook still needs it.
            if(status==MH_ERROR_ALREADY_INITIALIZED) library.keep=true;
            else require(status);
        }
        ++library.groups;
        joined=true;
    }
    // A jump written by another hook. MinHook's trampoline carries it over, so both hooks run.
    static bool chained(const uint8_t* p) {
        const uint8_t* to=nullptr;
        if(p[0]==0xE9) {
            int32_t delta;
            std::memcpy(&delta,p+1,4);
            to=p+5+delta;
        } else if(!std::memcmp(p,"\xFF\x25\0\0\0\0",6)) std::memcpy(&to,p+6,8);
        else if(p[0]==0x48 && p[1]==0xB8 && p[10]==0xFF && p[11]==0xE0) std::memcpy(&to,p+2,8);
        MEMORY_BASIC_INFORMATION info{};
        constexpr DWORD executable=PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY;
        return to && VirtualQuery(to,&info,sizeof(info)) && info.State==MEM_COMMIT && (info.Protect&executable) &&
            !(info.Protect&PAGE_GUARD);
    }
    static void locateRelay(Item& item) {
        auto p=static_cast<uint8_t*>(item.target);
        std::memcpy(item.installed.data(),p,item.installed.size());
        if(p[0]==0xEB) p-=5; // Short function: the long jump sits in the padding above it.
        int32_t delta;
        std::memcpy(&delta,p+1,4);
        auto relay=p+5+delta;
        if(p[0]!=0xE9 || std::memcmp(relay,"\xFF\x25\0\0\0\0",6)) throw std::runtime_error("Unexpected patch");
        item.destination=reinterpret_cast<void* volatile*>(relay+6);
        if(*item.destination!=item.replacement) throw std::runtime_error("Unexpected relay");
    }
public:
    Group()=default;
    Group(const Group&)=delete;
    Group& operator=(const Group&)=delete;
    ~Group(){(void)close();}

    template<class Fn>
    void add(std::string_view signature, Fn replacement, Fn& original) {
        attach([&](const nsb::Image& file) {
            auto p=parse(signature);
            auto hits=entries(file,p);
            if(hits.size()!=1) throw std::runtime_error(hits.empty()?"Missing entry":"Ambiguous entry");
            return std::pair{hits.front(),std::move(p)};
        },replacement,original);
    }
    // A function whose place is known already, as from Build::rva().
    template<class Fn>
    void add(uint32_t rva, Fn replacement, Fn& original) {
        attach([&](const nsb::Image& file) {
            const auto table=functions(file);
            const auto fn=std::lower_bound(table.begin(),table.end(),rva,[](const auto& f,uint32_t at){return f.BeginAddress<at;});
            if(fn==table.end() || fn->BeginAddress!=rva) throw std::runtime_error("Missing entry");
            const auto code=entryBytes(file,table,fn-table.begin(),64);
            if(code.size()<5) throw std::runtime_error("Missing entry");
            nsb::Pattern p;
            p.bytes.assign(code.begin(),code.begin()+(std::min)(code.size(),size_t{64}));
            p.fixed.assign(p.bytes.size(),true);
            return std::pair{rva,std::move(p)};
        },replacement,original);
    }

private:
    template<class Find,class Fn>
    void attach(Find find, Fn replacement, Fn& original) try {
        static_assert(std::is_pointer_v<Fn> && std::is_function_v<std::remove_pointer_t<Fn>>);
        if(active || !replacement) throw std::logic_error("Invalid hook state");
        auto module=GetModuleHandleW(nullptr);
        auto live=nsb::Image::fromModule(module);
        // Search the unmodified file, so a function that another plugin has hooked is still found.
        if(!host) host=nsb::Image::original(module);
        if(!live || !host) throw std::runtime_error("No main image");
        const auto [rva,p]=find(*host);
        auto code=live->at(rva);
        if(!nsb::matchAt(code,0,p) && !chained(code)) throw std::runtime_error("Entry changed by another module");
        join();
        void* target=const_cast<uint8_t*>(code);
        items.push_back({target,reinterpret_cast<void*>(replacement),{code,code+p.bytes.size()}});
        auto& item=items.back();
        auto status=MH_CreateHook(target,item.replacement,&item.trampoline);
        if(status!=MH_OK){items.pop_back();require(status);}
        original=reinterpret_cast<Fn>(item.trampoline);
    } catch(...) {
        if(!active && !close()) throw std::runtime_error("Rollback failed, keep plugin loaded");
        throw;
    }

public:
    bool empty() const {return items.empty();}
    void enable() {
        if(active || items.empty()) throw std::logic_error("No pending group");
        try {
            for(auto& item:items) {
                if(std::memcmp(item.target,item.entry.data(),item.entry.size()))
                    throw std::runtime_error("Entry changed before activation");
                require(MH_QueueEnableHook(item.target));
            }
            // Other threads are suspended once while MinHook patches every queued entry.
            require(MH_ApplyQueued());
            for(auto& item:items) {
                locateRelay(item);
                item.enabled=true;
            }
            active=true;
            host.reset();
        } catch(...) {
            if(!close()) throw std::runtime_error("Rollback failed, keep plugin loaded");
            throw;
        }
    }

    // Afterwards nothing jumps into this module. On failure the module is pinned, so it cannot be unloaded.
    [[nodiscard]] bool close() noexcept {
        bool ok=true;
        for(auto& item:items) {
            if(item.enabled && std::memcmp(item.target,item.installed.data(),item.installed.size())) {
                // Another hook sits on top and may call our relay or put our jump back later.
                // Leave its patch alone and let the relay go straight to the original.
                *item.destination=item.trampoline;
                item.bypassed=library.keep=true;
            } else if(MH_QueueDisableHook(item.target)!=MH_OK) ok=false;
        }
        if(!items.empty() && ok) ok=MH_ApplyQueued()==MH_OK;
        if(ok) for(auto& item:items) item.enabled=item.bypassed;
        while(ok && !items.empty()) {
            if(!items.back().bypassed && MH_RemoveHook(items.back().target)!=MH_OK) ok=false;
            else items.pop_back();
        }
        if(ok && joined) {
            if(library.groups==1 && !library.keep && MH_Uninitialize()!=MH_OK) ok=false;
            else {--library.groups;joined=false;}
        }
        if(!ok) {
            HMODULE pinned;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN|GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&library),&pinned);
            return false;
        }
        active=false;
        host.reset();
        return true;
    }
};
}
