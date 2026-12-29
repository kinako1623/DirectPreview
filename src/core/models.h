#pragma once
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <atomic>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

// AviUtl2 converts every vertex of a model file, copies it and sends it to a new vertex buffer for each draw of each
// frame, although a loaded model never changes. Keep the converted vertices and the buffers the host makes from them.
// The model is still drawn on every frame: no picture is kept.
namespace preview {
struct ModelVertex { float position[3],uv[2],normal[3]; };
static_assert(sizeof(ModelVertex)==32);

inline std::atomic<size_t> modelBytes{};
constexpr size_t mostModelBytes=512<<20;

// A vertex list the host takes for its own: a table of functions, then a vector of 28 or 40 byte vertices.
// The table is the host's but for its two drawing functions, without and with normals.
class ModelList {
public:
    using Draw=void(*)(ModelList*);
    using Context=ID3D11DeviceContext*(*)();
    // The first vertices of the material as the host converted them are in sample.
    ModelList(const void* const* host,const BYTE* sample,UINT stride,const ModelVertex* from,size_t count,bool textured,Context context)
        :size(stride),context(context),data(count*stride){
        const size_t normals=stride==40?12:0;
        for(size_t i=0;i<count;i++){
            auto to=data.data()+i*stride;
            memcpy(to,sample,stride); // a color, or what follows the uv, is the same for the whole material
            memcpy(to,from[i].position,12);
            if(normals)memcpy(to+12,from[i].normal,12);
            if(textured)memcpy(to+12+normals,from[i].uv,8);
        }
        first=data.data();last=end=first+data.size();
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
    UINT size;
    Context context;
    std::vector<BYTE> data;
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
        made.count=UINT(self->data.size()/self->size/3*3);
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
        :source(model),real(first),stride(stride),bytes(bytes),materials(first,last){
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
    // The whole list for the short one the host has just made, or nothing if that one is already whole.
    std::shared_ptr<void> list(size_t at,const void* made,bool textured,ModelList::Context context,bool& right){
        const auto n=at<materials.size()?count(at):0;
        if(n<=3)return {};
        const void* const* table;
        const BYTE *sample,*end;
        memcpy(&table,made,8);
        memcpy(&sample,static_cast<const BYTE*>(made)+8,8);
        memcpy(&end,static_cast<const BYTE*>(made)+16,8);
        const auto size=UINT((end-sample)/3);
        std::lock_guard hold(lock);
        auto& kept=lists[{at,table}];
        if(!kept){
            if(size!=28 && size!=40){right=false;return {};}
            kept=std::make_shared<ModelList>(table,sample,size,vertices(at),n,textured,context);
            const BYTE* first;
            memcpy(&first,reinterpret_cast<const BYTE*>(kept.get())+8,8);
            right=!memcmp(first,sample,size*3);
        }
        return kept;
    }
private:
    const BYTE* real;
    size_t stride,bytes;
    std::vector<BYTE> materials;
    std::mutex lock;
    // By the kind of list too: it changes when the picture of a material appears or disappears.
    std::map<std::pair<size_t,const void*>,std::shared_ptr<ModelList>> lists;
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
        if(first==last || (last-first)%stride)return {};
        size_t bytes=0;
        for(auto p=first;p!=last;p+=stride){
            const BYTE *a,*z;
            memcpy(&a,p,8);memcpy(&z,p+8,8);
            bytes+=(z-a)/sizeof(ModelVertex)*(40+40+28); // the list and both buffers at their largest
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
    std::mutex lock;
    std::unordered_map<void*,std::shared_ptr<Model>> all;
    void purge(){std::erase_if(all,[](auto& m){return m.second->source.expired();});}
};
}
