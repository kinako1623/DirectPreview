#pragma once
#include "copies.h"
namespace shaders {
// A script's shader may read the picture that it draws to. The host has the target set by then and copies the whole
// picture for reading. When the shader is going to replace every pixel, read the picture itself and draw to a new one.
std::atomic<bool> tradeSources{true};
struct ScriptDraw { bool replaces; const void* shader; FigureBuffer* target; FigureBuffer* source; };
thread_local ScriptDraw scriptDraw{};
std::mutex shaderLock;
std::unordered_map<const void*,bool> fullShaders; // by the host's shader object, set again whenever it is loaded
void loadShader(void* shader,const void* code,size_t size){
    original::loadShader(shader,code,size);
    std::lock_guard hold(shaderLock);
    fullShaders[shader]=preview::writesAll(code,size);
}
void* findShader(const char* name){return const_cast<void*>(scriptDraw.shader=original::findShader(name));}
int scriptShader(void* lua){ // obj.pixelshader(name,target,resources,constants,blend,sampler)
    struct Restore { ScriptDraw prev; ~Restore(){scriptDraw=prev;} } restore{scriptDraw};
    const int count=api()->count()(lua);
    const auto blend=count<5?"copy":api()->toString()(lua,5,nullptr);
    scriptDraw={blend && !strcmp(blend,"copy")};
    return original::scriptShader(lua);
}
ID3D11ShaderResourceView* sourceView(ShaderBuffer* self,void* x,void* y,double d){
    const auto usual=[&]{return original::sourceView(self,x,y,d);};
    const auto target=self->buffer();
    auto& draw=scriptDraw;
    if(!tradeSources || !draw.replaces || self->copy() || !target || !target->texture())return usual();
    FigureBuffer* made;
    if(draw.target==target){ // named once more
        made=static_cast<FigureBuffer*>(gpu::alloc(bufferSize));
        memcpy(made,draw.source,bufferSize);
        made->target()=nullptr;made->access()=nullptr;
        if(made->resource())made->resource()->AddRef();
        shares.add(made->texture());
    }else{
        {
            std::lock_guard hold(shaderLock);
            const auto found=fullShaders.find(draw.shader);
            if(found==fullShaders.end() || !found->second)return usual();
        }
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> view;
        Microsoft::WRL::ComPtr<ID3D11Resource> drawn;
        hostContext()->OMGetRenderTargets(1,&view,nullptr);
        if(view)view->GetResource(&drawn);
        if(drawn.Get()!=target->texture() || shares.has(target->texture()))return usual();
        made=newBuffer(target->w(),target->h(),target->format());
        if(memcmp(&made->desc(),&target->desc(),sizeof(D3D11_TEXTURE2D_DESC)))hostContext()->CopyResource(made->texture(),target->texture());
        else{
            std::swap(made->texture(),target->texture());
            std::swap(made->target(),target->target());
            std::swap(made->resource(),target->resource());
            std::swap(made->access(),target->access());
            markUnset(target);
            setTarget(target->service(),target,nullptr,nullptr);
            draw.target=target;draw.source=made;
        }
    }
    self->copy()=made;
    if(!made->resource())makeView(made,nullptr,nullptr,nullptr);
    return made->resource();
}
Setting settings[]{{IDC_SOURCES,L"ShaderSources",{{"sources",&tradeSources}},[]{return added;}}};
const Feature feature{.add=add,.settings=settings};
}
