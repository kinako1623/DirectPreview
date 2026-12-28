#pragma once
#include "state.h"
#include "vertices.hooks.h"
namespace vertices {
// The host draws every rectangle from one vertex buffer per format and rewrites it with UpdateSubresource before each
// draw. The GPU then stops until the draw before has read it. Discarding the old contents needs no wait.
std::atomic<bool> freshVertices{true};
bool sendVertices(Vertices* v,UINT stride){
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
const Feature feature{.add=add,.settings=settings};
}
