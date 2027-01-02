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
// If the table was written with --tolerant, find() then looks for the most similar function between the known ones before and
// behind it, lines up the instructions of both, and takes places and members from the instructions that belong together.
// A text that only one function holds and the name of a class lead to a few functions, whatever their bodies are like by
// now, and so does the place between functions that have not changed. Among those, less has to be similar. Nothing tells whether such a function still does the same.
namespace avihook {
struct KnownFunction {
    uint32_t name;        // the same in several rows if newer builds have it in another form
    uint64_t exact,loose; // loose: 0 if another function of the known build differs only in its members
    uint32_t size;
    uint16_t firstRef,refs,firstMember,members,firstToken,tokens;
    uint8_t inputs;       // see inputs()
    uint8_t family,rank;  // how many functions of the known build are nearly the same, and which of them this is
    int16_t parent;       // -1, or the function whose operand (at, next) leads here because others have the same body
    uint32_t at,next;
    uint8_t newer;        // 0, or a higher number for a form from a newer build
};
// next: 0 for a place in the function itself, or the end of the instruction whose operand leads there. Several functions
// in a row can lead to one place.
struct KnownPlace { uint32_t name; uint16_t function; uint32_t at,next; uint16_t instruction; bool behind; }; // behind: a call
// here: the offset in the build that this row was made from. Rows for other forms of the function follow the first one.
struct KnownMember { uint32_t name,offset,which,here; uint16_t function,first,count; };
struct KnownWitness { uint16_t at,instruction; }; // at: 0 if the offset is part of the body
enum class Match : uint8_t { none, similar, loose, exact };
// The function holds a text that no other one does, or is called by the one that does, or is in the table of virtual functions
// of the class with that name. These two lead to one function: an instruction of any function that is still the same, and a
// place in such a table that is still as long.
enum class Clue : uint8_t { holds, called, listed, aimed, placed };
// text: see textHash(), or Bodies::key() of the function with the instruction. rival: how similar another function is that the
// clue also leads to, in percent. size, at: of that function and of the instruction in it, or of the table.
struct KnownClue { uint64_t text; uint32_t function; Clue how; uint8_t rival; uint32_t size,at; };
struct Few { std::vector<size_t> bodies; double rival; }; // what a clue leads to
// The functions before and behind one, the nearest first: see Bodies::key(). 0 if others have the same key.
struct KnownAround { uint32_t function,keys[2][8]; };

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

// FNV-1a over a text up to its end, with characters of 1 or 2 bytes, or 0 if it is too short or too long to tell anything.
inline uint64_t textHash(const nsb::Image& image,int64_t rva,size_t unit) {
    uint64_t hash=0xcbf29ce484222325;
    for(size_t n=0;n<400 && rva>0 && rva+int64_t(n+unit)<=image.size();n+=unit) {
        const auto p=image.at(uint32_t(rva+n));
        if(!p[0] && !p[unit-1]) return n<6?0:hash;
        for(size_t k=0;k<unit;++k) hash=(hash^p[k])*0x100000001b3;
    }
    return 0;
}

// What a tolerant search knows about a function, see describe().
struct KnownBody {
    uint32_t size;
    uint8_t inputs;      // see inputs() in decode.h
    uint8_t family,rank; // how many functions of the known build are nearly the same, and which of them this is
    std::span<const uint16_t> tokens;
};
struct Followed {
    uint32_t start,size;
    std::vector<Instruction> code;
    std::vector<int> to;
    std::span<const uint16_t> known;
    // The instruction that belongs to a known one, if two next to it do too or there is no other like it.
    const Instruction* operator[](size_t i) const {
        if(i>=to.size() || to[i]<0) return nullptr;
        size_t from=i,until=i;
        while(from && to[from-1]>=0 && to[from-1]==to[from]-1 && until-from<2) --from;
        while(until+1<to.size() && to[until+1]==to[until]+1 && until-from<2) ++until;
        const auto alone=[&](const auto& all,auto token){return std::count_if(all.begin(),all.end(),token)==1;};
        if(until-from<2 && !(alone(known,[&](uint16_t t){return t==known[i];}) &&
                             alone(code,[&](const Instruction& c){return c.token==known[i];}))) return nullptr;
        return &code[to[i]];
    }
};
class Bodies {
    struct Decoded { std::vector<Instruction> code; std::vector<uint16_t> tokens,sorted; uint32_t key; };
    struct Candidate { double score; size_t body; std::vector<int> to; };
    std::vector<Decoded> decoded;
    std::span<const RUNTIME_FUNCTION> table;
    // How similar a function has to be, how much more than the next one, or else how similar all the nearly equal ones are.
    // hinted: how similar it has to be if a clue leads to it. It also has to lead over what was there besides it.
    static constexpr double least=0.8,lead=0.1,twin=0.9,hinted=0.5;

