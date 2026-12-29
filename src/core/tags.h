#pragma once
#include <windows.h>
#include <emmintrin.h>
#include <algorithm>
#include <climits>
#include <cstdint>
#include <cwchar>
#include <string>
#include <string_view>
#include <vector>

namespace preview {
// Matches the host's own patterns for text control codes, such as ^#([^,>]*)?(?:,([^,>]*))?>, with the result
// std::wregex gives but without its cost. Knows only the syntax these patterns use; load() refuses the rest.
struct TagPattern {
    static constexpr int groupLimit=8;
    struct Range { const wchar_t* first{}; const wchar_t* last{}; };
    struct Item;
    using Sequence=std::vector<Item>;
    struct Item {
        std::wstring set;            // pairs of first and last character
        uint64_t ascii[2]{};         // which of the first 128 characters it takes
        bool negated=false,end=false;
        int least=1,most=1,capture=0;
        std::vector<Sequence> either; // a group if not empty
    };
    Sequence all;
    int groups=1;
    // The same in steps without a way back. They go the way run() tries first, so what they match is the answer.
    // sure: the next character always tells which way to go, so there is no other way to try either
    enum class Kind : BYTE { take,maybe,open,close,end };
    struct Step { UINT set; Kind kind; BYTE least,most,to; }; // set: a bit in takes. to: a group, or the step to go on with. most: 255 is no limit
    std::vector<Step> steps;
    bool sure=true;
    bool simple=false,lazy=false; // simple: match() knows the pattern. lazy: it has something that takes as little as it can
    wchar_t opening=0;            // what a pattern that is not simple has to begin with, if that is clear
    UINT takes[129]{},sets=0; // by character: the sets it is in. The last is for all characters after ASCII

