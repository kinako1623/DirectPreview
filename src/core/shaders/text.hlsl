// Text outlines as line segments. Each segment draws one small quad into a mask:
// red sums the signed area to its right (the fill), green keeps the nearest distance (the outline).
static const float side=2048; // TextPainter::side
struct Edge { float4 seg : EDGE; float2 ext : EXTENT; uint id : SV_VertexID; };
struct Line { float4 pos : SV_Position; nointerpolation float4 seg : EDGE; nointerpolation float radius : RADIUS; };
float4 place(float2 p,float2 size) { return float4(p.x/size.x*2-1,1-p.y/size.y*2,0,1); }

// ext.x is the right end of the glyph, always a whole pixel.
Line fillEdge(Edge i) {
    Line o;
    o.seg=i.seg;o.radius=0;
    float2 lo=floor(min(i.seg.xy,i.seg.zw)), hi=float2(i.ext.x,ceil(max(i.seg.y,i.seg.w)));
    o.pos=place(lerp(lo,hi,float2(i.id&1,i.id>>1)),side);
    return o;
}
float4 fillArea(Line v) : SV_Target {
    float2 id=floor(v.pos.xy);
    float a0=v.seg.y,a1=v.seg.w;
    float y0=max(min(a0,a1),id.y),y1=min(max(a0,a1),id.y+1);
    if(y0>=y1)return 0;
    float2 x=v.seg.x+(float2(y0,y1)-a0)*((v.seg.z-v.seg.x)/(a1-a0))-id.x;
    float l=min(x.x,x.y),h=max(x.x,x.y),a=saturate(l),b=saturate(h);
    float c=(h-l<1e-4)?1-.5*(a+b):(a==b)?1-a:(max(-l,0)+(b-a)*(1-.5*(a+b)))/(h-l);
    return float4(c*(y1-y0)*(a1>a0?1:-1),0,0,0);
}

Line strokeEdge(Edge i) {
    Line o;
    o.seg=i.seg;o.radius=i.ext.y;
    float2 d=i.seg.zw-i.seg.xy;
    float n=length(d),e=i.ext.y>0?i.ext.y+1:0;
    d=n>1e-5?d/n:float2(1,0);
    float2 p=((i.id&1)?i.seg.zw+d*e:i.seg.xy-d*e)+float2(-d.y,d.x)*((i.id>>1)?e:-e);
    o.pos=place(p,side);
    return o;
}
// The host joins and caps outlines round, which is every point within half the width of the segment.
float4 strokeArea(Line v) : SV_Target {
    float2 p=v.pos.xy-v.seg.xy,d=v.seg.zw-v.seg.xy;
    float t=saturate(dot(p,d)/max(dot(d,d),1e-9));
    return float4(0,min(saturate(v.radius-length(p-d*t)+.5),2*v.radius),0,0);
}

struct Glyph { float4 rect : RECT; float4 move : MOVE; float4 fill : FILL; float4 stroke : STROKE; uint id : SV_VertexID; };
struct Cell { float4 pos : SV_Position; nointerpolation float2 move : MOVE; nointerpolation float4 fill : FILL; nointerpolation float4 stroke : STROKE; };
Texture2D<float2> mask : register(t0);
Cell glyph(Glyph i) {
    Cell o;
    o.pos=place(lerp(i.rect.xy,i.rect.zw,float2(i.id&1,i.id>>1)),i.move.zw);
    o.move=i.move.xy;o.fill=i.fill;o.stroke=i.stroke;
    return o;
}
// The outline goes under the fill. The colors come as they are and leave multiplied by their alpha, like the host's.
float4 glyphColor(Cell v) : SV_Target {
    float2 m=mask.Load(int3(v.pos.xy+v.move,0));
    float4 f=float4(v.fill.rgb,1)*(v.fill.a*saturate(abs(m.x))), s=float4(v.stroke.rgb,1)*(v.stroke.a*m.y);
    return f+s*(1-f.a);
}