    // In the order of their addresses. few: only these.
    std::vector<Candidate> candidates(uint32_t size,std::span<const uint16_t> known,double worst,const std::vector<size_t>* few=nullptr) {
        std::vector<Candidate> found;
        std::vector<uint16_t> bag(known.begin(),known.end());
        std::sort(bag.begin(),bag.end());
        for(size_t n=0;n<(few?few->size():all.size());++n) {
            const auto k=few?(*few)[n]:n;
            if(all[k].size()*3<size || all[k].size()>size_t{3}*size) continue;
            const auto& d=decode(k);
            std::vector<uint16_t> common;
            std::set_intersection(bag.begin(),bag.end(),d.sorted.begin(),d.sorted.end(),std::back_inserter(common));
            const auto share=[&](size_t same){return 2.0*double(same)/double(known.size()+d.code.size());};
            if(share(common.size())<worst) continue;
            auto to=align(known,d.tokens);
            const auto score=share(size_t(std::count_if(to.begin(),to.end(),[](int i){return i>=0;})));
            if(score>=worst) found.push_back({score,k,std::move(to)});
        }
        return found;
    }
    const Decoded& decode(size_t k) {
        auto& d=decoded[k];
        if(d.code.empty()) {
            d.code=instructions(image,table,image.rva(all[k].data()),all[k].size());
            for(const auto& i:d.code) d.tokens.push_back(i.token);
            d.sorted=d.tokens;
            std::sort(d.sorted.begin(),d.sorted.end());
            uint64_t hash=0xcbf29ce484222325;
            const auto mix=[&](uint64_t value){hash=(hash^value)*0x100000001b3;};
            for(const auto& i:d.code) {
                mix(i.token);
                if(i.dispSize==1) mix(all[k][i.at+i.disp]);
            }
            d.key=(std::max)(uint32_t(hash^hash>>32),1u);
        }
        return d;
    }
public:
    const nsb::Image& image;
    const std::vector<std::span<const uint8_t>> all;