    // False if it cannot be of use.
    bool load(const wchar_t* text){
        *this={};
        auto p=text;
        if(*p++!=L'^')return false;
        simple=sequence(p,all) && !*p && groups<=groupLimit;
        if(simple && !straight(all,{}))steps.clear();
        // straight() does not know that a match may end anywhere, or in front of a line break where there is a $.
        const auto last=all.empty()?nullptr:&all.back();
        if(!last || (!last->end && (last->least!=last->most || !last->either.empty())) || (lazy && last->end))sure=false;
        if(lazy && (steps.empty() || !sure))simple=false; // only the same if there is one way to go
        if(simple)return true;
        *this={};
        if(text[1] && text[2] && !wcschr(L"\\.([$^*+?{}|)]",text[1]) && !wcschr(L"*?{",text[2]) && !choice(text))opening=text[1];
        return opening!=0;
    }
    // Only a match that starts at first counts. After false never() tells whether std::wregex could still find one.
    bool match(const wchar_t* first,const wchar_t* last,Range* out) const {
        // The host tries one pattern after the other. Most differ in the first character.
        if(!simple)return false;
        if(!steps.empty() && steps[0].least && (first==last || !in(steps[0],*first)))return false;
        for(int i=0;i<groups;i++)out[i]={};
        const wchar_t* end{};
        if(!steps.empty()){
            end=follow(first,last,out);
            if(end)out[0]={first,end};
            if(end || sure)return end!=nullptr;
            for(int i=0;i<groups;i++)out[i]={};
        }
        if(!run(all,0,first,last,out,nullptr,end))return false;
        out[0]={first,end};
        return true;
    }
    // std::wregex lets ^ and $ also match at a line break. In a very long text it may give up with an error instead,
    // but not if the first character is wrong already.
    bool never(const wchar_t* first,const wchar_t* last) const {
        const bool wrong=first!=last && (steps.empty()?opening && *first!=opening:steps[0].least && !in(steps[0],*first));
        if(!wrong && (!simple || last-first>=200))return false;
        const auto same=[](__m128i v,int c){return _mm_cmpeq_epi16(v,_mm_set1_epi16(short(c)));};
        for(;last-first>=8;first+=8){
            const __m128i v=_mm_loadu_si128(reinterpret_cast<const __m128i*>(first));
            if(_mm_movemask_epi8(_mm_or_si128(_mm_or_si128(same(v,L'\n'),same(v,L'\r')),same(_mm_or_si128(v,_mm_set1_epi16(1)),0x2029))))return false;
        }
        for(;first!=last;first++)if(*first==L'\n' || *first==L'\r' || (*first|1)==0x2029)return false;
        return true;
    }
private:
    // Whether the pattern has a | outside of its groups.
    static bool choice(const wchar_t* p){
        for(int depth=0;*p;p++){
            if(*p==L'\\' && p[1])p++;
            else if(*p==L'[')return true; // not looked into
            else if(*p==L'(')depth++;
            else if(*p==L')')depth--;
            else if(*p==L'|' && !depth)return true;
        }
        return false;
    }
    // Where the match ends, or null.
    const wchar_t* follow(const wchar_t* p,const wchar_t* last,Range* out) const {
        for(const Step *s=steps.data(),*const stop=s+steps.size();s<stop;s++)switch(s->kind){
            case Kind::take:{
                if(s->most==1){ // most of them
                    if(p!=last && in(*s,*p))p++;
                    else if(s->least)return nullptr;
                    break;
                }
                const auto from=p;
                while(p!=last && in(*s,*p) && (s->most==255 || p-from<s->most))p++;
                if(p-from<s->least)return nullptr;
                break;
            }
            case Kind::maybe: if(p==last || !in(*s,*p))s=steps.data()+s->to-1;break;
            case Kind::open: out[s->to].first=p;break;
            case Kind::close: out[s->to].last=p;break;
            case Kind::end: if(p!=last)return nullptr;
        }
        return p;
    }
    struct Set { uint64_t ascii[2]{}; bool more=false; }; // more: every character after ASCII
    static void add(Set& a,const Set& b){a.ascii[0]|=b.ascii[0];a.ascii[1]|=b.ascii[1];a.more|=b.more;}
    static bool meet(const Set& a,const Set& b){return (a.ascii[0]&b.ascii[0]) || (a.ascii[1]&b.ascii[1]) || (a.more && b.more);}
    static Set setOf(const Item& item){return {{item.ascii[0],item.ascii[1]},item.negated};}
    // What can come first in the items from at on, with what follows them. empty: whether they can all be left out.
    static Set begin(const Sequence& items,size_t at,Set follow,bool* empty=nullptr){
        Set s;
        for(;at<items.size();at++){
            const Item& item=items[at];
            bool skip=!item.least;
            if(item.end)skip=false;
            else if(item.either.empty())add(s,setOf(item));
            else for(auto& branch:item.either){bool none;add(s,begin(branch,0,{},&none));skip|=none;}
            if(!skip){if(empty)*empty=false;return s;}
        }
        add(s,follow);
        if(empty)*empty=true;
        return s;
    }
    bool step(Kind kind,const Set& set,int least=0,int most=0,int to=0){
        if(sets==32 || least>200 || (most>200 && most!=INT_MAX) || steps.size()>200)return false;
        for(int c=0;c<129;c++)if(c<128?set.ascii[c/64]>>c%64&1:set.more)takes[c]|=1u<<sets;
        const bool any=kind==Kind::take || kind==Kind::maybe;
        steps.push_back({any?1u<<sets:0,kind,BYTE(least),BYTE(std::min(most,255)),BYTE(to)});
        sets+=any;
        return true;
    }
    // False if steps cannot say it.
    bool straight(const Sequence& items,const Set& follow){
        for(size_t at=0;at<items.size();at++){
            const Item& item=items[at];
            const Set rest=begin(items,at+1,follow);
            for(size_t i=0;i<item.set.size();i++)if(item.set[i]>=128)return false;
            if(item.end){if(!step(Kind::end,{}))return false;}
            else if(item.either.empty()){
                if(item.least!=item.most && meet(setOf(item),rest))sure=false; // it could stop here or go on
                if(!step(Kind::take,setOf(item),item.least,item.most))return false;
            }
            else{
                Set first;
                for(auto& branch:item.either)add(first,begin(branch,0,{}));
                const size_t skip=steps.size();
                if(!item.least && meet(first,rest))sure=false;
                if(!item.least && !step(Kind::maybe,first))return false;
                if(item.capture && !step(Kind::open,{},0,0,item.capture))return false;
                if(item.either.size()==1){if(!straight(item.either[0],rest))return false;}
                else{ // one character out of several
                    for(auto& branch:item.either)if(branch.size()!=1 || !branch[0].either.empty() || branch[0].end || branch[0].least!=1 || branch[0].most!=1)return false;
                    if(!step(Kind::take,first,1,1))return false;
                }
                if(item.capture && !step(Kind::close,{},0,0,item.capture))return false;
                if(!item.least)steps[skip].to=BYTE(steps.size());
            }
        }
        return true;
    }
    bool in(const Step& s,wchar_t c) const {return takes[c<128?c:128]&s.set;}
    struct Outer { const Item& group; const Sequence& items; size_t next; const wchar_t* start; const Outer* outer; };

