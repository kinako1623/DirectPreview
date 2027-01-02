#pragma once
#include "signature.h"
#include <MinHook.h>
#include <array>
#include <bit>
#include <cstring>
#include <mutex>
#include <type_traits>

namespace avihook {
// The library of that name next to the program, which may not have loaded it yet.
inline HMODULE library(const wchar_t* name) {
    std::wstring path(32768,0);
    path.resize(GetModuleFileNameW(nullptr,path.data(),32768));
    return LoadLibraryW(path.replace(path.rfind(L'\\')+1,path.npos,name).c_str());
}
template<class Fn> bool take(HMODULE from,const char* name,Fn& to) {
    to=reinterpret_cast<Fn>(GetProcAddress(from,name));
    return to!=nullptr;
}
// 8 bytes that nobody writes to, a constant or a slot of a table of functions, and what can be there instead. It works
// from the time a group gets it until that closes.
class Patch {
    friend class Group;
    static inline std::recursive_mutex lock; // for all of them, because two can be in one page
    volatile LONG64* at=nullptr;
    LONG64 before=0,after=0;
    bool held=false;
public:
    // False if neither of the two is there, or it cannot be written.
    bool set(bool on) {
        std::lock_guard hold(lock);
        const auto from=on?before:after,to=on?after:before;
        DWORD old;
        if(!at || (on && !held)) return !on;
        if(*at==to) return true;
        // Executable, because code can be next to it.
        if(*at!=from || !VirtualProtect(const_cast<LONG64*>(at),8,PAGE_EXECUTE_READWRITE,&old)) return false;
        const bool done=InterlockedCompareExchange64(at,to,from)==from;
        VirtualProtect(const_cast<LONG64*>(at),8,old,&old);
        return done;
    }
    // A slot of the table that the object begins with. What is there now is the original, even if it is a hook.
    template<class Fn> bool attach(const void* object,size_t slot,Fn replacement,Fn& original) {
        std::lock_guard hold(lock);
        if(!at && held) {
            at=*static_cast<LONG64* const*>(object)+slot;
            before=*at;
            after=reinterpret_cast<LONG64>(replacement);
            original=reinterpret_cast<Fn>(before);
        }
        return set(true);
    }
};
// The groups of a plugin share its statically linked MinHook. Use them from one thread and call close() while callbacks are idle.
class Group {
    struct Item {
        void* target;
        void* replacement;
        std::vector<uint8_t> entry;
        std::array<unsigned char,5> installed{};
        void* trampoline=nullptr;
        void* volatile* destination=nullptr; // Where MinHook's relay jumps to.
        bool enabled=false,bypassed=false,lasting=false;
    };
    struct Library { int groups=0; bool keep=false; };
    static inline Library library;
    std::vector<Item> items;
    std::vector<Patch*> patches;
    std::pair<HMODULE,std::optional<nsb::Image>> file; // the last one that was asked for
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
    static nsb::Pattern exactly(std::span<const uint8_t> code){return {{code.begin(),code.end()},std::vector<bool>(code.size(),true),{}};}
    // The name tells what the function is, and one that calls nothing is not in the function table.
    static std::pair<uint32_t,nsb::Pattern> exported(const nsb::Image& file,HMODULE module,const char* name) {
        const auto rva=reinterpret_cast<uintptr_t>(GetProcAddress(module,name))-reinterpret_cast<uintptr_t>(module);
        if(rva>=file.size()-16) throw std::runtime_error("Missing entry");
        return {uint32_t(rva),exactly({file.at(uint32_t(rva)),16})};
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
        attach(GetModuleHandleW(nullptr),[&](const nsb::Image& file) {
            auto p=parse(signature);
            auto hits=entries(file,p);
            if(hits.size()!=1) throw std::runtime_error(hits.empty()?"Missing entry":"Ambiguous entry");
            return std::pair{hits.front(),std::move(p)};
        },replacement,original);
    }
    // A function whose place is known already, as from Build::rva(). A lasting hook stays when close() takes the others away.
    template<class Fn>
    void add(uint32_t rva, Fn replacement, Fn& original, bool lasting=false) {
        attach(GetModuleHandleW(nullptr),[&](const nsb::Image& file) {
            const auto table=functions(file);
            const auto fn=std::lower_bound(table.begin(),table.end(),rva,[](const auto& f,uint32_t at){return f.BeginAddress<at;});
            if(fn==table.end() || fn->BeginAddress!=rva) throw std::runtime_error("Missing entry");
            const auto code=entryBytes(file,table,fn-table.begin(),64);
            if(code.size()<5) throw std::runtime_error("Missing entry");
            return std::pair{rva,exactly(code.first((std::min)(code.size(),size_t{64})))};
        },replacement,original);
        items.back().lasting=lasting;
    }
    // An export of another library. Ask fits() for all of them first: a hook that cannot be added closes the group.
    template<class Fn>
    void add(HMODULE module,const char* name,Fn replacement,Fn& original) {
        attach(module,[&](const nsb::Image& file){return exported(file,module,name);},replacement,original);
    }
    static bool fits(HMODULE module,const char* name) try {
        const auto [rva,p]=exported(nsb::Image::original(module).value(),module,name);
        const auto code=reinterpret_cast<const uint8_t*>(module)+rva;
        return nsb::matchAt(code,0,p) || chained(code);
    } catch(const std::exception&) {return false;}
    // close() switches it off.
    void add(Patch& patch){patches.push_back(&patch);patch.held=true;}
    template<class T>
    void add(Patch& patch,T& place,T before,T after) {
        patch.at=reinterpret_cast<LONG64*>(&place);
        patch.before=std::bit_cast<LONG64>(before);
        patch.after=std::bit_cast<LONG64>(after);
        add(patch);
    }

private:
    template<class Find,class Fn>
    void attach(HMODULE module, Find find, Fn replacement, Fn& original) try {
        static_assert(std::is_pointer_v<Fn> && std::is_function_v<std::remove_pointer_t<Fn>>);
        if(active || !replacement) throw std::logic_error("Invalid hook state");
        auto live=nsb::Image::fromModule(module);
        // Search the unmodified file, so a function that another plugin has hooked is still found.
        if(file.first!=module) file={module,nsb::Image::original(module)};
        if(!live || !file.second) throw std::runtime_error("No image");
        const auto [rva,p]=find(*file.second);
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
    // The functions that are hooked and ours in their place, in the order in which they were added.
    std::vector<std::pair<const void*,const void*>> hooked() const {
        std::vector<std::pair<const void*,const void*>> all;
        for(const auto& item:items) all.emplace_back(item.target,item.replacement);
        return all;
    }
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
            file={};
        } catch(...) {
            if(!close()) throw std::runtime_error("Rollback failed, keep plugin loaded");
            throw;
        }
    }

