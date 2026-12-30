#pragma once
#include <windows.h>
#include <intrin.h>
#include <cstring>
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
// A source as the text around the numbers of its leading settings. One is used again and again, to keep its memory.
struct ScriptText {
    std::vector<std::string_view> pieces,names; // pieces: what comes before each number
    std::vector<double> numbers;
    const char* rest{}; // what follows the last number, up to the end of the source
    const char* body{}; // what follows the settings
    void read(const char* s){
        pieces.clear();names.clear();fixed.clear();numbers.clear();
        rest=body=s;
        for(auto at=s;!strncmp(at,"local ",6);){
            auto end=at+6;
            while(word(*end))end++;
            const std::string_view name(at+6,end-at-6);
            if(name.empty() || *end!='=')break;
            const auto value=end+1;
            const char c=*value;
            if(digit(c) || (c=='-' && digit(value[1]))){
                double n;
                end=number(value,n);
                if(!end || *end!=';')break;
                pieces.push_back({rest,size_t(value-rest)});names.push_back(name);numbers.push_back(n);
                rest=end;
            }
            else if(c=='"'){
                for(end=value+1;*end && *end!='"' && *end!='\n';end++)if(*end=='\\' && end[1])end++;
                if(*end!='"' || *++end!=';')break;
                fixed.push_back(name);
            }
            else if(c=='{'){
                end=tableEnd(value);
                if(!end || *end!=';')break;
                fixed.push_back(name);
            }
            else if(!strncmp(value,"nil;",4) || !strncmp(value,"true;",5) || !strncmp(value,"false;",6)){
                end=strchr(value,';');
                fixed.push_back(name);
            }
            else break;
            body=at=end+1;
        }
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
            at=size_t((i+1<pieces.size()?pieces[i+1].data():rest)-s.data())+1;
        }
        out+=s.substr(at);
        return out;
    }
    // To find a source that looks the same. Equality looks at everything.
    uint64_t hash() const {
        uint64_t h=pieces.size();
        for(auto p:pieces)mix(h,p);
        mix(h,{rest,size_t(body-rest)}); // the other settings, as many objects may differ only in the end of a long path
        mix(h,{body,strnlen(body,64)});
        return h;
    }
    // Nearly all of it, for a source that is not known.
    uint64_t whole(size_t length) const { // of the rest
        uint64_t h=hash();
        if(length<4096)mix(h,{rest,length});
        else{mix(h,{rest,2048});mix(h,{rest+length-2048,2048});}
        return h^length;
    }
