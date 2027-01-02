// Text outlines as curves of four points, cut into straight edges here. Each edge draws one small quad into a mask:
// red sums the signed area between it and the middle column of the glyph (the fill), green keeps the nearest distance
// (the outline). As every outline is closed, what is beyond that column cancels out.

static const float side=2048; // TextPainter::side
static const float4 nowhere=float4(0,0,0,1);

// ext: middle column of the glyph, always a whole pixel, and half the line width.
struct Curve { float4 a : CURVE0; float4 b : CURVE1; float2 ext : EXTENT; uint id : SV_VertexID; };

float4 place(float2 p,float2 size) { return float4(mad(p,float2(2,-2)/size,float2(-1,1)),0,1); }

float2 pick(bool2 k,float2 a,float2 b) { return float2(k.x?a.x:b.x,k.y?a.y:b.y); }

// Indexed: four vertices a quad, drawn as the corners 0 1 2 and 2 1 3.
uint quad(uint id) { return id>>2; }
bool2 corner(uint id) { return (id&uint2(1,2))!=0; }

// The edge that this vertex is about, within 1/16 pixel of the curve as long as 64 parts are enough for that.
// False behind the last one. The ends of the curve are the very points that its neighbors have.
bool edge(Curve c,out float2 s,out float2 e) {
    float2 p0=c.a.xy,p1=c.a.zw,p2=c.b.xy,p3=c.b.zw;
    float2 d0=mad(p1,-2,p0)+p2,d1=mad(p2,-2,p1)+p3;
    float2 bend=max(abs(d0),abs(d1));
    float n=clamp(ceil(sqrt(sqrt(144*dot(bend,bend)))),1,64); // Wang: n^4 = (.75/tolerance)^2 * bend^2
    float i=quad(c.id),j=i+1,r=1/n,t=i*r,u=j*r;
    float2 c1=3*(p1-p0),c2=3*d0,c3=d1-d0;
    s=mad(mad(mad(c3,t,c2),t,c1),t,p0);
    e=j<n?mad(mad(mad(c3,u,c2),u,c1),u,p0):p3;
    return i<n;
}

struct Fill {
    float4 pos : SV_Position;
    nointerpolation float4 top : TOP;    // upper end (x-.5, y+.5), height, -slope/2
    nointerpolation float4 scale : SCALE; // |slope|/2, sign/|slope|/2, sign, middle column
};
Fill fillEdge(Curve c) {
    Fill o;
    float2 s,e;
    bool there=edge(c,s,e);
    s.y=round(s.y*1024)/1024;e.y=round(e.y*1024)/1024; // as in figures.hlsl: nothing is left in the mask beside a glyph
    float2 d=e-s,t=d.y>0?s:e;
    float slope=d.x/d.y,sgn=d.y>0?1:-1;
    // Even an upright edge leans by 1/1024, so that dividing by the slope is safe.
    float lean=max(abs(slope),1./1024);
    o.top=float4(t.x-.5,t.y+.5,abs(d.y),-.5*slope);
    o.scale=float4(.5*lean,.5*sgn/lean,sgn,c.ext.x);
    float2 lo=floor(min(s,e)),hi=ceil(max(s,e));
    lo.x=min(lo.x,c.ext.x);hi.x=max(hi.x,c.ext.x);
    o.pos=there && d.y!=0?place(pick(corner(c.id),hi,lo),side):nowhere;
    return o;
}
// In this row the edge spans m-w to m+w, measured leftwards from the right side of the pixel. The covered area is the
// integral of saturate over that span, divided by the slope. The quad has no rows that the edge does not reach.
float fillArea(Fill v) : SV_Target {
    float2 q=v.pos.xy-v.top.xy;
    float y0=max(q.y,0),y1=min(q.y+1,v.top.z),h=y1-y0,w=h*v.scale.x;
    float m=mad(y0+y1,v.top.w,q.x);
    float a=max(m-w,0),b=max(m+w,0),k=min(b,1);
    float area=a<1?mad(k,mad(b,2,-k),-a*a)*v.scale.y:h*v.scale.z; // farther right it is covered all the same
    area-=v.pos.x>v.scale.w?h*v.scale.z:0;
    return area;
}

struct Stroke {
    float4 pos : SV_Position;
    nointerpolation float4 seg : EDGE;   // start, direction
    nointerpolation float4 scale : SCALE; // direction/length^2, radius+.5, 2*radius
};
Stroke strokeEdge(Curve c) {
    Stroke o;
    float2 s,e;
    bool there=edge(c,s,e);
    float2 d=e-s;
    float dd=dot(d,d),r=c.ext.y;
    o.seg=float4(s,d);
    o.scale=float4(d/max(dd,1e-9),r+.5,2*r);
    // Nothing is covered beyond radius+.5. The 1/16 is for the rounding of the corners.
    d=(dd>1e-10?d*rsqrt(dd):float2(1,0))*(r+.5625);
    bool2 k=corner(c.id);
    float2 p=(k.x?e+d:s-d)+(k.y?float2(-d.y,d.x):float2(d.y,-d.x));
    o.pos=there && r>0?place(p,side):nowhere;
    return o;
}
// The host joins and caps outlines round, which is every point within half the width of the segment.
float4 strokeArea(Stroke v) : SV_Target {
    float2 p=v.pos.xy-v.seg.xy;
    p-=v.seg.zw*saturate(dot(p,v.scale.xy));
    return float4(0,min(saturate(v.scale.z-length(p)),v.scale.w),0,0);
}

struct Glyph { float4 rect : RECT; float4 move : MOVE; float4 fill : FILL; float4 stroke : STROKE; uint id : SV_VertexID; };
struct Cell { float4 pos : SV_Position; nointerpolation float2 move : MOVE; nointerpolation float4 fill : FILL; nointerpolation float4 stroke : STROKE; };
Texture2D<float2> mask : register(t0);
// The colors come as they are and leave here multiplied by their alpha, like the host's.
Cell glyph(Glyph i) {
    Cell o;
    o.pos=place(pick(corner(i.id),i.rect.zw,i.rect.xy),i.move.zw);
    o.move=i.move.xy;
    o.fill=float4(i.fill.rgb*i.fill.a,i.fill.a);
    o.stroke=float4(i.stroke.rgb*i.stroke.a,i.stroke.a);
    return o;
}
// The outline goes under the fill.
float4 glyphColor(Cell v) : SV_Target {
    float2 m=mask.Load(int3(v.pos.xy+v.move,0));
    if(!any(m))discard;
    float4 f=v.fill*saturate(abs(m.x));
    return mad(v.stroke,mad(-f.a,m.y,m.y),f);
}