    // Afterwards only lasting hooks jump into this module. With one of them, or on failure, it is pinned and cannot be unloaded.
    // inside: a thread may still be in one of the hooks and call the original later, as when the program ends. Then the code
    // that leads there stays, and so does the module. The functions cannot be hooked again.
    [[nodiscard]] bool close(bool inside=false) noexcept {
        bool ok=true,left=false,pin=inside;
        // Whoever has written over a slot since then may still call ours. That one stays, and so does the module. If two of
        // ours are in one slot, the later one goes first.
        for(auto patch:patches) patch->held=false;
        for(size_t n=0;n!=patches.size();) {
            n=patches.size();
            std::erase_if(patches,[](auto patch){return patch->set(false);});
        }
        left=!patches.empty();
        for(auto& item:items) {
            if(item.lasting && active) item.bypassed=library.keep=pin=true;
            else if(item.enabled && std::memcmp(item.target,item.installed.data(),item.installed.size())) {
                // Another hook sits on top and may call our relay or put our jump back later.
                // Leave its patch alone and let the relay go straight to the original.
                *item.destination=item.trampoline;
                item.bypassed=library.keep=true;
            } else if(MH_QueueDisableHook(item.target)!=MH_OK) ok=false;
        }
        if(!items.empty() && ok) ok=MH_ApplyQueued()==MH_OK;
        if(ok) for(auto& item:items) {
            if(inside && item.enabled) item.bypassed=library.keep=true;
            item.enabled=item.bypassed;
        }
        while(ok && !items.empty()) {
            if(!items.back().bypassed && MH_RemoveHook(items.back().target)!=MH_OK) ok=false;
            else items.pop_back();
        }
        if(ok && joined) {
            if(library.groups==1 && !library.keep && MH_Uninitialize()!=MH_OK) ok=false;
            else {--library.groups;joined=false;}
        }
        if(!ok || left || pin) {
            HMODULE pinned;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN|GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(&library),&pinned);
        }
        if(!ok || left) return false;
        active=false;
        file={};
        return true;
    }
};
}
