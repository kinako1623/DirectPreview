#pragma once
#include <windows.h>
#include <intrin.h>
#include "scripts.hooks.h"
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
namespace scripts {
// A source as the text around the numbers of its leading settings.
struct ScriptText {
    std::vector<std::string_view> pieces,names; // pieces: one more than numbers
    std::vector<double> numbers;
    size_t head=0; // where the settings end
    explicit ScriptText(std::string_view s){
        size_t from=0,at=0;
        while(s.compare(at,6,"local ")==0){
            size_t end=at+6;
            while(end<s.size() && word(s[end]))end++;
            const auto name=s.substr(at+6,end-at-6);
            if(name.empty() || end+1>=s.size() || s[end]!='=')break;
            const size_t value=end+1;
            const char c=s[value];
            if(digit(c) || (c=='-' && digit(s[value+1]))){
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
            else if(c=='{'){
                end=tableEnd(s,value);
                if(end>=s.size() || s[end]!=';')break;
                fixed.push_back(name);
            }
            else if(s.compare(value,4,"nil;")==0 || s.compare(value,5,"true;")==0 || s.compare(value,6,"false;")==0){
                end=s.find(';',value);
                fixed.push_back(name);
            }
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
    static bool digit(char c){return c>='0' && c<='9';}
    static bool word(unsigned char c){return c=='_' || c>=0x80 || digit(c) || (c>='A' && c<='Z') || (c>='a' && c<='z');}
    // Where a table of constants ends, or npos. Any other name in it may stand for one of the settings, and the numbers
    // among them change places.
    static size_t tableEnd(std::string_view s,size_t at){
        for(int depth=0;at<s.size();){
            const char c=s[at];
            if(c=='}' && depth==1)return at+1;
            if(c=='{' || c=='}'){depth+=c=='{'?1:-1;at++;}
            else if(c==',' || c==' ' || (c=='-' && s.compare(at,2,"--")!=0))at++;
            else if(word(c) || c=='.'){
                const size_t from=at;
                while(at<s.size() && (word(s[at]) || s[at]=='.'))at++;
                const auto token=s.substr(from,at-from);
                if(digit(c) || (token.size()>1 && c=='.' && digit(token[1])) || token=="nil" || token=="true" || token=="false")continue;
                if(at+1>=s.size() || s[at]!='=' || s[at+1]=='=')break; // not the name of a field
                at++;
            }
            else break;
        }
        return s.npos;
    }
};
template<int module>class Scripts { // one for each Lua library
public:
    static inline std::atomic<bool> on{true};
    static inline std::atomic<uint64_t> parsed{},reused{};
    static int get(lua_State* L,const char* source){
        const std::string_view text(source);
        ScriptText split(text);
        auto& state=stateOf(L);
        const auto hash=split.hash();
        for(auto [i,end]=state.kept.equal_range(hash);i!=end;++i)if(same(i->second.pieces,split.pieces)){
            ++reused;
            rawgeti<module>(L,registry,i->second.ref);
            return start(L,split);
        }
        ++parsed;
        // Something seen for the first time may never come back.
        if(state.seen.size()>4096)state.seen.clear();
        if(state.seen.insert(hash).second)return original::loadString<module>(L,source);
        const auto code=split.rewritten(text,function);
        if(code.empty())return original::loadString<module>(L,source);
        if(!state.known){
            pushstring<module>(L,function);
            pushcclosure<module>(L,&Scripts::numbers,0);
            rawset<module>(L,globals);
            state.known=true;
        }
        if(load<module>(L,code.data(),code.size(),source)){ // the message should be about the source as it was
            settop<module>(L,-2);
            return original::loadString<module>(L,source);
        }
        // ponytail: drops everything when full, the least used first if a project ever needs this many scripts
        if(state.kept.size()>=256 || state.bytes>(64u<<20)){
            for(auto& [_,k]:state.kept)unref<module>(L,registry,k.ref);
            state.kept.clear();
            state.bytes=0;
        }
        pushvalue<module>(L,-1);
        Kept k{ref<module>(L,registry),{split.pieces.begin(),split.pieces.end()}};
        state.bytes+=text.size();
        state.kept.emplace(hash,std::move(k));
        return start(L,split);
    }
    static void forget(lua_State* L){
        std::lock_guard hold(lock);
        states.erase(topointer<module>(L,registry));
    }
private:
    static constexpr int registry=-10000,globals=-10002;
    static constexpr const char* function="DirectPreview_numbers"; // no script has that name. lua.dll takes only ASCII
    struct Kept { int ref; std::vector<std::string> pieces; };
    struct State { std::unordered_multimap<uint64_t,Kept> kept; std::unordered_set<uint64_t> seen; size_t bytes=0; bool known=false; };
    static inline std::mutex lock;
    static inline std::unordered_map<const void*,std::unique_ptr<State>> states; // by the registry, which all threads of a state share
    static inline thread_local std::vector<double> given;
    static State& stateOf(lua_State* L){ // only one thread uses a state at a time
        std::lock_guard hold(lock);
        auto& s=states[topointer<module>(L,registry)];
        if(!s)s=std::make_unique<State>();
        return *s;
    }
    static bool same(const std::vector<std::string>& a,const std::vector<std::string_view>& b){
        return std::equal(a.begin(),a.end(),b.begin(),b.end(),[](const std::string& x,std::string_view y){return x==y;});
    }
    static int start(lua_State* L,ScriptText& split){
        pushvalue<module>(L,globals); // the last run may have changed it with setfenv
        setfenv<module>(L,-2);
        given.swap(split.numbers); // the function takes them before anything else runs
        return 0;
    }
    static int numbers(lua_State* L){
        checkstack<module>(L,int(given.size()));
        for(double n:given)pushnumber<module>(L,n);
        return int(given.size());
    }
};
template<int library>int loadString(lua_State* L,const char* source){
    static const auto host=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    static const auto size=reinterpret_cast<const IMAGE_NT_HEADERS*>(host+reinterpret_cast<const IMAGE_DOS_HEADER*>(host)->e_lfanew)->OptionalHeader.SizeOfImage;
    const auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress());
    return Scripts<library>::on && caller-host<size?Scripts<library>::get(L,source):original::loadString<library>(L,source); // not for libraries that scripts load
}
template<int library>void closeState(lua_State* L){
    Scripts<library>::forget(L);
    original::closeState<library>(L);
}
}
