cbuffer Shape : register(b0) {
    float4 color;
    uint width, height, count, tileOffset;
    // Band masks follow the active edges, packed four per constant. FigurePainter takes nothing wider or higher than
    // 1024, so there are 128 bands at most, and 8 bits hold the number of a tile.
    float4 edges[256+64];
};
RWTexture2D<float4> target : register(u0);

// Integrate the area to the right of each directed edge inside the pixel.
float integrate(uint2 id, uint start, uint end, float area) {
    [loop] for (uint i = start; i < end; ++i) {
        float4 edge = edges[i];
        float y0 = max(min(edge.y,edge.z), float(id.y));
        float y1 = min(max(edge.y,edge.z), float(id.y + 1));
        if (y0 >= y1) continue;
        float2 x = edge.x + (float2(y0,y1) - edge.y) * edge.w - float(id.x);
        float left = min(x.x,x.y), right = max(x.x,x.y);
        float a = saturate(left), b = saturate(right);
        // The area beside a steep edge needs no division by its width, which has hardly any digits left.
        float coverage = (right-left<1e-4) ? 1-0.5*(a+b) : (a==b) ? 1-a : (max(-left,0.0) + (b-a)*(1-0.5*(a+b))) / (right-left);
        area += coverage * (y1-y0) * (edge.z>edge.y ? 1.0 : -1.0);
    }
    return area;
}

void fillPixel(uint2 id) {
    float area = integrate(id.xy, 0, count, 0);
    float alpha = saturate(abs(area)) * color.a;
    target[id.xy] = float4(color.rgb * alpha, alpha);
}

void fillBandPixel(uint2 id) {
    uint band = id.y >> (height<=256 ? 1 : height<=512 ? 2 : 3);
    [branch] if(tileOffset){
        uint k=band+tileOffset;
        uint4 f=asuint(edges[count+k/4]);
        uint2 p=(k&2)?f.zw:f.xy;
        uint limits=(k&1)?p.y:p.x;
        uint x=id.x>>3;
        bool clear=x<(limits&255)||x>=(limits>>24);
        bool fill=x>=((limits>>8)&255)&&x<((limits>>16)&255);
        [branch] if(limits && (fill||clear)){
            float a=fill?color.a:0;
            target[id.xy]=float4(color.rgb*a,a);
            return;
        }
    }
    uint4 flags = asuint(edges[count+band/4]);
    uint2 pair = (band&2) ? flags.zw : flags.xy;
    uint bits = (band&1) ? pair.y : pair.x;
    uint blockSize = (count+31)/32;
    float area = 0;
    // Traverse the original edge order to keep the floating-point sum identical.
    [loop] while (bits) {
        uint start = firstbitlow(bits) * blockSize;
        bits &= bits-1;
        area = integrate(id.xy, start, min(start+blockSize,count), area);
    }
    float alpha = saturate(abs(area)) * color.a;
    target[id.xy] = float4(color.rgb * alpha, alpha);
}

[numthreads(8,8,1)]
void paint(uint3 id : SV_DispatchThreadID) {
    if(id.x<width && id.y<height)fillPixel(id.xy);
}
[numthreads(32,2,1)]
void paintBands(uint3 id : SV_DispatchThreadID) {
    if(id.x<width && id.y<height)fillBandPixel(id.xy);
}
