#include "meshes.h"
#include "models.h"
#include "rectangles.h"
#include "host.h"
#include "meshes.hooks.h"
#include <intrin.h>
namespace vertices {
// The host draws every rectangle from one vertex buffer per format and rewrites it with UpdateSubresource before each
// draw. The GPU then stops until the draw before has read it. Take one that has the contents already, or discard the old
// ones, which needs no wait.
std::atomic<bool> freshVertices{true};
preview::Rectangles rectangles;
bool sendVertices(Vertices* v,UINT stride){
    if(freshVertices && v->count()==4 && rectangles.put(hostContext(),v->data(),4*stride,&v->buffer())){
        v->stride()=stride;
        return true;
    }
    const D3D11_BUFFER_DESC wanted{v->count()*stride,D3D11_USAGE_DYNAMIC,D3D11_BIND_VERTEX_BUFFER,D3D11_CPU_ACCESS_WRITE,0,0};
    if(v->buffer()){
        D3D11_BUFFER_DESC desc;
        v->buffer()->GetDesc(&desc);
        const bool dynamic=desc.Usage==D3D11_USAGE_DYNAMIC;
        if(dynamic && freshVertices && desc.ByteWidth==wanted.ByteWidth){
            D3D11_MAPPED_SUBRESOURCE to;
            if(SUCCEEDED(hostContext()->Map(v->buffer(),0,D3D11_MAP_WRITE_DISCARD,0,&to))){
                memcpy(to.pData,v->data(),wanted.ByteWidth);
                hostContext()->Unmap(v->buffer(),0);
                return true;
            }
        }
        if(!dynamic && !freshVertices)return false;
        std::exchange(v->buffer(),nullptr)->Release(); // the host makes its own when there is none
    }
    if(!freshVertices)return false;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    hostContext()->GetDevice(&device);
    const D3D11_SUBRESOURCE_DATA data{v->data()};
    if(FAILED(device->CreateBuffer(&wanted,&data,&v->buffer())))return false;
    v->stride()=stride;
    return true;
}
void sendPositions(Vertices* v){if(!sendVertices(v,0x1c))original::sendPositions(v);}
void sendNormals(Vertices* v){if(!sendVertices(v,0x28))original::sendNormals(v);}
Setting settings[]{{IDC_VERTICES,L"Vertices",{{"vertices",&freshVertices}},[]{return added;}}};
const Feature feature{.add=add,.settings=settings,.turn=[](bool playing,bool){if(!playing)rectangles.clear();},.closed=[]{rectangles.clear();}};
}
namespace models {
// The host prepares the vertices of a model file again for every draw. See models.h.
preview::Models files;
std::atomic<bool> keepModels{true},modelsRight{true};
size_t materialSize=0; // it grew by 8 bytes in 2.1.22
thread_local std::weak_ptr<void> loadedModel;
struct ModelDraw { std::shared_ptr<preview::Model> model; size_t at=0; bool real=false; };
thread_local ModelDraw* modelDraw=nullptr;
void getModel(void* cache,std::shared_ptr<void>* out,void* key,void* loader){
    const bool drawing=_ReturnAddress()==drawsModel();
    original::getModel(cache,out,key,loader);
    if(drawing)loadedModel=*out;
}
void drawModel(const void* model,void* context){
    const auto source=std::exchange(loadedModel,{}).lock();
    ModelDraw draw;
    if(keepModels && source && source.get()==model)draw.model=files.get(source,materialSize);
    struct Restore { ModelDraw* prev; ~Restore(){modelDraw=prev;} } restore{modelDraw};
    modelDraw=draw.model?&draw:nullptr;
    draw.real=!draw.model || !draw.model->checked;
    original::drawModel(draw.real?model:draw.model->standIn,context);
    if(draw.model && draw.real)draw.model->checked=true;
}
// Every picture and shape is drawn through here, a model once for each material.
void output(Context* context,void* target,void* picture){
    const auto draw=modelDraw;
    if(!draw)return original::output(context,target,picture);
    struct Restore { ModelDraw* prev; ~Restore(){modelDraw=prev;} } restore{draw};
    modelDraw=nullptr;
    auto& shape=*reinterpret_cast<std::shared_ptr<void>*>(&context->shape());
    draw->model->skipEmpty(draw->at);
    bool right=true;
    auto whole=draw->model->list(draw->at,shape.get(),draw->real,picture!=nullptr,
        hostContext,right);
    draw->at+=materialSize;
    if(!right)keepModels=modelsRight=false;
    if(!whole)return original::output(context,target,picture);
    whole.swap(shape);
    original::output(context,target,picture);
    whole.swap(shape);
}
bool install(avihook::Group& group,const nsb::Image& disk){
    DWORD64 base{};
    if(const auto f=RtlLookupFunctionEntry(DWORD64(drawCode()),&base,nullptr)){
        const auto size=f->EndAddress-f->BeginAddress;
        materialSize=size==1697?0x60:size==2577?0x68:0;
    }
    return materialSize && add(group,disk);
}
Setting settings[]{{IDC_MODELS,L"Models",{{"models",&keepModels}},[]{return added && modelsRight;}}};
const Feature feature{.add=install,.settings=settings,.changed=[]{if(!keepModels)files.clear(true);},
    .turn=[](bool playing,bool){if(!playing)files.clear(!keepModels);},.closed=[]{files.clear(true);}};
}
