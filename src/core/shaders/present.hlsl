struct Vertex { float4 pos:SV_POSITION; float2 uv:TEXCOORD; };
Vertex quad(uint id:SV_VertexID) {
    Vertex v;
    v.uv=float2((id<<1)&2,id&2);
    v.pos=float4(v.uv*float2(2,-2)+float2(-1,1),0,1);
    return v;
}
Texture2D<float4> surface:register(t0);
SamplerState filtering:register(s0);
// In pixels. The derivatives of uv are too coarse to tell it for outputs wider than about 2900.
cbuffer Output:register(b0) { float2 outputSize; };
float4 footprintAverage(Vertex v) {
    uint w,h;
    surface.GetDimensions(w,h);
    float2 size=float2(w,h);
    float2 at=floor(v.uv*outputSize);
    float2 footprint=size/outputSize;
    // Cover the source area of each output pixel in a single pass.
    float2 lo=at*footprint;
    float2 hi=min(lo+footprint,size);
    float4 total=0;
    [branch] if(all(footprint<=1.0)){
        total=surface.SampleLevel(filtering,(at+0.5)/outputSize,0);
    }else if(any(footprint>32)){
        // Bound the work per pixel for very small panels, at about what the exact way takes up to here.
        [loop] for(int j=0;j<16;j++)
            [loop] for(int i=0;i<16;i++)
                total+=surface.SampleLevel(filtering,(lo+(float2(i,j)+0.5)*footprint/16)/size,0);
        total/=256;
    }else{
        // One bilinear tap reads a 2x2 block. Placing it by the two coverage weights on each
        // axis returns their weighted mean, so the area average stays exact with 1/4 of the reads.
        int2 first=int2(lo),last=int2(ceil(hi));
        [loop] for(int y=first.y;y<last.y;y+=2){
            float wy0=min(hi.y,y+1.0)-max(lo.y,float(y));
            float wy1=max(0.0,min(hi.y,y+2.0)-max(lo.y,y+1.0));
            float sy=wy0+wy1;
            [loop] for(int x=first.x;x<last.x;x+=2){
                float wx0=min(hi.x,x+1.0)-max(lo.x,float(x));
                float wx1=max(0.0,min(hi.x,x+2.0)-max(lo.x,x+1.0));
                float sx=wx0+wx1;
                float2 tap=float2(x+0.5+wx1/sx,y+0.5+wy1/sy);
                total+=surface.SampleLevel(filtering,tap/size,0)*(sx*sy);
            }
        }
        total/=footprint.x*footprint.y;
    }
    return total;
}
float4 pixel(Vertex v):SV_TARGET { return float4(footprintAverage(v).rgb,1); }
