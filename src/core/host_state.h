#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <iterator>

namespace preview {
// The host keeps its own state on this context. Holds what our drawing changes and puts it back. After SwapDeviceContextState
// the driver goes through all of the state again, which takes longer than the drawing.
struct HostState {
    ID3D11DeviceContext* dc;
    D3D11_PRIMITIVE_TOPOLOGY topology{};
    Microsoft::WRL::ComPtr<ID3D11InputLayout> layout;
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer,constants; // the last slot of constants, for the pixels or for the corners
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
    UINT stride{},offset{},areas{D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE},samples{};
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs;Microsoft::WRL::ComPtr<ID3D11HullShader> hs;Microsoft::WRL::ComPtr<ID3D11DomainShader> ds;Microsoft::WRL::ComPtr<ID3D11GeometryShader> gs;Microsoft::WRL::ComPtr<ID3D11PixelShader> ps;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> resource;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
    ID3D11RenderTargetView* targets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]; // the context sets all of them
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth;
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    float factor[4];
    const bool all; // or only what a draw needs that is fed by constants
    HostState(ID3D11DeviceContext* dc,bool all):dc(dc),all(all){
        dc->IAGetPrimitiveTopology(&topology);
        if(all){
            dc->IAGetInputLayout(&layout);
            dc->IAGetVertexBuffers(0,1,&buffer,&stride,&offset);
            dc->PSGetShaderResources(0,1,&resource);
            dc->PSGetConstantBuffers(13,1,&constants);
            dc->PSGetSamplers(15,1,&sampler);
        }
        else dc->VSGetConstantBuffers(13,1,&constants);
        dc->VSGetShader(&vs,nullptr,nullptr);
        dc->HSGetShader(&hs,nullptr,nullptr);
        dc->DSGetShader(&ds,nullptr,nullptr);
        dc->GSGetShader(&gs,nullptr,nullptr);
        dc->PSGetShader(&ps,nullptr,nullptr);
        dc->RSGetState(&raster);
        dc->RSGetViewports(&areas,viewports);
        dc->OMGetBlendState(&blend,factor,&samples);
        dc->OMGetRenderTargets(UINT(std::size(targets)),targets,&depth);
        if(hs)dc->HSSetShader(nullptr,nullptr,0);
        if(ds)dc->DSSetShader(nullptr,nullptr,0);
        if(gs)dc->GSSetShader(nullptr,nullptr,0);
    }
    ~HostState(){
        dc->IASetPrimitiveTopology(topology);
        if(all){
            dc->IASetInputLayout(layout.Get());
            dc->IASetVertexBuffers(0,1,buffer.GetAddressOf(),&stride,&offset);
            dc->PSSetConstantBuffers(13,1,constants.GetAddressOf());
            dc->PSSetSamplers(15,1,sampler.GetAddressOf());
        }
        else dc->VSSetConstantBuffers(13,1,constants.GetAddressOf());
        dc->VSSetShader(vs.Get(),nullptr,0);
        if(hs)dc->HSSetShader(hs.Get(),nullptr,0);
        if(ds)dc->DSSetShader(ds.Get(),nullptr,0);
        if(gs)dc->GSSetShader(gs.Get(),nullptr,0);
        dc->PSSetShader(ps.Get(),nullptr,0);
        dc->RSSetState(raster.Get());
        dc->RSSetViewports(areas,viewports);
        dc->OMSetBlendState(blend.Get(),factor,samples);
        UINT used=UINT(std::size(targets));
        while(used && !targets[used-1])used--;
        dc->OMSetRenderTargets(used,targets,depth.Get()); // before a texture that was the target is read
        if(all)dc->PSSetShaderResources(0,1,resource.GetAddressOf());
        for(auto t:targets)if(t)t->Release();
    }
    HostState(const HostState&)=delete;
    HostState& operator=(const HostState&)=delete;
};
}
