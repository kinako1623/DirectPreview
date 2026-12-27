#pragma once
#include <climits>
#include <cwchar>
#include <string>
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
        bool negated=false,end=false;
        int least=1,most=1,capture=0;
        std::vector<Sequence> either; // a group if not empty
    };
    Sequence all;
    int groups=1;

    bool load(const wchar_t* p){
        *this={};
        return *p++==L'^' && sequence(p,all) && !*p && groups<=groupLimit;
    }
    // Only a match that starts at first counts. False leaves the answer to std::wregex.
    bool match(const wchar_t* first,const wchar_t* last,Range* out) const {
        for(int i=0;i<groups;i++)out[i]={};
        const wchar_t* end{};
        if(!run(all,0,first,last,out,nullptr,end))return false;
        out[0]={first,end};
        return true;
    }
private:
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
                if(*p==L'\\' && !wcschr(L"$/\\",*++p))return false;
                else if(p[-1]!=L'\\' && wcschr(L".*+?{}]^",*p))return false;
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
            if(*p==L'?' || *p==L'*' || *p==L'+' || *p==L'{' || (!item.either.empty() && item.most!=1))return false;
            out.push_back(std::move(item));
        }
        return true;
    }
    static bool accepts(const Item& item,wchar_t c){
        for(size_t i=0;i<item.set.size();i+=2)
            if(c>=item.set[i] && c<=item.set[i+1])return !item.negated;
        return item.negated;
    }
    // Greedy with backtracking, like ECMAScript.
    static bool run(const Sequence& items,size_t at,const wchar_t* p,const wchar_t* last,Range* out,const Outer* outer,const wchar_t*& end){
        if(at==items.size()){
            if(!outer){end=p;return true;}
            if(!outer->group.least && p==outer->start)return false; // an optional group never matches nothing
            const auto capture=outer->group.capture;
            const Range before=out[capture];
            if(capture)out[capture]={outer->start,p};
            if(run(outer->items,outer->next,p,last,out,outer->outer,end))return true;
            if(capture)out[capture]=before;
            return false;
        }
        const Item& item=items[at];
        if(item.end)return p==last && run(items,at+1,p,last,out,outer,end);
        if(item.either.empty()){
            int n=0;
            while(n<item.most && p+n!=last && accepts(item,p[n]))n++;
            for(;n>=item.least;n--)
                if(run(items,at+1,p+n,last,out,outer,end))return true;
            return false;
        }
        const Outer here{item,items,at+1,p,outer};
        for(auto& branch:item.either)
            if(run(branch,0,p,last,out,&here,end))return true;
        return !item.least && run(items,at+1,p,last,out,outer,end);
    }
};
}
