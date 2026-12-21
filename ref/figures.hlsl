cbuffer Shape : register(b0) {
    float4 color;
    uint width, height, count, unused;
    float4 edges[256];
};
RWTexture2D<float4> target : register(u0);

// Integrate the area to the right of each directed edge inside the pixel.
[numthreads(8,8,1)]
void paint(uint3 id : SV_DispatchThreadID) {
    if (id.x >= width || id.y >= height) return;
    float area = 0;
    [loop] for (uint i = 0; i < count; ++i) {
        float4 edge = edges[i];
        float y0 = max(min(edge.y,edge.z), float(id.y));
        float y1 = min(max(edge.y,edge.z), float(id.y + 1));
        if (y0 >= y1) continue;
        float2 x = edge.x + (float2(y0,y1) - edge.y) * edge.w - float(id.x);
        float left = min(x.x,x.y), right = max(x.x,x.y);
        float span = max(right-left, 1e-6);
        float a = saturate(left), b = saturate(right);
        float coverage = (a==b) ? 1-a : (max(-left,0.0) + (b-a)*(1-0.5*(a+b))) / span;
        area += coverage * (y1-y0) * sign(edge.z-edge.y);
    }
    float alpha = saturate(abs(area)) * color.a;
    target[id.xy] = float4(color.rgb * alpha, alpha);
}