private:
    std::vector<std::string_view> fixed;
    static void mix(uint64_t& h,std::string_view p){
        h=(h^p.size())*0x9e3779b97f4a7c15;
        size_t i=0;
        for(uint64_t w;i+8<=p.size();i+=8){memcpy(&w,p.data()+i,8);h=(h^w)*0x9e3779b97f4a7c15;h^=h>>29;}
        for(;i<p.size();i++)h=(h^uint8_t(p[i]))*0x100000001b3;
    }
    // Where the number ends, or null. std::from_chars takes several times as long. Both numbers of the division are exact
    // here, so it is rounded only once and gives the same.
    static const char* number(const char* p,double& to){
        static constexpr double tens[]{1,1e1,1e2,1e3,1e4,1e5,1e6,1e7,1e8,1e9,1e10,1e11,1e12,1e13,1e14,1e15};
        auto at=p+(*p=='-');
        uint64_t digits=0;
        const auto first=at;
        for(;digit(*at);at++)digits=digits*10+(*at-'0');
        ptrdiff_t after=0;
        if(*at=='.'){
            const auto point=at++;
            for(;digit(*at);at++)digits=digits*10+(*at-'0');
            after=at-point-1;
        }
        if(*at==';' && at-first<=16){ // 15 digits and the point
            to=double(int64_t(digits))/tens[after];
            if(*p=='-')to=-to;
            return at;
        }
        const auto stop=strchr(at,';');
        if(!stop)return nullptr;
        const auto got=std::from_chars(p,stop,to);
        return got.ec==std::errc()?got.ptr:nullptr;
    }
    static bool digit(char c){return c>='0' && c<='9';}
    static bool word(unsigned char c){return c=='_' || c>=0x80 || digit(c) || (c>='A' && c<='Z') || (c>='a' && c<='z');}
    // Where a table of constants ends, or null. Any other name in it may stand for one of the settings, and the numbers
    // among them change places.
    static const char* tableEnd(const char* at){
        for(int depth=0;;){
            const char c=*at;
            if(c=='}' && depth==1)return at+1;
            if(c=='{' || c=='}'){depth+=c=='{'?1:-1;at++;}
            else if(c==',' || c==' ' || (c=='-' && at[1]!='-'))at++;
            else if(word(c) || c=='.'){
                const auto from=at;
                while(word(*at) || *at=='.')at++;
                const std::string_view token(from,at-from);
                if(digit(c) || (token.size()>1 && c=='.' && digit(token[1])) || token=="nil" || token=="true" || token=="false")continue;
                if(*at!='=' || at[1]=='=')return nullptr; // not the name of a field
                at++;
            }
            else return nullptr;
        }
    }
};
template<int module>class Scripts { // one for each Lua library
public:
    static inline std::atomic<bool> on{true};
    static inline std::atomic<uint64_t> parsed{},reused{};
    static int get(lua_State* L,const char* source){
        thread_local ScriptText split;
        split.read(source);
        auto& state=stateOf(L);
        const auto hash=split.hash();
        for(auto [i,end]=state.kept.equal_range(hash);i!=end;++i)if(same(i->second,split)){
            ++reused;
            rawgeti<module>(L,registry,i->second.ref);
            return start(L,split);
        }
        ++parsed;
        const std::string_view text(source),rest=text.substr(split.rest-source);
        // Something seen for the first time may never come back.
        if(state.seen.size()>4096)state.seen.clear();
        if(state.seen.insert(split.whole(rest.size())).second)return original::loadString<module>(L,source);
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
        if(state.kept.size()>=1024 || state.bytes>(64u<<20)){
            for(auto& [_,k]:state.kept)unref<module>(L,registry,k.ref);
            state.kept.clear();
            state.bytes=0;
        }
        pushvalue<module>(L,-1);
        Kept k{ref<module>(L,registry),{split.pieces.begin(),split.pieces.end()},std::string(rest)};
        state.bytes+=text.size();
        state.kept.emplace(hash,std::move(k));
        return start(L,split);
    }
    static void forget(lua_State* L){
        std::lock_guard hold(lock);
        states.erase(topointer<module>(L,registry));
        ++forgotten;
    }
private:
    static constexpr int registry=-10000,globals=-10002;
    static constexpr const char* function="DirectPreview_numbers"; // no script has that name. lua.dll takes only ASCII
    struct Kept { int ref; std::vector<std::string> pieces; std::string rest; };
    struct State { std::unordered_multimap<uint64_t,Kept> kept; std::unordered_set<uint64_t> seen; size_t bytes=0; bool known=false; };
    static inline std::mutex lock;
    static inline std::unordered_map<const void*,std::unique_ptr<State>> states; // by the registry, which all threads of a state share
    static inline std::atomic<uint64_t> forgotten{1};
    static inline thread_local std::vector<double> given;
    static State& stateOf(lua_State* L){ // only one thread uses a state at a time
        thread_local struct { const void* registry; State* state; uint64_t at; } last{};
        const auto key=topointer<module>(L,registry);
        if(last.registry==key && last.at==forgotten)return *last.state;
        std::lock_guard hold(lock);
        auto& s=states[key];
        if(!s)s=std::make_unique<State>();
        last={key,s.get(),forgotten};
        return *s;
    }
    static bool same(const Kept& a,const ScriptText& b){
        return std::equal(a.pieces.begin(),a.pieces.end(),b.pieces.begin(),b.pieces.end(),[](const std::string& x,std::string_view y){return x==y;}) &&
            endsAs(b.rest,a.rest);
    }
    // Whether the text from at up to its zero is this one. Its length is not known, and to find it would mean reading it
    // twice. A read of 16 bytes at an address that is a multiple of 16 can go past the zero but never into another page.
    static bool endsAs(const char* at,const std::string& text){
        auto to=text.c_str();
        const auto end=to+text.size()+1; // with the zero, so that at goes no further
        for(;to!=end && reinterpret_cast<uintptr_t>(at)%16;at++,to++)if(*at!=*to)return false;
        const auto equal=[&](size_t i){
            return _mm_cmpeq_epi8(_mm_load_si128(reinterpret_cast<const __m128i*>(at+i)),_mm_loadu_si128(reinterpret_cast<const __m128i*>(to+i)));
        };
        for(;end-to>=16;at+=16,to+=16){
            if(_mm_movemask_epi8(equal(0))!=0xffff)return false;
            // Four at a time once at is a multiple of 64.
            for(;end-to>=80 && reinterpret_cast<uintptr_t>(at+16)%64==0;at+=64,to+=64)
                if(_mm_movemask_epi8(_mm_and_si128(_mm_and_si128(equal(16),equal(32)),_mm_and_si128(equal(48),equal(64))))!=0xffff)return false;
        }
        for(;to!=end;at++,to++)if(*at!=*to)return false;
        return true;
    }
    static int start(lua_State* L,ScriptText& split){
        pushvalue<module>(L,globals); // the last run may have changed it with setfenv
        setfenv<module>(L,-2);
        given.swap(split.numbers); // the function takes them before anything else runs
        return 0;
    }
    static int numbers(lua_State* L){
        if(!checkstack<module>(L,int(given.size())))return raise<module>(L,"stack overflow"); // does not come back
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
