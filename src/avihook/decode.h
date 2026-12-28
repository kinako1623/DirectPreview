#pragma once
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// Splits x64 code into instructions, as far as it takes to compare two versions of a function. decode() in resolve.py
// does the same, and test_resolve.py compares the two. AVX-512 is not known.
namespace avihook {
struct Instruction {
    uint32_t at=0;                       // from the start of the function
    uint8_t size=0,disp=0,dispSize=0,imm=0,immSize=0; // disp and imm: where they are in the instruction
    bool rip=false,relative=false,call=false,member=false;
    uint16_t token=0;                    // the same for two instructions that differ only in where something is
    uint16_t reads=0,writes=0;           // general registers, for what is certain about the common instructions
};

inline Instruction decode(const uint8_t* p,size_t left) {
    Instruction i;
    size_t n=0;
    const auto byte=[&](size_t at)->uint8_t{return at<left?p[at]:0;};
    uint8_t prefix=0,rex=0,map=0,vector=0,extra=0;
    bool wide=false;
    for(;;++n) {
        const auto b=byte(n);
        if(b==0x66 || b==0xF2 || b==0xF3) prefix=b==0x66 && prefix?prefix:b;
        else if(b!=0x2E && b!=0x36 && b!=0x3E && b!=0x26 && b!=0x64 && b!=0x65 && b!=0xF0 && b!=0x67) break;
        if(n>=8) break;
    }
    if((byte(n)&0xF0)==0x40) rex=byte(n++);
    wide=rex&8;
    uint8_t op=byte(n++);
    if(op==0xC5 || op==0xC4) {
        const auto b=byte(n++);
        extra=op==0xC5?b:byte(n++);
        rex=uint8_t(~b>>5&4);
        map=1;
        if(op==0xC4) {
            rex|=uint8_t(~b>>5&3);
            map=b&31;
            wide=extra&0x80;
        }
        vector=1;
        extra&=0x7F;
        op=byte(n++);
    } else if(op==0x0F) {
        map=1;
        op=byte(n++);
        if(op==0x38 || op==0x3A){map=op==0x38?2:3;op=byte(n++);}
    }
    bool modrm;
    uint8_t imm=0;
    if(map==0) {
        const auto low=uint8_t(op&7);
        modrm=op<0x40?low<4:op==0x63 || op==0x69 || op==0x6B || (op>=0x80 && op<0x90) || op==0xC0 || op==0xC1 || op==0xC6 || op==0xC7 ||
            (op>=0xD0 && op<0xD4) || op>=0xD8 && op<0xE0 || op==0xF6 || op==0xF7 || op>=0xFE;
        const auto full=uint8_t(prefix==0x66 && !wide?2:4);
        if((op<0x40 && low==4) || op==0x6A || op==0x6B || (op>=0x70 && op<0x81) || op==0x82 || op==0x83 || op==0xA8 || (op>=0xB0 && op<0xB8) ||
           op==0xC0 || op==0xC1 || op==0xC6 || op==0xCD || (op>=0xE0 && op<0xE8) || op==0xEB) imm=1;
        else if((op<0x40 && low==5) || op==0x68 || op==0x69 || op==0x81 || op==0xA9 || op==0xC7) imm=full;
        else if(op>=0xB8 && op<0xC0) imm=wide?8:full;
        else if(op==0xE8 || op==0xE9) imm=4;
        else if(op==0xC2 || op==0xCA) imm=2;
        else if(op==0xC8) imm=3;
        else if(op>=0xA0 && op<0xA4) imm=8;
        else if((op==0xF6 || op==0xF7) && (byte(n)&0x30)==0) imm=op==0xF6?1:full;
        i.relative=(op>=0x70 && op<0x80) || (op>=0xE0 && op<0xE4) || op==0xE8 || op==0xE9 || op==0xEB;
        i.call=op==0xE8 || (op==0xFF && (byte(n)>>3&7)==2);
    } else {
        modrm=map!=1 || !(op==0x05 || op==0x0B || op==0x77 || (op>=0x30 && op<0x38) || (op>=0x80 && op<0x90) || op==0xA2 || (op>=0xC8 && op<0xD0));
        if(map==1 && !vector && op>=0x80 && op<0x90){imm=4;i.relative=true;}
        else if(map==3 || (map==1 && ((op>=0x70 && op<0x74) || op==0xA4 || op==0xAC || op==0xBA || op==0xC2 || (op>=0xC4 && op<0xC7)))) imm=1;
    }
    uint8_t kind=0,reg=0,base=uint8_t(rex<<3&8),index=0xFF,scale=0;
    if(modrm) {
        const auto m=byte(n++);
        const auto mod=uint8_t(m>>6);
        reg=uint8_t((m>>3&7)|(rex<<1&8));
        base|=m&7;
        kind=mod==3?1:2;
        if(kind==2) {
            i.dispSize=mod==1?1:mod==2?4:0;
            if((m&7)==4) {
                const auto s=byte(n++);
                base=uint8_t((s&7)|(rex<<3&8));
                index=uint8_t((s>>3&7)|(rex<<2&8));
                scale=uint8_t(s>>6);
                if(index==4) index=0xFF;
                if((s&7)==5 && !mod){base=0xFF;i.dispSize=4;}
            } else if((m&7)==5 && !mod){i.rip=true;kind=3;base=0;i.dispSize=4;}
            i.disp=uint8_t(n);
            n+=i.dispSize;
        }
    } else if(map==0 && ((op>=0x50 && op<0x60) || (op>=0x90 && op<0x98) || (op>=0xB0 && op<0xC0))) base|=op&7;
    i.imm=uint8_t(n);
    i.immSize=imm;
    n+=imm;
    if(n>15 || n>left){i={};i.size=1;i.token=uint16_t(0x100|byte(0));return i;} // data between the code
    i.size=uint8_t(n);
    // add reg,imm to a 64-bit register steps to a member just as lea does.
    const bool step=map==0 && (op==0x81 || op==0x83) && kind==1 && !reg && wide && base!=4;
    i.member=step || (kind==2 && base!=0xFF && base!=4);
    if(step) op=0x83;
    uint32_t hash=0x811C9DC5;
    const auto mix=[&](uint8_t b){hash=(hash^b)*0x01000193;};
    for(const auto b:{map,op,prefix,uint8_t(wide),kind,reg,base,index,scale,vector,extra}) mix(b);
    if(!i.relative && !step) for(size_t k=0;k<imm;++k) mix(byte(i.imm+k));
    i.token=uint16_t(hash^hash>>16);
    // What becomes of the register operands: r reads, w writes, x reads and writes, and - is no general register.
    char first='-',second='-'; // the reg field and, unless it is memory, the rm field
    const auto set=[&](const char* use){first=use[0];second=use[1];};
    if(map==0) {
        if(op<0x40 || op==0x84 || op==0x85 || op==0x86 || op==0x87) set(op<0x40 && (op&2)?"xr":(op&0x38)==0x38 || op>=0x40?"rr":"rx");
        else if(op==0x88 || op==0x89) set("rw");
        else if(op==0x8A || op==0x8B || op==0x63 || op==0x69 || op==0x6B) set("wr");
        else if(op==0x8D) set("w-");
        else if(op==0xC6 || op==0xC7 || op==0x8F || (op>=0xB0 && op<0xC0) || (op>=0x58 && op<0x60)) set("-w");
        else if((op>=0x80 && op<0x84) || op==0xC0 || op==0xC1 || (op>=0xD0 && op<0xD4) || op>=0xF6 || (op>=0x50 && op<0x58)) set("-r");
        if((op==0x31 || op==0x33 || op==0x29 || op==0x2B) && kind==1 && reg==base) set("ww"); // cleared
    } else if(map==1) {
        if(op==0xB6 || op==0xB7 || op==0xBE || op==0xBF || op==0xB8 || op==0xBC || op==0xBD) set("wr");
        else if(op==0xAF || (op>=0x40 && op<0x50)) set("xr");
        else if(op==0x2C || op==0x2D || op==0x50 || op==0xD7) set("w-");
        else if(op==0x2A || op==0x6E) set("-r");
        else if(op==0x7E && prefix!=0xF3 && (extra&3)!=2) set("-w");
        else if(op==0xA3 || op==0xAB || op==0xB1 || op==0xC1) set("rr");
    }
    const auto touch=[&](char use,uint8_t r) {
        if(use=='r' || use=='x') i.reads|=uint16_t(1u<<r);
        if(use=='w' || use=='x') i.writes|=uint16_t(1u<<r);
    };
    if(modrm) touch(first,reg);
    if(kind<2) touch(second,base);
    if(map==0 && (op==0x99 || (op==0xF7 && (reg&7)>3))) i.writes|=1u<<2; // cdq, mul, div and the like write rdx
    if(kind==2 && !(map==1 && op==0x1F)) {
        if(base<16) touch('r',base);
        if(index<16) touch('r',index);
    }
    return i;
}
inline int64_t readSigned(const uint8_t* p,size_t size) {
    int64_t value=0;
    std::memcpy(&value,p,size);
    return size && size<8?value<<(64-8*size)>>(64-8*size):value;
}
// The registers that a function takes arguments from: bit 0 rcx, 1 rdx, 2 r8, 3 r9. A call ends their life, so only what
// comes before the first one counts.
inline uint8_t inputs(std::span<const Instruction> code) {
    uint16_t read=0,written=0;
    for(const auto& i:code) {
        read|=uint16_t(i.reads&~written);
        written|=i.writes;
        if(i.call) break;
    }
    return uint8_t((read>>1&3)|(read>>6&12));
}
// Where a member is that the instruction uses, from the start of the structure.
inline int64_t memberOffset(const uint8_t* p,const Instruction& i) {
    return i.disp?readSigned(p+i.disp,i.dispSize):readSigned(p+i.imm,i.immSize);
}
// What the instruction leads to, from its start.
inline int64_t leadsTo(const uint8_t* p,const Instruction& i) {
    return i.size+(i.relative?readSigned(p+i.imm,i.immSize):readSigned(p+i.disp,i.dispSize));
}
}
