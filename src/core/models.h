#pragma once
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <utility>
#include <vector>
#include "lookup.h"

// AviUtl2 converts every vertex of a model file, copies it and sends it to a new vertex buffer for each draw of each
// frame, although a loaded model never changes. Keep the converted vertices and the buffers the host makes from them.
// The model is still drawn on every frame: no picture is kept.
namespace preview {
// How large a material is in the list of a model, by the size of the host's function that draws one. 0 if that is not known.
constexpr size_t materialSize(size_t drawing){return drawing==1697?0x60:drawing==2577?0x68:0;} // it grew in 2.1.22
struct ModelVertex { float position[3],uv[2],normal[3]; };
static_assert(sizeof(ModelVertex)==32);

inline std::atomic<size_t> modelBytes{};
constexpr size_t mostModelBytes=512<<20,perVertex=40+40+28; // the list and both buffers at their largest

// A vertex list the host takes for its own: a table of functions, then a vector of 28 or 40 byte vertices.
// The table is the host's but for its two drawing functions, without and with normals.
class ModelList {
public:
    using Draw=void(*)(ModelList*);
    using Context=ID3D11DeviceContext*(*)();
    // The first vertices of the material as the host converted them are in sample.
    ModelList(const void* const* host,const BYTE* sample,UINT stride,const ModelVertex* from,size_t count,bool textured,Context context)
        :total(UINT(count/3*3)),context(context),data(std::make_unique_for_overwrite<BYTE[]>(count*stride)){
        const auto fill=[&]<size_t bytes>(std::integral_constant<size_t,bytes>){ // copies of a known size need no calls
            const auto uv=sample+bytes-16,rest=sample+bytes-8; // a color, or what follows the uv, is the same for the whole material
            auto to=data.get();
            for(auto v=from;v!=from+count;v++,to+=bytes){
                memcpy(to,v->position,12);
                if(bytes==40)memcpy(to+12,v->normal,12);
                memcpy(to+bytes-16,textured?reinterpret_cast<const BYTE*>(v->uv):uv,8);
                memcpy(to+bytes-8,rest,8);
            }
        };
        if(stride==40)fill(std::integral_constant<size_t,40>{});
        else fill(std::integral_constant<size_t,28>{});
        first=data.get();last=end=first+size_t(total)*stride; // points after the last triangle would not be drawn
        memcpy(functions,host-1,sizeof functions);
        for(int i=0;i<2;i++){
            original[i]=reinterpret_cast<Draw>(const_cast<void*>(functions[2+i]));
        }
        functions[2]=reinterpret_cast<const void*>(&draw<0>);
        functions[3]=reinterpret_cast<const void*>(&draw<1>);
        table=functions+1;
    }
    ModelList(const ModelList&)=delete;
    ModelList& operator=(const ModelList&)=delete;
private:
    const void* const* table;
    BYTE *first,*last,*end;
    // Only the parts above are known to the host.
    UINT total;
    Context context;
    std::unique_ptr<BYTE[]> data;
    const void* functions[1+24]; // the type information comes before the functions
    Draw original[2];
    struct Buffer {
        Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
        ID3D11DeviceContext* dc{};
        UINT stride{},count{};
    } buffers[2];
    template<int which>static void draw(ModelList* self){
        const auto dc=self->context();
        auto& b=self->buffers[which];
        if(b.buffer && b.dc==dc){
            const UINT offset=0;
            dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            dc->IASetVertexBuffers(0,1,b.buffer.GetAddressOf(),&b.stride,&offset);
            dc->Draw(b.count,0);
            return;
        }
        self->original[which](self);
        // The host has released its buffer, but it is still the one set for drawing.
        Buffer made;
        UINT offset{};
        D3D11_PRIMITIVE_TOPOLOGY topology{};
        dc->IAGetVertexBuffers(0,1,&made.buffer,&made.stride,&offset);
        dc->IAGetPrimitiveTopology(&topology);
        if(!made.buffer)return;
        D3D11_BUFFER_DESC d{};
        made.buffer->GetDesc(&d);
        made.count=self->total;
        made.dc=dc;
        if(topology==D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && !offset && d.Usage==D3D11_USAGE_DEFAULT &&
           d.ByteWidth==uint64_t(made.count)*made.stride)b=std::move(made);
    }
};

class Model {
public:
    std::weak_ptr<void> source; // while this is held no other model can get the same address
    // The model with three vertices per material, for the host to go through in place of the real one.
    const void* standIn[3]{};
    Model(const std::shared_ptr<void>& model,const BYTE* first,const BYTE* last,size_t stride,size_t bytes)
        :source(model),real(first),stride(stride),bytes(bytes),materials(first,last),lists(materials.size()/stride){
        for(size_t at=0;at<materials.size();at+=stride)if(count(at)>3){
            const auto end=vertices(at)+3;
            memcpy(materials.data()+at+8,&end,sizeof end);
        }
        standIn[0]=materials.data();
        standIn[1]=standIn[2]=materials.data()+materials.size();
        modelBytes+=bytes;
    }
    ~Model(){modelBytes-=bytes;}
    Model(const Model&)=delete;
    Model& operator=(const Model&)=delete;
    // The host skips materials without vertices. at is where the material before this one ended.
    void skipEmpty(size_t& at) const {while(at<materials.size() && !count(at))at+=stride;}
    // Once the host has drawn the real model and its vertices were like ours. Until then it gets no stand-in: with one that
    // turns out wrong only three vertices of each material would be left.
    bool checked=false;
    // Our list for the one that the host has just made, of the real model or of the stand-in. Nothing if that one can be drawn
    // as it is. A kind of list that comes up with the stand-in is only for this draw: the next one is of the real model again.
    std::shared_ptr<void> list(size_t at,const void* made,bool real_,bool textured,ModelList::Context context,bool& right){
        const auto n=at<materials.size()?count(at):0;
        if(n<=3)return {};
        const void* const* table;
        const BYTE *sample,*end;
        memcpy(&table,made,8);
        memcpy(&sample,static_cast<const BYTE*>(made)+8,8);
        memcpy(&end,static_cast<const BYTE*>(made)+16,8);
        const size_t there=real_?n:3;
        const auto size=UINT((end-sample)/there);
        std::lock_guard hold(lock);
        auto& kinds=lists[at/stride];
        for(auto& k:kinds)if(k.first==table)return k.second;
        if((size!=28 && size!=40) || size_t(end-sample)!=size*there){right=false;return {};}
        const auto kept=std::make_shared<ModelList>(table,sample,size,vertices(at),n,textured,context);
        const BYTE* first;
        memcpy(&first,reinterpret_cast<const BYTE*>(kept.get())+8,8);
        right=!memcmp(first,sample,size*(there/3*3));
        if(!real_){checked=false;return kept;}
        if(!right)return {};
        // Every material was counted with one kind.
        if(const size_t more=n*perVertex;!kinds.empty()){
            if(modelBytes+more>mostModelBytes){
                charge(0-(kinds.size()-1)*more);
                kinds.clear();
            }
            else charge(more);
        }
        return kinds.emplace_back(table,kept).second;
    }
private:
    const BYTE* real;
    size_t stride,bytes;
    std::vector<BYTE> materials;
    std::shared_mutex lock; // faster than std::mutex
    // For each material, by the kind of list: it changes when the picture of a material appears or disappears.
    std::vector<std::vector<std::pair<const void*,std::shared_ptr<ModelList>>>> lists;
    void charge(size_t more){bytes+=more;modelBytes+=more;}
    const ModelVertex* vertices(size_t at) const {const ModelVertex* p;memcpy(&p,real+at,8);return p;}
    size_t count(size_t at) const {const ModelVertex* p;memcpy(&p,real+at+8,8);return p-vertices(at);}
};

class Models {
public:
    // The kept model, made on its first use, or nothing if it does not fit.
    std::shared_ptr<Model> get(const std::shared_ptr<void>& model,size_t stride){
        std::lock_guard hold(lock);
        if(const auto found=all.find(model.get());found!=all.end() && !found->second->source.expired())return found->second;
        purge(); // the host drops a model to make room for another
        const BYTE *first,*last;
        memcpy(&first,model.get(),8);
        memcpy(&last,static_cast<const BYTE*>(model.get())+8,8);
        if(first>=last || (last-first)%stride)return {};
        size_t bytes=0;
        for(auto p=first;p!=last;p+=stride){
            const BYTE *a,*z;
            memcpy(&a,p,8);memcpy(&z,p+8,8);
            if(z<a)return {};
            bytes+=(z-a)/sizeof(ModelVertex)*perVertex;
        }
        if(modelBytes+bytes>mostModelBytes)return {};
        return all[model.get()]=std::make_shared<Model>(model,first,last,stride,bytes);
    }
    void clear(bool everything){
        std::lock_guard hold(lock);
        if(everything)all.clear();
        else purge();
    }
private:
    std::shared_mutex lock;
    ByAddress<void*,std::shared_ptr<Model>> all;
    void purge(){std::erase_if(all,[](auto& m){return m.second->source.expired();});}
};
}
