#pragma once
#include "state.h"
#include "model_files.hooks.h"
namespace models {
// The host prepares the vertices of a model file again for every draw. See models.h.
preview::Models files;
std::atomic<bool> keepModels{true},modelsRight{true};
size_t materialSize=0; // it grew by 8 bytes in 2.1.22
thread_local std::weak_ptr<void> loadedModel;
struct ModelDraw { std::shared_ptr<preview::Model> model; size_t at=0; };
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
    original::drawModel(draw.model?draw.model->standIn:model,context);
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
    auto whole=draw->model->list(draw->at,shape.get(),picture!=nullptr,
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
const Feature feature{.add=install,.settings=settings,.turn=[](bool playing,bool){if(!playing)files.clear(false);},.closed=[]{files.clear(true);}};
}
