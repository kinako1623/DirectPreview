#pragma once
#include <windows.h>
#include <intrin.h>
#include <MinHook.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// AviUtl2 hands the whole source of a script to Lua every time it runs, with the settings written in front of it as
// "local name=value;". For large scripts the parser takes longer than the script. Keep the parsed function and give it
// the numbers of the settings when it starts, so that moving a setting does not mean parsing again either. Whatever
// the script draws is still computed every time.
namespace preview {
struct lua_State;
struct Lua {
    int(*load)(lua_State*,const char*,size_t,const char*);
    int(*ref)(lua_State*,int);
    void(*unref)(lua_State*,int,int);
    void(*rawgeti)(lua_State*,int,int);
    void(*rawset)(lua_State*,int);
    void(*pushvalue)(lua_State*,int);
    void(*pushstring)(lua_State*,const char*);
    void(*pushnumber)(lua_State*,double);
    void(*pushcclosure)(lua_State*,int(*)(lua_State*),int);
    int(*setfenv)(lua_State*,int);
    void(*settop)(lua_State*,int);
    int(*checkstack)(lua_State*,int);
    const void*(*topointer)(lua_State*,int);
    bool open(HMODULE m){
        const auto take=[&](auto& f,const char* name){return (f=reinterpret_cast<std::remove_reference_t<decltype(f)>>(GetProcAddress(m,name)))!=nullptr;};
        return take(load,"luaL_loadbuffer") && take(ref,"luaL_ref") && take(unref,"luaL_unref") && take(rawgeti,"lua_rawgeti") &&
            take(rawset,"lua_rawset") && take(pushvalue,"lua_pushvalue") && take(pushstring,"lua_pushstring") && take(pushnumber,"lua_pushnumber") &&
            take(pushcclosure,"lua_pushcclosure") && take(setfenv,"lua_setfenv") && take(settop,"lua_settop") && take(checkstack,"lua_checkstack") &&
            take(topointer,"lua_topointer");
    }
};
// A source as the text around the numbers of its leading settings.
struct ScriptText {
    std::vector<std::string_view> pieces,names; // pieces: one more than numbers
    std::vector<double> numbers;
    size_t head=0; // where the settings end
    explicit ScriptText(std::string_view s){
        const auto word=[](unsigned char c){return c=='_' || c>=0x80 || (c>='0' && c<='9') || (c>='A' && c<='Z') || (c>='a' && c<='z');};
        size_t from=0,at=0;
        while(s.compare(at,6,"local ")==0){
            size_t end=at+6;
            while(end<s.size() && word(s[end]))end++;
            const auto name=s.substr(at+6,end-at-6);
            if(name.empty() || end+1>=s.size() || s[end]!='=')break;
            const size_t value=end+1;
            const char c=s[value];
            if((c>='0' && c<='9') || (c=='-' && s[value+1]>='0' && s[value+1]<='9')){
                double n;
                const auto got=std::from_chars(s.data()+value,s.data()+s.size(),n);
                end=got.ptr-s.data();
                if(got.ec!=std::errc() || end>=s.size() || s[end]!=';')break;
                pieces.push_back(s.substr(from,value-from));names.push_back(name);numbers.push_back(n);
                from=end;
            }
            else if(c=='"'){
                for(end=value+1;end<s.size() && s[end]!='"' && s[end]!='\n';end++)if(s[end]=='\\')end++;
                if(++end>=s.size() || s[end]!=';' || s[end-1]!='"')break;
                fixed.push_back(name);
            }
            else if(s.compare(value,5,"true;")==0 || s.compare(value,6,"false;")==0){end=value+(c=='t'?4:5);fixed.push_back(name);}
            else break;
            at=end+1;
        }
        head=at;
        pieces.push_back(s.substr(from));
    }
    // The source with the numbers taken from a function instead. Empty if a name is used twice, where the order matters.
    std::string rewritten(std::string_view s,std::string_view function) const {
        if(numbers.empty())return std::string(s);
        auto all=names;
        all.insert(all.end(),fixed.begin(),fixed.end());
        std::sort(all.begin(),all.end());
        if(std::adjacent_find(all.begin(),all.end())!=all.end() || numbers.size()>190)return {};
        std::string out="local ";
        for(auto n:names){out+=n;out+=',';}
        out.back()='=';
        out+=function;out+="();";
        size_t at=0;
        for(size_t i=0;i<names.size();i++){ // the settings that are not numbers stay as they are
            const auto start=size_t(names[i].data()-s.data())-6;
            out+=s.substr(at,start-at);
            at=size_t(pieces[i+1].data()-s.data())+1;
        }
        out+=s.substr(at);
        return out;
    }
    uint64_t hash() const { // all of the settings but only the ends of the script, equality looks at everything
        uint64_t h=pieces.size();
        const auto mix=[&](std::string_view p){
            h=(h^p.size())*0x9e3779b97f4a7c15;
            size_t i=0;
            for(uint64_t w;i+8<=p.size();i+=8){memcpy(&w,p.data()+i,8);h=(h^w)*0x9e3779b97f4a7c15;h^=h>>29;}
            for(;i<p.size();i++)h=(h^uint8_t(p[i]))*0x100000001b3;
        };
        for(size_t i=0;i+1<pieces.size();i++)mix(pieces[i]);
        const auto last=pieces.back();
        if(last.size()<4096)mix(last);
        else{mix(last.substr(0,2048));mix(last.substr(last.size()-2048));}
        return h^last.size();
    }
private:
    std::vector<std::string_view> fixed;
};
template<int module>class Scripts { // one for each Lua library
public:
    static inline std::atomic<bool> on{true};
    static inline std::atomic<uint64_t> parsed{},reused{};
    static bool install(HMODULE m){
        if(!m || !lua.open(m))return false;
        const auto load=reinterpret_cast<void*>(GetProcAddress(m,"luaL_loadstring")),close=reinterpret_cast<void*>(GetProcAddress(m,"lua_close"));
        const auto status=MH_Initialize();
        if(!load || !close || (status!=MH_OK && status!=MH_ERROR_ALREADY_INITIALIZED))return false;
        if(MH_CreateHook(close,reinterpret_cast<void*>(&closeState),reinterpret_cast<void**>(&closeOriginal))!=MH_OK)return false;
        if(MH_CreateHook(load,reinterpret_cast<void*>(&loadString),reinterpret_cast<void**>(&loadOriginal))!=MH_OK ||
           MH_EnableHook(close)!=MH_OK || MH_EnableHook(load)!=MH_OK){
            MH_DisableHook(close);MH_RemoveHook(close);MH_DisableHook(load);MH_RemoveHook(load);
            return false;
        }
        hooked[0]=load;hooked[1]=close;
        return true;
    }
    static void remove(){for(auto& h:hooked)if(h){MH_DisableHook(h);MH_RemoveHook(h);h=nullptr;}}
    static int loadString(lua_State* L,const char* source){
        static const auto host=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        static const auto size=reinterpret_cast<const IMAGE_NT_HEADERS*>(host+reinterpret_cast<const IMAGE_DOS_HEADER*>(host)->e_lfanew)->OptionalHeader.SizeOfImage;
        const auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress());
        return on && caller-host<size?get(L,source):loadOriginal(L,source); // not for libraries that scripts load
    }
    static int get(lua_State* L,const char* source){
        const std::string_view text(source);
        ScriptText split(text);
        auto& state=stateOf(L);
        const auto hash=split.hash();
        for(auto [i,end]=state.kept.equal_range(hash);i!=end;++i)if(same(i->second.pieces,split.pieces)){
            ++reused;
            lua.rawgeti(L,registry,i->second.ref);
            return start(L,split);
        }
        ++parsed;
        // Something seen for the first time may never come back.
        if(state.seen.size()>4096)state.seen.clear();
        if(state.seen.insert(hash).second)return loadOriginal(L,source);
        const auto code=split.rewritten(text,function);
        if(code.empty())return loadOriginal(L,source);
        if(!state.known){
            lua.pushstring(L,function);
            lua.pushcclosure(L,&numbers,0);
            lua.rawset(L,globals);
            state.known=true;
        }
        if(lua.load(L,code.data(),code.size(),source)){ // the message should be about the source as it was
            lua.settop(L,-2);
            return loadOriginal(L,source);
        }
        // ponytail: drops everything when full, the least used first if a project ever needs this many scripts
        if(state.kept.size()>=256 || state.bytes>(64u<<20)){
            for(auto& [_,k]:state.kept)lua.unref(L,registry,k.ref);
            state.kept.clear();
            state.bytes=0;
        }
        lua.pushvalue(L,-1);
        Kept k{lua.ref(L,registry),{split.pieces.begin(),split.pieces.end()}};
        state.bytes+=text.size();
        state.kept.emplace(hash,std::move(k));
        return start(L,split);
    }
    static void forget(lua_State* L){
        std::lock_guard hold(lock);
        states.erase(lua.topointer(L,registry));
    }
    static inline Lua lua{};
    static inline int(*loadOriginal)(lua_State*,const char*){};
private:
    static constexpr int registry=-10000,globals=-10002;
    static constexpr const char* function="PreviewDirect\xE5\x80\xA4"; // a name no script has
    struct Kept { int ref; std::vector<std::string> pieces; };
    struct State { std::unordered_multimap<uint64_t,Kept> kept; std::unordered_set<uint64_t> seen; size_t bytes=0; bool known=false; };
    static inline std::mutex lock;
    static inline std::unordered_map<const void*,std::unique_ptr<State>> states; // by the registry, which all threads of a state share
    static inline thread_local std::vector<double> given;
    static inline void(*closeOriginal)(lua_State*){};
    static inline void* hooked[2]{};
    static State& stateOf(lua_State* L){ // only one thread uses a state at a time
        std::lock_guard hold(lock);
        auto& s=states[lua.topointer(L,registry)];
        if(!s)s=std::make_unique<State>();
        return *s;
    }
    static bool same(const std::vector<std::string>& a,const std::vector<std::string_view>& b){
        return std::equal(a.begin(),a.end(),b.begin(),b.end(),[](const std::string& x,std::string_view y){return x==y;});
    }
    static int start(lua_State* L,ScriptText& split){
        lua.pushvalue(L,globals); // the last run may have changed it with setfenv
        lua.setfenv(L,-2);
        given.swap(split.numbers); // the function takes them before anything else runs
        return 0;
    }
    static int numbers(lua_State* L){
        lua.checkstack(L,int(given.size()));
        for(double n:given)lua.pushnumber(L,n);
        return int(given.size());
    }
    static void closeState(lua_State* L){
        forget(L);
        closeOriginal(L);
    }
};
}
