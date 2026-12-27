#pragma once
#include "decode.h"
#include "signature.h"
#include <array>
#include <initializer_list>
#include <iterator>
#include <map>
#include <numeric>
#include <utility>

// Finds in any build of a host what a plugin knows from one build. resolve.py writes that knowledge as a struct Known.
//
// A function is looked for by its whole body, without the operands that move with every build. If there is no such
// body, the offsets of structure members are left out too. A function found that way does what it did, but a
// structure that it uses has changed. Layout reads from the code where the members are now.
//
// If find() is told to tolerate changes, it then looks for the most similar function between the known ones before and
// behind it, lines up the instructions of both, and takes places and members from the instructions that belong together.
// Nothing tells whether such a function still does the same.
namespace avihook {
struct KnownFunction {
    uint32_t name;
    uint64_t exact,loose; // loose: 0 if another function of the known build differs only in its members
    uint32_t size;
    uint16_t firstRef,refs,firstMember,members,firstToken,tokens;
    uint8_t inputs;       // see inputs()
    uint8_t family,rank;  // how many functions of the known build are nearly the same, and which of them this is
    int16_t parent;       // -1, or the function whose operand (at, next) leads here because others have the same body
    uint32_t at,next;
};
// next: 0 for a place in the function itself, or the end of the instruction whose operand leads there. Several functions
// in a row can lead to one place.
struct KnownPlace { uint32_t name; uint16_t function; uint32_t at,next; uint16_t instruction; bool behind; }; // behind: a call
struct KnownMember { uint32_t name,offset,which; uint16_t function,first,count; };
struct KnownWitness { uint16_t at,instruction; }; // at: 0 if the offset is part of the body
enum class Match : uint8_t { none, similar, loose, exact };

// Every function with the parts that the compiler split off and put right behind it.
inline std::vector<std::span<const uint8_t>> bodies(const nsb::Image& image) {
    std::vector<std::span<const uint8_t>> all;
    const auto table=functions(image);
    for(size_t i=0;i<table.size();++i) {
        const auto unwind=image.at(table[i].UnwindData);
        if(!unwind || (*unwind&32)) continue; // a part of another function
        if(const auto code=entryBytes(image,table,i,SIZE_MAX);!code.empty()) all.push_back(code);
    }
    return all;
}

inline std::vector<Instruction> instructions(const nsb::Image& image,std::span<const RUNTIME_FUNCTION> table,uint32_t start,size_t size) {
    std::vector<Instruction> all;
    auto part=std::lower_bound(table.begin(),table.end(),start,[](const auto& f,uint32_t at){return f.BeginAddress<at;});
    for(;part!=table.end() && part->BeginAddress<start+size;++part) for(auto at=part->BeginAddress;at<part->EndAddress;at+=all.back().size) {
        all.push_back(decode(image.at(at),part->EndAddress-at));
        all.back().at=at-start;
    }
    return all;
}
// The instruction of the second function that belongs to each one of the first, or -1: the longest common subsequence.
inline std::vector<int> align(std::span<const uint16_t> a,std::span<const uint16_t> b) {
    std::vector<int> to(a.size(),-1);
    size_t head=0,tail=0;
    while(head<a.size() && head<b.size() && a[head]==b[head]){to[head]=int(head);++head;}
    while(tail<a.size()-head && tail<b.size()-head && a[a.size()-1-tail]==b[b.size()-1-tail]) {
        to[a.size()-1-tail]=int(b.size()-1-tail);
        ++tail;
    }
    const auto rows=a.size()-head-tail,columns=b.size()-head-tail;
    std::vector<uint16_t> best((rows+1)*(columns+1));
    const auto at=[&](size_t i,size_t k)->uint16_t&{return best[i*(columns+1)+k];};
    for(size_t i=rows;i--;) for(size_t k=columns;k--;)
        at(i,k)=a[head+i]==b[head+k]?uint16_t(at(i+1,k+1)+1):(std::max)(at(i+1,k),at(i,k+1));
    for(size_t i=0,k=0;i<rows && k<columns;) {
        if(a[head+i]==b[head+k]) to[head+i++]=int(head+k++);
        else if(at(i+1,k)>=at(i,k+1)) ++i;
        else ++k;
    }
    return to;
}

// A member that the code of a function uses: the function and the offset, both as in the known build. If the function
// uses that offset in more than one structure, the third number picks one of these instructions, counted from 1.
template<uint32_t function,uint32_t offset,uint32_t which=0> struct See {};

template<class Known> class Build {
    static constexpr size_t functionCount=std::size(Known::functions),placeCount=std::size(Known::places),
        memberCount=std::size(Known::members);
    static constexpr double least=0.8,lead=0.1,twin=0.9; // how similar a function has to be, how much more than the next one, or
                                                         // else how similar all the nearly equal ones are
    static constexpr int unknown=INT_MIN,disputed=INT_MIN+1;
    static constexpr uint32_t disagreed=UINT32_MAX;
    static inline const uint8_t* const base=reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    static inline std::array<uint32_t,functionCount> starts{};
    static inline std::array<Match,functionCount> matches{};
    static inline std::array<uint32_t,functionCount> sizes{};
    static inline std::array<uint32_t,placeCount> found{}; // at the first row of a name
    static inline std::array<uint16_t,placeCount> holders{};
    static inline std::array<int,memberCount> shifts{}; // how far each member has moved

    static constexpr size_t indexOf(uint32_t name) {
        size_t i=0;
        while(i<placeCount && Known::places[i].name!=name) ++i;
        return i;
    }
    static constexpr size_t indexOf(uint32_t name,uint32_t offset,uint32_t which) {
        size_t i=0;
        while(i<memberCount && (Known::members[i].name!=name || Known::members[i].offset!=offset || Known::members[i].which!=which)) ++i;
        return i;
    }
    static int32_t read(const uint8_t* p) {
        int32_t value;
        std::memcpy(&value,p,sizeof(value));
        return value;
    }
    // FNV-1a over the body without the operands that move, and without the members as well.
    static std::pair<uint64_t,uint64_t> hash(std::span<const uint8_t> code,const KnownFunction& f) {
        uint64_t exact=0xcbf29ce484222325,loose=exact;
        auto ref=std::begin(Known::refs)+f.firstRef,member=std::begin(Known::memberOperands)+f.firstMember;
        const auto lastRef=ref+f.refs,lastMember=member+f.members;
        for(uint32_t at=0;at<code.size();++at) {
            while(ref!=lastRef && at>=*ref+4u) ++ref;
            while(member!=lastMember && at>=*member+4u) ++member;
            const uint8_t byte=ref!=lastRef && at>=*ref?0:code[at];
            exact=(exact^byte)*0x100000001b3;
            loose=(loose^(member!=lastMember && at>=*member?0:byte))*0x100000001b3;
        }
        return {exact,loose};
    }

    struct Followed {
        std::vector<Instruction> code;
        std::vector<int> to;
        std::span<const uint16_t> known;
        // The instruction that belongs to a known one, if two next to it do too or there is no other like it.
        const Instruction* operator[](size_t i) const {
            if(i>=to.size() || to[i]<0) return nullptr;
            size_t from=i,until=i;
            while(from && to[from-1]==to[from]-1 && until-from<2) --from;
            while(until+1<to.size() && to[until+1]==to[until]+1 && until-from<2) ++until;
            const auto alone=[&](const auto& all,auto token){return std::count_if(all.begin(),all.end(),token)==1;};
            if(until-from<2 && !(alone(known,[&](uint16_t t){return t==known[i];}) &&
                                 alone(code,[&](const Instruction& c){return c.token==known[i];}))) return nullptr;
            return &code[to[i]];
        }
    };
    static int64_t linked(const nsb::Image& image,const KnownFunction& f) {
        return int64_t(starts[f.parent])+f.next+read(image.at(starts[f.parent]+f.at));
    }
    static std::map<size_t,Followed> follow(const nsb::Image& image,const std::vector<std::span<const uint8_t>>& all) {
        std::map<size_t,Followed> result;
        const auto table=avihook::functions(image);
        struct Decoded { std::vector<Instruction> code; std::vector<uint16_t> tokens,sorted; };
        std::vector<Decoded> decoded(all.size());
        std::array<size_t,functionCount> order;
        std::iota(order.begin(),order.end(),size_t{0});
        std::sort(order.begin(),order.end(),[](size_t a,size_t b){return Known::functions[a].name<Known::functions[b].name;});
        for(size_t n=0;n<functionCount;++n) {
            const auto index=order[n];
            if(matches[index]!=Match::none) continue;
            // The linker leaves the functions in their order.
            uint32_t low=0,high=UINT32_MAX;
            for(size_t k=n;k-- && !low;) if(matches[order[k]]!=Match::none) low=starts[order[k]];
            for(size_t k=n+1;k<functionCount && high==UINT32_MAX;++k) if(matches[order[k]]!=Match::none) high=starts[order[k]];
            const auto& f=Known::functions[index];
            const std::span<const uint16_t> known(std::data(Known::tokens)+f.firstToken,f.tokens);
            const bool called=f.parent>=0 && matches[f.parent]>=Match::loose;
            const auto caller=called?linked(image,f):0;
            std::vector<uint16_t> bag(known.begin(),known.end());
            std::sort(bag.begin(),bag.end());
            struct Candidate { double score; size_t body; std::vector<int> to; bool fits; };
            std::vector<Candidate> candidates; // in the order of their addresses
            for(size_t k=0;k<all.size();++k) {
                const auto size=all[k].size();
                if(size*3<f.size || size>size_t{3}*f.size) continue;
                const auto start=image.rva(all[k].data());
                auto& d=decoded[k];
                if(d.code.empty()) {
                    d.code=instructions(image,table,start,size);
                    for(const auto& i:d.code) d.tokens.push_back(i.token);
                    d.sorted=d.tokens;
                    std::sort(d.sorted.begin(),d.sorted.end());
                }
                std::vector<uint16_t> common;
                std::set_intersection(bag.begin(),bag.end(),d.sorted.begin(),d.sorted.end(),std::back_inserter(common));
                const auto share=[&](size_t same){return 2.0*double(same)/double(known.size()+d.code.size());};
                if(share(common.size())<least-lead) continue;
                auto to=align(known,d.tokens);
                const auto score=share(size_t(std::count_if(to.begin(),to.end(),[](int i){return i>=0;})));
                candidates.push_back({score,k,std::move(to),start>low && start<high && (!called || start==caller)});
            }
            const Candidate* best=nullptr;
            double second=0;
            for(const auto& c:candidates) if(c.fits) {
                if(best && c.score<=best->score) second=(std::max)(second,c.score);
                else {if(best) second=best->score;best=&c;}
            }
            if(best && !called && best->score-second<lead) {
                // Several are nearly the same. Count them off, if there are as many as there were.
                std::vector<const Candidate*> twins;
                for(const auto& c:candidates) if(c.score>=twin) twins.push_back(&c);
                best=twins.size()==f.family && twins[f.rank]->fits?twins[f.rank]:nullptr;
            }
            // It must also take as many arguments, or whoever calls it would pass garbage.
            if(!best || best->score<least || inputs(decoded[best->body].code)!=f.inputs) continue;
            const auto body=all[best->body];
            starts[index]=image.rva(body.data());
            sizes[index]=uint32_t(body.size());
            matches[index]=Match::similar;
            result.emplace(index,Followed{decoded[best->body].code,best->to,known});
        }
        return result;
    }

public:
    // Looks everything up. A function that is missing takes only what depends on it with it, see ready().
    static void find(const nsb::Image& image,bool tolerant=false) {
        matches.fill(Match::none);found.fill(0);shifts.fill(unknown);
        std::multimap<size_t,std::span<const uint8_t>> bySize;
        const auto all=bodies(image);
        for(const auto code:all) bySize.emplace(code.size(),code);
        for(size_t i=0;i<functionCount;++i) {
            const auto& f=Known::functions[i];
            if(f.parent>=0 && matches[f.parent]==Match::none) continue;
            const auto to=f.parent<0?0:linked(image,f);
            sizes[i]=f.size;
            uint32_t at[2]{};
            int hits[2]{};
            for(auto [it,end]=bySize.equal_range(f.size);it!=end;++it) {
                const auto start=image.rva(it->second.data());
                if(f.parent>=0 && start!=to) continue;
                const auto [exact,loose]=hash(it->second,f);
                if(exact==f.exact){at[0]=start;++hits[0];}
                else if(loose==f.loose){at[1]=start;++hits[1];}
            }
            if(hits[0]==1){starts[i]=at[0];matches[i]=Match::exact;}
            else if(!hits[0] && hits[1]==1 && f.loose){starts[i]=at[1];matches[i]=Match::loose;}
        }
        const auto followed=tolerant && std::count(matches.begin(),matches.end(),Match::none)?follow(image,all):std::map<size_t,Followed>{};
        // Ask the functions that are the same first, and similar ones only for what is still missing.
        for(const bool similar:{false,true}) for(size_t i=0,first=0;i<placeCount;++i) {
            const auto& p=Known::places[i];
            if(p.name!=Known::places[first].name) first=i;
            if(matches[p.function]==Match::none || (matches[p.function]==Match::similar)!=similar ||
               (similar && found[first] && matches[holders[first]]!=Match::similar)) continue;
            int64_t to=starts[p.function];
            if(similar && (p.at || p.next)) {
                const auto i2=followed.at(p.function)[p.instruction];
                if(!i2 || (p.next && !i2->rip && !i2->relative)) continue;
                to+=i2->at+(p.next?leadsTo(image.at(uint32_t(to)+i2->at),*i2):p.behind?i2->size:0);
            } else to+=p.next?int64_t(p.next)+read(image.at(starts[p.function]+p.at)):int64_t(p.at);
            if(to<=0 || to>=image.size() || found[first]==disagreed) continue;
            if(!found[first]) holders[first]=p.function;
            else if(found[first]!=to){found[first]=disagreed;continue;}
            found[first]=uint32_t(to);
        }
        std::replace(found.begin(),found.end(),disagreed,0u);
        for(size_t i=0;i<memberCount;++i) {
            const auto& m=Known::members[i];
            if(matches[m.function]==Match::none) continue;
            for(size_t k=0;k<m.count;++k) {
                const auto& w=Known::witnesses[m.first+k];
                int64_t now=m.offset;
                if(matches[m.function]==Match::similar) {
                    const auto i2=followed.at(m.function)[w.instruction];
                    if(!i2 || !i2->member) continue;
                    now=memberOffset(image.at(starts[m.function]+i2->at),*i2);
                } else if(w.at) now=read(image.at(starts[m.function]+w.at));
                const auto shift=int(now)-int(m.offset);
                if(shifts[i]==unknown) shifts[i]=shift;
                else if(shifts[i]!=shift) shifts[i]=disputed; // the code uses that offset in more than one structure
            }
        }
    }

    template<uint32_t name> static const uint8_t* at() {
        constexpr auto i=indexOf(name);
        static_assert(i<placeCount,"Run resolve.py");
        return base+found[i];
    }
    static uint32_t rva(uint32_t name){const auto i=indexOf(name);return i<placeCount?found[i]:0;}
    static Match match(uint32_t name){const auto i=indexOf(name);return i<placeCount && found[i]?matches[holders[i]]:Match::none;}
    static std::vector<uint32_t> functions(Match how) {
        std::vector<uint32_t> names;
        for(size_t i=0;i<functionCount;++i) if(matches[i]==how) names.push_back(Known::functions[i].name);
        return names;
    }

    // Whether the running host has the functions that hold these places, in memory as in its file. Ask for every name
    // before using it. Match::exact also rules out that a structure used there has changed, and Match::similar takes
    // functions that find() has only guessed.
    static bool ready(const nsb::Image& file,std::initializer_list<uint32_t> names,Match worst=Match::loose) {
        const auto text=file.section(".text");
        const auto same=[&](uint32_t rva,size_t size){return !std::memcmp(file.at(rva),base+rva,size);};
        return std::all_of(names.begin(),names.end(),[&](uint32_t name) {
            const auto i=indexOf(name);
            if(i==placeCount || !found[i]) return false;
            const auto f=holders[i];
            if(matches[f]<worst || !same(starts[f],sizes[f])) return false;
            const auto code=file.at(found[i]);
            return code<text.data() || code+32>text.data()+text.size() || same(found[i],32);
        });
    }

    // Where the members of a structure are that the plugin reads itself. Name for each offset a function that uses it,
    // or one below and one above: if both have moved by the same distance, so has everything between them.
    // Offsets below 0x80 are part of the body, so if one of them moves, only a tolerant find() gets the function.
    template<class...> struct Layout;
    template<uint32_t... function,uint32_t... seen,uint32_t... which> struct Layout<See<function,seen,which>...> {
    private:
        static_assert(((indexOf(function,seen,which)<memberCount) && ...),"Run resolve.py");
        struct Used { uint32_t offset; uint32_t* now; };
        static std::vector<Used>& used(){static std::vector<Used> all;return all;}
        template<uint32_t offset> struct Slot {
            static inline uint32_t now=offset;
            static inline const bool listed=(used().push_back({offset,&now}),true);
        };
    public:
        template<uint32_t offset> static uint32_t at() {
            static_assert(((seen<=offset) || ...) && ((seen>=offset) || ...),"Name a member on each side of this offset");
            (void)&Slot<offset>::listed;
            return Slot<offset>::now;
        }
        // Updates at() to the build that find() looked at. False if the code does not settle one of the offsets.
        static bool sound() {
            const std::pair<uint32_t,int> all[]{{seen,shifts[indexOf(function,seen,which)]}...};
            for(const auto& [offset,now]:used()) {
                uint32_t below=0,above=UINT32_MAX;
                for(const auto& [at,shift]:all) if(shift!=unknown) {
                    if(at<=offset) below=(std::max)(below,at);
                    if(at>=offset) above=(std::min)(above,at);
                }
                if(!below || above==UINT32_MAX) return false;
                int moved=unknown;
                for(const auto& [at,shift]:all) if((at==below || at==above) && shift!=unknown) {
                    if(shift==disputed || (moved!=unknown && moved!=shift)) return false;
                    moved=shift;
                }
                *now=offset+moved;
            }
            return true;
        }
    };
};
}