    bool sequence(const wchar_t*& p,Sequence& out){
        while(*p && *p!=L')' && *p!=L'|'){
            Item item;
            if(*p==L'('){
                p++;
                if(*p==L'?'){
                    if(p[1]!=L':')return false;
                    p+=2;
                }
                else item.capture=groups++;
                do{
                    item.either.emplace_back();
                    if(!sequence(p,item.either.back()))return false;
                }while(*p==L'|' && p++);
                if(*p++!=L')')return false;
            }
            else if(*p==L'['){
                if(*++p==L'^'){item.negated=true;p++;}
                while(*p!=L']'){
                    if(!*p || *p==L'\\' || *p==L'[')return false;
                    const bool range=p[1]==L'-' && p[2] && p[2]!=L']';
                    item.set+={*p,range?p[2]:*p};
                    p+=range?3:1;
                }
                p++;
            }
            else if(*p==L'$'){item.end=true;p++;}
            else{
                const bool escaped=*p==L'\\';
                if(escaped?!wcschr(L"$/\\",*++p):wcschr(L".*+?{}]^",*p)!=nullptr)return false;
                if(!*p)return false;
                item.set={*p,*p};
                p++;
            }
            if(*p==L'?'){item.least=0;p++;}
            else if(*p==L'*'){item.least=0;item.most=INT_MAX;p++;}
            else if(*p==L'+'){item.most=INT_MAX;p++;}
            else if(*p==L'{'){
                if(p[1]<L'1' || p[1]>L'9' || p[2]!=L'}')return false;
                item.least=item.most=p[1]-L'0';
                p+=3;
            }
            if(*p==L'?' && item.most!=1 && item.either.empty()){lazy=true;p++;}
            if(*p==L'?' || *p==L'*' || *p==L'+' || *p==L'{' || (!item.either.empty() && item.most!=1))return false;
            for(wchar_t c=0;c<128;c++)item.ascii[c/64]|=uint64_t(inSet(item,c)!=item.negated)<<c%64;
            out.push_back(std::move(item));
        }
        return true;
    }
    static bool inSet(const Item& item,wchar_t c){
        for(size_t i=0;i<item.set.size();i+=2)if(c>=item.set[i] && c<=item.set[i+1])return true;
        return false;
    }
    static bool accepts(const Item& item,wchar_t c){return c<128?item.ascii[c/64]>>c%64&1:inSet(item,c)!=item.negated;}
    // Greedy with backtracking, like ECMAScript.
    static bool run(const Sequence& items,size_t at,const wchar_t* p,const wchar_t* last,Range* out,const Outer* outer,const wchar_t*& end){
        for(;at<items.size();at++){
            const Item& item=items[at];
            if(item.end){
                if(p!=last)return false;
            }
            else if(item.either.empty()){
                int n=0;
                while(n<item.most && p+n!=last && accepts(item,p[n]))n++;
                if(n<item.least)return false;
                for(;n>item.least;n--)
                    if(run(items,at+1,p+n,last,out,outer,end))return true;
                p+=n;
            }
            else{
                const Outer here{item,items,at+1,p,outer};
                for(auto& branch:item.either)
                    if(run(branch,0,p,last,out,&here,end))return true;
                if(item.least)return false;
            }
        }
        if(!outer){end=p;return true;}
        if(!outer->group.least && p==outer->start)return false; // an optional group never matches nothing
        const auto capture=outer->group.capture;
        const Range before=out[capture];
        if(capture)out[capture]={outer->start,p};
        if(run(outer->items,outer->next,p,last,out,outer->outer,end))return true;
        if(capture)out[capture]=before;
        return false;
    }
};
// What every match of a compiled std::wregex begins with, if that is plain text. For the patterns that the host compiles
// before we are there. root: the first member of the regex.
inline std::wstring_view beginning(const void* root){
    struct Node { const void* functions; int kind,flags; const Node *next,*previous; };
    struct Root : Node { UINT options; };
    struct Choice : Node { const Node *end,*other; };
    struct Text : Node { int room,size; const wchar_t* text; };
    constexpr int start=20,whole=13,choice=16,plain=6; // whole: the group for all of the match
    constexpr UINT translated=0x900;         // icase, collate
    const auto top=static_cast<const Root*>(root);
    if(!top || top->kind!=start || (top->options&translated) || !top->next || top->next->kind!=whole)return {};
    auto first=top->next->next;
    if(first && first->kind==choice && !static_cast<const Choice*>(first)->other)first=first->next; // the host's library puts one around everything
    if(!first || first->kind!=plain)return {};
    const auto text=static_cast<const Text*>(first);
    return text->size>0 && text->size<=text->room?std::wstring_view(text->text,text->size):std::wstring_view();
}
}
