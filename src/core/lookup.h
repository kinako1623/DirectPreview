#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <unordered_map>
#include <utility>

// What is looked up by address many times in a frame.
namespace preview {
// std::hash goes through the address byte by byte.
struct AddressHash {
    size_t operator()(const void* p) const {return (reinterpret_cast<uintptr_t>(p)*0x9e3779b97f4a7c15)>>32;}
};
// 64 good bits, so that two texts with the same are not to be expected.
inline uint64_t hashOf(std::wstring_view text){
    uint64_t h=text.size();
    size_t i=0;
    for(uint64_t w;i+4<=text.size();i+=4){memcpy(&w,text.data()+i,8);h=(h^w)*0x9e3779b97f4a7c15;h^=h>>32;}
    for(;i<text.size();i++){h=(h^text[i])*0x9e3779b97f4a7c15;h^=h>>32;}
    return h;
}
template<class Address,class T> using ByAddress=std::unordered_map<Address,T,AddressHash>;
// Tells without a lock that an address is not in a set. Nearly all that are asked for are not.
class Hint {
public:
    void add(const void* p){++at(p);}
    void remove(const void* p){--at(p);}
    bool may(const void* p) const {return counts[AddressHash{}(p)%std::size(counts)].load(std::memory_order_acquire)!=0;}
private:
    std::atomic<int> counts[256]{};
    std::atomic<int>& at(const void* p){return counts[AddressHash{}(p)%std::size(counts)];}
};
// For a few things that stay until the end. Reading takes no lock.
template<class T> class AddressTable {
public:
    const T* find(const void* key) const {
        for(size_t i=AddressHash{}(key);;i++){
            const Slot& slot=slots[i%std::size(slots)];
            const auto have=slot.key.load(std::memory_order_acquire);
            if(have==key)return &slot.value;
            if(!have)return nullptr;
        }
    }
    // Under a lock, and once for a key. Null if there are too many.
    const T* add(const void* key,T value){
        if(used==std::size(slots)*3/4)return nullptr;
        size_t i=AddressHash{}(key);
        while(slots[i%std::size(slots)].key.load(std::memory_order_relaxed))i++;
        Slot& slot=slots[i%std::size(slots)];
        slot.value=std::move(value);
        slot.key.store(key,std::memory_order_release);
        used++;
        return &slot.value;
    }
private:
    struct Slot { std::atomic<const void*> key{}; T value{}; } slots[128];
    size_t used=0;
};
}
