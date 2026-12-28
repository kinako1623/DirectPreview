#pragma once
#include "copies.h"
namespace {
// A script's shader may read the picture that it draws to. The host has the target set by then and copies the whole
// picture for reading. When the shader is going to replace every pixel, read the picture itself and draw to a new one.
std::atomic<bool> tradeSources{true};
struct ShaderBuffer:Structure {
    using Members=host::Layout<See<0x26dd40,0x8>,See<0x26dd40,0x10>>;
    FigureBuffer*& copy() const {return member<FigureBuffer*>(Members::at<0x8>());}
    FigureBuffer*& buffer() const {return member<FigureBuffer*>(Members::at<0x10>());}
};
using Api=host::Layout<See<0x2717a0,0x10,1>,See<0x2717a0,0x90>>; // of Lua, for scripts
struct ScriptDraw { bool replaces; const void* shader; FigureBuffer* target; FigureBuffer* source; };
thread_local ScriptDraw scriptDraw{};
std::mutex shaderLock;
std::unordered_map<const void*,bool> fullShaders; // by the host's shader object, set again whenever it is loaded
using LoadShader=void(*)(void*,const void*,size_t);
LoadShader loadShaderOriginal{};
void loadShader(void* shader,const void* code,size_t size){
    loadShaderOriginal(shader,code,size);
    std::lock_guard hold(shaderLock);
    fullShaders[shader]=preview::writesAll(code,size);
}
using FindShader=void*(*)(const char*);
FindShader findShaderOriginal{};
void* findShader(const char* name){return const_cast<void*>(scriptDraw.shader=findShaderOriginal(name));}
using ScriptShader=int(*)(void*);
ScriptShader scriptShaderOriginal{};
int scriptShader(void* lua){ // obj.pixelshader(name,target,resources,constants,blend,sampler)
    struct Restore { ScriptDraw prev; ~Restore(){scriptDraw=prev;} } restore{scriptDraw};
    const auto api=*reinterpret_cast<BYTE* const*>(host::at<0x5c2f50>());
    const int count=field<int(*)(void*)>(api,Api::at<0x90>())(lua);
    const auto blend=count<5?"copy":field<const char*(*)(void*,int,size_t*)>(api,Api::at<0x10>())(lua,5,nullptr);
    scriptDraw={blend && !strcmp(blend,"copy")};
    return scriptShaderOriginal(lua);
}
using SourceView=ID3D11ShaderResourceView*(*)(ShaderBuffer*,void*,void*,double);
SourceView sourceViewOriginal{};
ID3D11ShaderResourceView* sourceView(ShaderBuffer* self,void* x,void* y,double d){
    const auto original=[&]{return sourceViewOriginal(self,x,y,d);};
    const auto target=self->buffer();
    auto& draw=scriptDraw;
    if(!tradeSources || !draw.replaces || self->copy() || !target || !target->texture())return original();
    FigureBuffer* made;
    if(draw.target==target){ // named once more
        made=static_cast<FigureBuffer*>(hostAlloc(FigureBuffer::size));
        memcpy(made,draw.source,FigureBuffer::size);
        made->target()=nullptr;made->access()=nullptr;
        if(made->resource())made->resource()->AddRef();
        shares.add(made->texture());
    }else{
        {
            std::lock_guard hold(shaderLock);
            const auto found=fullShaders.find(draw.shader);
            if(found==fullShaders.end() || !found->second)return original();
        }
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> view;
        Microsoft::WRL::ComPtr<ID3D11Resource> drawn;
        hostContext()->OMGetRenderTargets(1,&view,nullptr);
        if(view)view->GetResource(&drawn);
        if(drawn.Get()!=target->texture() || shares.has(target->texture()))return original();
        made=newBuffer(target->w(),target->h(),target->format());
        if(memcmp(&made->desc(),&target->desc(),sizeof(D3D11_TEXTURE2D_DESC)))hostContext()->CopyResource(made->texture(),target->texture());
        else{
            std::swap(made->texture(),target->texture());
            std::swap(made->target(),target->target());
            std::swap(made->resource(),target->resource());
            std::swap(made->access(),target->access());
            markUnset(target);
            reinterpret_cast<void(*)(void*,FigureBuffer*,void*,void*)>(host::at<0x1ee000>())(target->service(),target,nullptr,nullptr);
            draw.target=target;draw.source=made;
        }
    }
    self->copy()=made;
    if(!made->resource())reinterpret_cast<MakeView>(host::at<0x1f5510>())(made,nullptr,nullptr,nullptr);
    return made->resource();
}
}
