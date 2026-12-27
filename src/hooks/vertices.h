#pragma once
#include "state.h"
namespace {
// The host draws every rectangle from one vertex buffer per format and rewrites it with UpdateSubresource before each
// draw. The GPU then stops until the draw before has read it. Discarding the old contents needs no wait.
std::atomic<bool> freshVertices{true};
struct Vertices:Structure {
    using Members=host::Layout<See<0x206920,0x8>,See<0x206920,0x18>>;
    ID3D11Buffer*& buffer() const {return member<ID3D11Buffer*>(0);}
    UINT& count() const {return member<UINT>(Members::at<0x8>());}
    UINT& stride() const {return member<UINT>(Members::at<0xc>());}
    const void*& data() const {return member<const void*>(Members::at<0x18>());}
};
using SendVertices=void(*)(Vertices*);
SendVertices positionsOriginal{},normalsOriginal{};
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
void sendPositions(Vertices* v){if(!sendVertices(v,0x1c))positionsOriginal(v);}
void sendNormals(Vertices* v){if(!sendVertices(v,0x28))normalsOriginal(v);}
}
