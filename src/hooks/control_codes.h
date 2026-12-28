#pragma once
#include "state.h"
#include "control_codes.hooks.h"
namespace patterns {
// The host compiles a std::wregex for every control code such as <s60>, twice per text and frame, and throws
// it away. What it compiles from a constant never changes, so compile each pattern once and hand out what
// copying a std::wregex gives: the same nodes and locale with one more reference. Matching stays the host's.
struct Regex { BYTE* root; void* collate; void* ctype; void* reserved; void** locale; };
static_assert(sizeof(Regex)==0x28);
std::atomic<bool> sharedPatterns{true};
std::span<const uint8_t> rdata;
std::mutex tagLock;
std::unordered_map<const void*,preview::TagPattern> tagPatterns; // by the root of the compiled pattern
Regex* buildRegex(Regex* out,const wchar_t* pattern){
    const auto at=reinterpret_cast<const uint8_t*>(pattern);
    if(!sharedPatterns || at<rdata.data() || at>=rdata.data()+rdata.size())return original::buildRegex(out,pattern); // .rdata only
    static std::mutex lock;
    static std::unordered_map<const wchar_t*,Regex> compiled; // about 30 patterns, kept until the host exits
    std::lock_guard hold(lock);
    auto found=compiled.find(pattern);
    if(found==compiled.end()){
        Regex made{};
        original::buildRegex(&made,pattern);
        preview::TagPattern tag;
        if(tag.load(pattern)){
            std::lock_guard tags(tagLock);
            tagPatterns.emplace(made.root,std::move(tag));
        }
        found=compiled.emplace(pattern,made).first;
    }
    *out=found->second;
    _InterlockedIncrement(reinterpret_cast<long*>(out->root+0x2c));
    static_cast<void(***)(void*)>(static_cast<void*>(out->locale))[0][1](out->locale); // _Incref
    return out;
}
bool install(avihook::Group& group,const nsb::Image& disk){
    rdata=nsb::Image::fromModule(GetModuleHandleW(nullptr))->section(".rdata");
    return add(group,disk);
}
const Feature feature{.add=install};
}
namespace tags {
std::atomic<bool> ownTags{true};
// std::regex_search on those patterns costs the host more than the rest of a control code. Fill in the same
// std::wcmatch ourselves when the pattern is a simple one and matches right where the search starts.
struct SubMatch { const wchar_t* first; const wchar_t* second; uint64_t matched; };
struct MatchResults { const wchar_t* start; uint64_t ready; SubMatch* first; SubMatch* last; SubMatch* end; SubMatch prefix,suffix,null; };
static_assert(sizeof(MatchResults)==sizeof(std::wcmatch) && sizeof(SubMatch)==sizeof(std::wcsub_match));
uint64_t searchTag(const wchar_t* first,const wchar_t* stop,MatchResults* out,const Regex* regex,UINT flags,const wchar_t* before){
    if(ownTags && out && !out->first && !flags && first==before){
        const preview::TagPattern* tag{};
        {
            std::lock_guard hold(tagLock);
            if(const auto found=tagPatterns.find(regex->root);found!=tagPatterns.end())tag=&found->second;
        }
        preview::TagPattern::Range m[preview::TagPattern::groupLimit];
        // std::wregex gives up on very long texts. Leave those to it.
        if(tag && tag->match(first,stop,m) && m[0].last-first<200){
            const auto all=static_cast<SubMatch*>(alloc(tag->groups*sizeof(SubMatch)));
            for(int i=0;i<tag->groups;i++)all[i]=m[i].first?SubMatch{m[i].first,m[i].last,1}:SubMatch{stop,stop,0};
            const auto end=m[0].last;
            *out={first,1,all,all+tag->groups,all+tag->groups,{first,first,0},{end,stop,end!=stop},{stop,stop,0}};
            return 1;
        }
    }
    return original::searchTag(first,stop,out,regex,flags,before);
}
Setting settings[]{{IDC_TAGS,L"Tags",{{"tags",&ownTags},{"patterns",&sharedPatterns}},[]{return patterns::added;}}};
const Feature feature{.add=add,.settings=settings};
}
