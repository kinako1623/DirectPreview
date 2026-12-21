struct Vertex { float4 pos:SV_POSITION; float2 uv:TEXCOORD; };
Vertex quad(uint id:SV_VertexID) {
    Vertex v;
    v.uv=float2((id<<1)&2,id&2);
    v.pos=float4(v.uv*float2(2,-2)+float2(-1,1),0,1);
    return v;
}
Texture2D<float4> surface:register(t0);
SamplerState filtering:register(s0);
float4 pixel(Vertex v):SV_TARGET {
    uint w,h;
    surface.GetDimensions(w,h);
    float2 size=float2(w,h);
    float2 outputSize=max(1.0,round(1.0/fwidth(v.uv)));
    float2 footprint=size/outputSize;
    if(all(footprint<=1.0))
        return float4(surface.SampleLevel(filtering,v.uv,0).rgb,1);
    // Cover the source area of each output pixel in a single pass.
    float2 lo=floor(v.uv*outputSize)*footprint;
    float2 hi=min(lo+footprint,size);
    float3 total=0;
    if(any(footprint>16)){
        // Bound the work per pixel for very small panels.
        [loop] for(int j=0;j<16;j++)
            [loop] for(int i=0;i<16;i++)
                total+=surface.SampleLevel(filtering,(lo+(float2(i,j)+0.5)*footprint/16)/size,0).rgb;
        return float4(total/256,1);
    }
    [loop] for(int y=int(lo.y);y<hi.y;y++){
        float wy=min(hi.y,y+1.0)-max(lo.y,float(y));
        [loop] for(int x=int(lo.x);x<hi.x;x++){
            float wx=min(hi.x,x+1.0)-max(lo.x,float(x));
            total+=surface.Load(int3(x,y,0)).rgb*(wx*wy);
        }
    }
    return float4(total/(footprint.x*footprint.y),1);
}
