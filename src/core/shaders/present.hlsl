struct Vertex { float4 pos:SV_POSITION; float2 uv:TEXCOORD; };
Vertex quad(uint id:SV_VertexID) {
    Vertex v;
    v.uv=float2((id<<1)&2,id&2);
    v.pos=float4(v.uv*float2(2,-2)+float2(-1,1),0,1);
    return v;
}
Texture2D<float4> surface:register(t0);
// The last slots, which nothing of the host's is in: this also draws on its context.
SamplerState filtering:register(s15);
// In pixels, and what follows from it for every pixel alike. The derivatives of uv are too coarse to tell the size for
// outputs wider than about 2900.
cbuffer Sizes:register(b13) {
    float2 footprint; // how much of the source a pixel of the output covers
    float2 texel;     // 1 over the size of the source
    float2 last;      // the size of the source
    float2 shrink;    // 1 over the footprint
};
float4 at(float2 p) { return surface.SampleLevel(filtering,p*texel,0); }
float4 pixel(float4 pos:SV_POSITION,float2 uv:TEXCOORD):SV_TARGET {
    float2 o=floor(uv*last*shrink);
    // Cover the source area of each output pixel in a single pass.
    float2 lo=o*footprint;
    float4 total=0;
    [branch] if(any(footprint>32)){
        // Bound the work per pixel for very small panels, at about what the exact way takes up to here.
        [loop] for(int j=0;j<16;j++)
            [loop] for(int i=0;i<16;i++)
                total+=at(lo+(float2(i,j)+.5)*footprint/16);
        total/=256;
    }else{
        // One bilinear tap reads a 2x2 block. Placing it by the two coverage weights on each
        // axis returns their weighted mean, so the area average stays exact with 1/4 of the reads.
        float2 hi=min(lo+footprint,last);
        int2 first=int2(lo),end=int2(ceil(hi));
        [loop] for(int y=first.y;y<end.y;y+=2){
            float wy0=min(hi.y,y+1.0)-max(lo.y,float(y)),wy1=max(0.0,min(hi.y,y+2.0)-max(lo.y,y+1.0)),sy=wy0+wy1;
            [loop] for(int x=first.x;x<end.x;x+=2){
                float wx0=min(hi.x,x+1.0)-max(lo.x,float(x)),wx1=max(0.0,min(hi.x,x+2.0)-max(lo.x,x+1.0)),sx=wx0+wx1;
                total+=at(float2(x+0.5+wx1/sx,y+0.5+wy1/sy))*(sx*sy);
            }
        }
        total*=shrink.x*shrink.y;
    }
    return float4(total.rgb,1);
}
// Where a pixel of the output covers no more than one of the source.
float4 samePixel(float4 pos:SV_POSITION,float2 uv:TEXCOORD):SV_TARGET {
    return float4(at(mad(floor(uv*last*shrink),footprint,footprint*.5)).rgb,1);
}