    explicit Bodies(const nsb::Image& host):table(functions(host)),image(host),all(bodies(host)){decoded.resize(all.size());}
    // The number of the function that starts there, or has that address in it, or nothing.
    std::optional<size_t> index(uint64_t rva,bool inside=false) const {
        const auto next=std::upper_bound(all.begin(),all.end(),rva,[&](uint64_t at,auto code){return at<image.rva(code.data());});
        if(next==all.begin()) return std::nullopt;
        const auto from=rva-image.rva(next[-1].data());
        if(inside?from>=next[-1].size():from!=0) return std::nullopt;
        return size_t(next-all.begin()-1);
    }
    // Where the instruction at an offset leads to, if the function with that key and size is still there.
    std::optional<size_t> aim(uint64_t key,uint32_t size,uint32_t at) {
        std::optional<size_t> from;
        for(size_t k=0;k<all.size();++k) if(all[k].size()==size && decode(k).key==key) {
            if(from) return std::nullopt;
            from=k;
        }
        if(from) for(const auto& i:decode(*from).code) if(i.at==at && (i.relative || i.rip))
            return index(uint64_t(image.rva(all[*from].data())+at+leadsTo(&all[*from][at],i)));
        return std::nullopt;
    }
    std::vector<size_t> calledBy(size_t k) {
        std::vector<size_t> called;
        const auto start=image.rva(all[k].data());
        for(const auto& i:decode(k).code) if(i.call && i.relative)
            if(const auto to=index(uint64_t(start+i.at+leadsTo(image.at(start+i.at),i))); to && std::find(called.begin(),called.end(),*to)==called.end()) called.push_back(*to);
        return called;
    }
    // The function that stands where the known one stood: as far behind one that is the same as there as before another one.
    std::optional<size_t> between(const KnownAround& known,uint32_t low,uint32_t high) {
        const auto first=index(low).value_or(0),end=index(high).value_or(all.size()-1)+1; // which is 0 if there are no functions
        std::optional<size_t> here[2];
        for(const size_t behind:{0,1}) for(size_t n=0;n<8 && !here[behind];++n) if(known.keys[behind][n]) {
            size_t found=0,at=0;
            for(auto k=first;k<end && found<2;++k) if(decode(k).key==known.keys[behind][n]){++found;at=k;}
            if(found==1) here[behind]=behind?at-n-1:at+n+1;
        }
        return here[0]==here[1]?here[0]:std::nullopt;
    }
    // The function between two addresses that is most like the known one. If another one calls it, only the one at that address.
    // Each clue names a few functions, and the most similar of these has to be the same.
    std::optional<Followed> similar(const KnownBody& f,uint32_t low=0,uint32_t high=UINT32_MAX,int64_t only=0,
                                    const std::vector<Few>& clues={}) {
        const auto found=candidates(f.size,f.tokens,least-lead);
        const auto fits=[&](const Candidate& c){const auto at=image.rva(all[c.body].data());return at>low && at<high && (!only || at==only);};
        const Candidate* best=nullptr;
        double second=0;
        for(const auto& c:found) if(fits(c)) {
            if(best && c.score<=best->score) second=(std::max)(second,c.score);
            else {if(best) second=best->score;best=&c;}
        }
        if(best && !only && (f.family>1 || best->score-second<lead)) {
            // Several are nearly the same, now or in the known build: the right one may have changed more than its twin.
            // Count them off, if there are as many as there were.
            std::vector<const Candidate*> twins;
            for(const auto& c:found) if(c.score>=twin) twins.push_back(&c);
            best=twins.size()==f.family && fits(*twins[f.rank])?twins[f.rank]:nullptr;
        }
        // It must also take as many arguments, or whoever calls it would pass garbage.
        const auto takes=[&](const Candidate& c){return inputs(decoded[c.body].code)==f.inputs;};
        if(best && (best->score<least || !takes(*best))) best=nullptr;
        std::vector<Candidate> hints;
        hints.reserve(clues.size());
        for(const auto& few:clues) {
            auto some=candidates(f.size,f.tokens,hinted-lead,&few.bodies);
            std::sort(some.begin(),some.end(),[](auto& a,auto& b){return a.score>b.score;});
            if(some.empty() || some[0].score<(std::max)(hinted,few.rival+lead) || (some.size()>1 && some[0].score-some[1].score<lead) || !takes(some[0])) continue;
            if(!fits(some[0]) || (best && best->body!=some[0].body)) return std::nullopt;
            hints.push_back(std::move(some[0]));
            best=&hints.back();
        }
        if(!best) return std::nullopt;
        return Followed{image.rva(all[best->body].data()),uint32_t(all[best->body].size()),decoded[best->body].code,best->to,f.tokens};
    }
    // What to know about a function to find it with similar(). The tokens stay here.
    KnownBody describe(uint32_t rva) {
        const auto body=index(rva);
        if(!body) throw std::runtime_error("RVA is not the start of a function");
        const auto& d=decode(*body);
        KnownBody f{uint32_t(all[*body].size()),inputs(d.code),0,0,d.tokens};
        const auto twins=candidates(f.size,f.tokens,twin);
        if(twins.size()<256) for(const auto& c:twins) {
            if(c.body==*body) f.rank=f.family;
            ++f.family;
        }
        return f;
    }
};
// Where the known texts and classes lead to in a build.
class Clues {
    Bodies& bodies;
    std::span<const KnownClue> known;
    std::map<uint64_t,std::vector<size_t>> holders;
    std::map<uint64_t,std::vector<std::vector<std::optional<size_t>>>> tables;

