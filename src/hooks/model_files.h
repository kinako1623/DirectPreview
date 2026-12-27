#pragma once
#include "state.h"
namespace {
// The host prepares the vertices of a model file again for every draw. See models.h.
preview::Models models;
std::atomic<bool> keepModels{true},modelsRight{true};
size_t materialSize=0; // it grew by 8 bytes in 2.1.22
thread_local std::weak_ptr<void> loadedModel;
struct ModelDraw { std::shared_ptr<preview::Model> model; size_t at=0; };
thread_local ModelDraw* modelDraw=nullptr;
using GetModel=void(*)(void*,std::shared_ptr<void>*,void*,void*);
GetModel getModelOriginal{};
void getModel(void* cache,std::shared_ptr<void>* out,void* key,void* loader){
    const bool drawing=_ReturnAddress()==host::at<0x1624d9>();
    getModelOriginal(cache,out,key,loader);
    if(drawing)loadedModel=*out;
}
using DrawModel=void(*)(const void*,void*);
DrawModel drawModelOriginal{};
void drawModel(const void* model,void* context){
    const auto source=std::exchange(loadedModel,{}).lock();
    ModelDraw draw;
    if(keepModels && source && source.get()==model)draw.model=models.get(source,materialSize);
    struct Restore { ModelDraw* prev; ~Restore(){modelDraw=prev;} } restore{modelDraw};
    modelDraw=draw.model?&draw:nullptr;
    drawModelOriginal(draw.model?draw.model->standIn:model,context);
}
// Every picture and shape is drawn through here, a model once for each material.
using Output=void(*)(BYTE*,void*,void*);
Output outputOriginal{};
void output(BYTE* context,void* target,void* picture){
    const auto draw=modelDraw;
    if(!draw)return outputOriginal(context,target,picture);
    struct Restore { ModelDraw* prev; ~Restore(){modelDraw=prev;} } restore{draw};
    modelDraw=nullptr;
    auto& shape=*reinterpret_cast<std::shared_ptr<void>*>(context+Context::at<0x118>());
    draw->model->skipEmpty(draw->at);
    bool right=true;
    auto whole=draw->model->list(draw->at,shape.get(),picture!=nullptr,
        hostContext,right);
    draw->at+=materialSize;
    if(!right)keepModels=modelsRight=false;
    if(!whole)return outputOriginal(context,target,picture);
    whole.swap(shape);
    outputOriginal(context,target,picture);
    whole.swap(shape);
}
}