    template<class T> T read(uint32_t rva) const {T value;std::memcpy(&value,bodies.image.at(rva),sizeof(T));return value;}
    static void add(std::vector<size_t>& to,std::optional<size_t> body) {
        if(body && std::find(to.begin(),to.end(),*body)==to.end()) to.push_back(*body);
    }
public:
    Clues(Bodies& all,std::span<const KnownClue> clues):bodies(all),known(clues) {
        for(const auto& c:known) {
            if(c.how==Clue::holds || c.how==Clue::called) holders[c.text];
            if(c.how==Clue::listed || c.how==Clue::placed) tables[c.text];
        }
        const auto& image=bodies.image;
        const auto code=image.section(".text"),data=image.section(".rdata");
        // lea register,[rip+x]. What only looks like one leads to no text that is known.
        for(size_t i=0;i+7<=code.size();++i) if((code[i]&0xFB)==0x48 && code[i+1]==0x8D && (code[i+2]&0xC7)==5) {
            const auto at=image.rva(code.data())+uint32_t(i);
            const auto to=int64_t(at)+7+read<int32_t>(at+3);
            for(const size_t unit:{1,2}) if(const auto text=textHash(image,to,unit);text) if(const auto it=holders.find(text);it!=holders.end()) add(it->second,bodies.index(at,true));
        }
        if(data.size()<24) return;
        // Before a table of virtual functions is a pointer to a record of the class, which knows its own address.
        const auto first=image.rva(data.data()),last=first+uint32_t(data.size());
        std::map<uint64_t,uint64_t> classes;
        const auto base=reinterpret_cast<const IMAGE_NT_HEADERS64*>(image.at(read<IMAGE_DOS_HEADER>(0).e_lfanew))->OptionalHeader.ImageBase;
        for(auto at=first;at+24<=last;at+=4) if(read<uint32_t>(at)==1 && read<uint32_t>(at+20)==at)
            if(const auto text=textHash(image,int64_t(read<uint32_t>(at+12))+16,1);text && tables.count(text)) classes[base+at]=text;
        for(auto at=first;at+8<=last;at+=8) if(const auto it=classes.find(read<uint64_t>(at));it!=classes.end()) {
            auto& table=tables[it->second].emplace_back();
            for(auto slot=at+8;slot+8<=last;slot+=8) {
                const auto to=read<uint64_t>(slot)-base;
                if(to-image.rva(code.data())>=code.size()) break;
                table.push_back(bodies.index(to));
            }
        }
    }
    // A few functions for each clue, and the one in question should be among them.
    std::vector<Few> of(uint32_t function) {
        std::vector<Few> few;
        for(const auto& c:known) if(c.function==function) {
            std::vector<size_t> to;
            if(c.how==Clue::aimed) add(to,bodies.aim(c.text,c.size,c.at));
            else if(c.how==Clue::holds || c.how==Clue::called) {
                const auto& found=holders[c.text];
                if(found.size()==1) to=c.how==Clue::holds?found:bodies.calledBy(found[0]);
            } else for(const auto& table:tables[c.text]) for(size_t n=0;n<table.size();++n)
                if(c.how==Clue::listed || (table.size()==c.size && n==c.at)) add(to,table[n]);
            if(c.how!=Clue::placed || to.size()==1) few.push_back({std::move(to),c.rival/100.});
        }
        return few;
    }
};
// For code that AviHook generates: the pattern of the function that is most like one of the known ones, or nothing.
inline std::string similarPattern(const nsb::Image& image,std::initializer_list<KnownBody> known) try {
    Bodies all(image);
    uint32_t rva=0;
    for(const auto& f:known) if(const auto found=all.similar(f)) {
        if(rva && rva!=found->start) return {};
        rva=found->start;
    }
    return rva?derive({{image,rva}}):std::string{};
} catch(const std::exception&) {return {};}

// A member that the code of a function uses: the function and the offset, both as in the known build. If the function
// uses that offset in more than one structure, the third number picks one of these instructions, counted from 1.
template<uint32_t function,uint32_t offset,uint32_t which=0> struct See {};

template<class T> T& member(const void* object,uint32_t at){return *reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(object)+at);}

template<class Known> class Build {
    static constexpr size_t functionCount=std::size(Known::functions),placeCount=std::size(Known::places),
        memberCount=std::size(Known::members);
    static constexpr int unknown=INT_MIN,disputed=INT_MIN+1;
    static constexpr uint32_t disagreed=UINT32_MAX;
    static inline const uint8_t* const base=reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    static inline std::array<uint32_t,functionCount> starts{};
    static inline std::array<Match,functionCount> matches{};
    static inline std::array<uint32_t,functionCount> sizes{};
    static inline std::array<uint32_t,placeCount> found{}; // at the first row of a name
    static inline std::array<uint16_t,placeCount> holders{};
    static inline std::array<int,memberCount> shifts{}; // how far each member has moved, at its first row
    static inline std::array<uint16_t,memberCount> seers{};
    static inline std::vector<uint32_t> leant; // see guessesUsed()

    static void lean(size_t row) {
        const auto name=Known::functions[row].name;
        if(matches[row]==Match::similar && std::find(leant.begin(),leant.end(),name)==leant.end()) leant.push_back(name);
    }

    static constexpr size_t indexOf(uint32_t name) {
        size_t i=0;
        while(i<placeCount && Known::places[i].name!=name) ++i;
        return i;
    }
    // The row of a function that has been found, in any of its forms, or the first one.
    static size_t rowOf(uint32_t name) {
        size_t row=functionCount;
        for(size_t i=functionCount;i--;) if(Known::functions[i].name==name && (row==functionCount || matches[i]!=Match::none || matches[row]==Match::none)) row=i;
        return row;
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

    static int64_t linked(const nsb::Image& image,const KnownFunction& f) {
        return int64_t(starts[f.parent])+f.next+read(image.at(starts[f.parent]+f.at));
    }
    static std::map<size_t,Followed> follow(Bodies& bodies,std::span<const uint32_t> refused) {
        std::map<size_t,Followed> result;
        Clues clues(bodies,Known::clues);
        std::array<size_t,functionCount> order;
        std::iota(order.begin(),order.end(),size_t{0});
        // Of several forms the newest comes first, and the one from the oldest build last.
        std::stable_sort(order.begin(),order.end(),[](size_t a,size_t b) {
            const auto &f=Known::functions[a],&g=Known::functions[b];
            return f.name!=g.name?f.name<g.name:f.newer>g.newer;
        });
        for(size_t n=0;n<functionCount;++n) {
            const auto index=order[n];
            const auto name=Known::functions[index].name;
            if(matches[rowOf(name)]!=Match::none || std::find(refused.begin(),refused.end(),name)!=refused.end()) continue;
            // The linker leaves the functions in their order.
            uint32_t low=0,high=UINT32_MAX;
            for(size_t k=n;k-- && !low;) if(matches[order[k]]!=Match::none) low=starts[order[k]];
            for(size_t k=n+1;k<functionCount && high==UINT32_MAX;++k) if(matches[order[k]]!=Match::none) high=starts[order[k]];
            const auto& f=Known::functions[index];
            const bool called=f.parent>=0 && matches[f.parent]>=Match::loose;
            auto hints=clues.of(name);
            const auto around=std::find_if(std::begin(Known::around),std::end(Known::around),[&](auto& a){return a.function==name;});
            if(around!=std::end(Known::around)) if(const auto at=bodies.between(*around,low,high)) hints.push_back({{*at},0});
            auto like=bodies.similar({f.size,f.inputs,f.family,f.rank,{std::data(Known::tokens)+f.firstToken,f.tokens}},
                low,high,called?linked(bodies.image,f):0,hints);
            if(!like) continue;
            starts[index]=like->start;
            sizes[index]=like->size;
            matches[index]=Match::similar;
            result.emplace(index,std::move(*like));
        }
        return result;
    }

public:
    // Looks everything up. A function that is missing takes only what depends on it with it, see ready(). Whether to take
    // similar functions is decided when resolve.py writes the table. strict leaves them out all the same, and refused
    // names those that are not to be replaced by a similar one.
    static void find(const nsb::Image& image,bool strict=false,std::span<const uint32_t> refused={}) {
        matches.fill(Match::none);found.fill(0);shifts.fill(unknown);
        std::multimap<size_t,std::span<const uint8_t>> bySize;
        Bodies all(image);
        for(const auto code:all.all) bySize.emplace(code.size(),code);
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
        std::map<size_t,Followed> followed;
        if constexpr(Known::tolerant) if(!strict && !functions(Match::none).empty()) followed=follow(all,refused);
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
        for(size_t i=0,first=0;i<memberCount;++i) {
            const auto& m=Known::members[i];
            if(indexOf(m.name,m.offset,m.which)==i) first=i;
            if(matches[m.function]==Match::none) continue;
            seers[first]=m.function;
            for(size_t k=0;k<m.count;++k) {
                const auto& w=Known::witnesses[m.first+k];
                int64_t now=m.here;
                if(matches[m.function]==Match::similar) {
                    const auto i2=followed.at(m.function)[w.instruction];
                    if(!i2 || !i2->member) continue;
                    now=memberOffset(image.at(starts[m.function]+i2->at),*i2);
                } else if(w.at) now=read(image.at(starts[m.function]+w.at));
                const auto shift=int(now)-int(m.offset);
                if(shifts[first]==unknown) shifts[first]=shift;
                else if(shifts[first]!=shift) shifts[first]=disputed; // the code uses that offset in more than one structure
            }
        }
    }

    template<uint32_t name> static const uint8_t* at() {
        constexpr auto i=indexOf(name);
        static_assert(i<placeCount,"Run resolve.py");
        return base+found[i];
    }
    // A function of the host to call: Call<0x28bec0,void(Player* player)> order; order(player);
    template<uint32_t name,class> struct Call;
    template<uint32_t name,class Result,class... Args> struct Call<name,Result(Args...)> {
        Result operator()(Args... args) const {return reinterpret_cast<Result(*)(Args...)>(const_cast<uint8_t*>(at<name>()))(args...);}
    };
    static uint32_t rva(uint32_t name){const auto i=indexOf(name);return i<placeCount?found[i]:0;}
    static Match match(uint32_t name){const auto i=indexOf(name);return i<placeCount && found[i]?matches[holders[i]]:Match::none;}
    // A function in the running host, or nothing if it has not been found.
    static std::span<const uint8_t> body(uint32_t name) {
        const auto i=rowOf(name);
        if(i==functionCount || matches[i]==Match::none) return {};
        return {base+starts[i],sizes[i]};
    }
    static std::vector<uint32_t> functions(Match how) {
        std::vector<uint32_t> names;
        for(size_t i=0;i<functionCount;++i) if(rowOf(Known::functions[i].name)==i && matches[i]==how) names.push_back(Known::functions[i].name);
        return names;
    }

    // The functions that are only similar to the known ones and that ready() and sound() have relied on since the last call.
    static std::vector<uint32_t> guessesUsed(){return std::exchange(leant,{});}

    // Whether the running host has the functions that hold these places, in memory as in its file. Ask for every name
    // before using it. Match::exact also rules out that a structure used there has changed, and Match::loose that
    // the function is only a similar one.
    static bool ready(const nsb::Image& file,std::initializer_list<uint32_t> names,Match worst=Match::similar) {
        const auto text=file.section(".text");
        const auto same=[&](uint32_t rva,size_t size){return !std::memcmp(file.at(rva),base+rva,size);};
        return std::all_of(names.begin(),names.end(),[&](uint32_t name) {
            const auto i=indexOf(name);
            if(i==placeCount || !found[i]) return false;
            const auto f=holders[i];
            if(matches[f]<worst || !same(starts[f],sizes[f])) return false;
            lean(f);
            const auto code=file.at(found[i]);
            return code<text.data() || code+32>text.data()+text.size() || same(found[i],32);
        });
    }

private:
    struct Used { uint32_t offset; uint32_t* now; };
    struct Witness { uint32_t at; uint16_t member; };
    static bool settle(std::span<const Witness> all,std::span<const Used> used) {
        for(const auto& [offset,now]:used) {
            int moved=unknown;
            for(const auto worst:{Match::loose,Match::similar}) {
                const auto tells=[&](const Witness& w){return shifts[w.member]!=unknown && matches[seers[w.member]]>=worst;};
                uint32_t below=0,above=UINT32_MAX;
                for(const auto& w:all) if(tells(w)) {
                    if(w.at<=offset) below=(std::max)(below,w.at);
                    if(w.at>=offset) above=(std::min)(above,w.at);
                }
                if(!below || above==UINT32_MAX) continue;
                for(const auto& w:all) if((w.at==below || w.at==above) && tells(w)) {
                    const auto shift=shifts[w.member];
                    if(shift==disputed || (moved!=unknown && moved!=shift)) return false;
                    moved=shift;
                    lean(seers[w.member]);
                }
                // What is between two others has moved with them, unless it has changed places. Who uses it can tell, even
                // a function that is only similar.
                if(below!=above) for(const auto& w:all)
                    if(w.at==offset && shifts[w.member]!=unknown && shifts[w.member]!=moved) return false;
                break;
            }
            if(moved==unknown) return false;
            *now=offset+moved;
        }
        return true;
    }

public:
    // Where the members of a structure are that the plugin reads itself. Name for each offset a function that uses it,
    // or one below and one above: if both have moved by the same distance, so has everything between them.
    // Offsets below 0x80 are part of the body, so if one of them moves, only a tolerant search gets the function.
    template<class...> struct Layout;
    template<uint32_t... function,uint32_t... seen,uint32_t... which> struct Layout<See<function,seen,which>...> {
    private:
        static_assert(((indexOf(function,seen,which)<memberCount) && ...),"Run resolve.py");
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
        // Updates at() to the build that find() looked at. False if the code does not settle one of the offsets. Functions
        // that are only similar are asked for what the others leave open, and can object to what these only have around it.
        static bool sound() {
            const Witness all[]{{seen,uint16_t(indexOf(function,seen,which))}...};
            return settle(all,used());
        }
    };
};
}
