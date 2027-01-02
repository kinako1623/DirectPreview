// A figure, drawn straight into its texture. What the pieces cover is added up, each times the color of the figure.

// The curves of one figure. They come as constants, which takes fewer calls than a vertex buffer. The slot is the last one,
// where the host has nothing.
cbuffer Figure : register(b13) {
    float4 how,color;
    uint quads;       // for each curve
    float2 scale;     // from pixels to the target: 2, -2 over the size
    float ground;     // 1 if the texture starts out full of the color, 0 if empty
    struct { float4 a,b; } curves[2046];
};
// An instance is one quad, with its corners in the order of a strip.
struct Piece { float4 a,b; float i; bool2 corner; };
Piece piece(uint instance,uint id) {
    Piece o;
    uint k=instance/quads;
    o.a=curves[k].a;o.b=curves[k].b;o.i=instance-k*quads;o.corner=(id&uint2(1,2))!=0;
    return o;
}
float4 place(bool there,float2 p) { return float4(there?mad(p,scale,float2(-1,1)):0,0,1); }
// Half the slope of an edge that counts as upright. Dividing by less would leave hardly any digits.
static const float upright=1./2048;

// The curve as ((c3*t+3*d0)*t+3*e)*t+p0. Its derivative is 3*((c3*t+2*d0)*t+e).
struct Curve { float2 p0,e,d0,c3; float bend; };
Curve curve(Piece c) {
    Curve o;
    float2 d1=mad(c.b.xy,-2,c.a.zw)+c.b.zw;
    o.p0=c.a.xy;
    o.e=c.a.zw-c.a.xy;
    o.d0=mad(c.a.zw,-2,c.a.xy)+c.b.xy;
    o.c3=d1-o.d0;
    float2 bend=max(abs(o.d0),abs(d1));
    o.bend=dot(bend,bend);
    return o;
}
float2 along(Curve c,float t) { return mad(mad(mad(c.c3,t,3*c.d0),t,3*c.e),t,c.p0); }
// How many straight edges stay within 1/16 pixel of the curve, or of one that bends more. FigurePainter::paint() has to find
// the same.
float parts(float bend,float more) { return max(ceil(sqrt(sqrt(144*more*more*bend))),1); }
// A pixel whose center is this far from a line of the direction d still touches it. The 1/32 is for the rounding of the corners,
// and leans with the line, or little of it would be left beside one that is nearly level.
float reach(float2 d) { return (.5+1./32)*(abs(d.x)+abs(d.y)); }

// There are two ways to fill. With a texture that is full already, how.y is 1 or -1, and what is to the left of the edges on
// the left side goes away, and what is to the right of those on the right side, which go down or up.
// With an empty one, what is to the right of an edge that goes down or up is added, and what is to the right of the others
// taken away. Only what is between an edge and a pixel column through the middle of the figure, how.x, is filled: right of
// it all of the height is taken away again. A closed figure adds up to the same.
// The edges end at whole 1/1024 of a row. The 16 bits of the texture hold these to the last digit, so that in an opaque figure
// what the edges of a row add up to beside them is all or nothing.
struct Edge {
    float4 pos : SV_Position;
    nointerpolation float4 color : COLOR; // times the sign
    nointerpolation float4 rows : ROWS;   // top, bottom, 2*top, middle column of the figure
    nointerpolation float4 span : SPAN;   // where it is in a row: factor and offset of x, half the slope. 1/(2*|slope|)
    nointerpolation float2 lean : LEAN;   // |slope|/2 and 1, or 0 and 0 if the edge is upright
};
Edge edge(bool full,uint instance,uint id) {
    Edge o;
    Piece c=piece(instance,id);
    Curve f=curve(c);
    float n=parts(f.bend,1),i=c.i,j=i+1,r=1/n;
    float2 s=along(f,i*r),e=j<n?along(f,j*r):c.b.zw;
    s.y=round(s.y*1024)/1024;e.y=round(e.y*1024)/1024;
    float2 d=e-s,t=d.y>0?s:e;
    float left=min(s.x,e.x),right=max(s.x,e.x),bottom=max(s.y,e.y),slope=d.x/d.y;
    bool down=d.y*how.y>0;
    float2 p;
    p.y=c.corner.y?ceil(bottom):floor(t.y);
    // The side along the edge leans with it. Over two rows at most a box is no larger.
    float2 side=abs(d.y)<1?float2(floor(left),ceil(right)):mad(slope,p.y-t.y,t.x)+float2(-1,1)*reach(float2(1,slope));
    float way=!full || down?1:-1;
    if(full)p.x=down?(c.corner.x?how.z:side.x):(c.corner.x?side.y:0);
    else{
        // An edge across the column takes the box around both.
        bool2 beside=float2(right,-left)<=float2(how.x,-how.x);
        p.x=c.corner.x?(beside.x?how.x:beside.y?max(side.y,how.x):ceil(right)):(beside.y?how.x:beside.x?min(side.x,how.x):floor(left));
    }
    slope*=.5;
    float lean=abs(slope)<upright?0:abs(slope);
    o.color=!full && down?color:-color;
    o.rows=float4(t.y,bottom,2*t.y,how.x);
    o.span=float4(way,.5-way*t.x,-way*slope,.25/max(lean,upright));
    o.lean=float2(lean,lean>0);
    o.pos=place(i<n && d.y!=0,p);
    return o;
}
Edge fullEdge(uint instance : SV_InstanceID,uint id : SV_VertexID) { return edge(true,instance,id); }
Edge emptyEdge(uint instance : SV_InstanceID,uint id : SV_VertexID) { return edge(false,instance,id); }
// In this row the edge spans m-w to m+w, measured from the far side of the pixel. The covered area is the integral of
// saturate over that span, divided by the slope. Beyond the edge it is all of the height, to the last digit.
// The box has no rows that the edge does not reach.
float4 area(bool full,Edge v) {
    float y0=max(v.pos.y-.5,v.rows.x),y1=min(v.pos.y+.5,v.rows.y),h=y1-y0;
    float m=mad(y0+y1-v.rows.z,v.span.z,mad(v.pos.x,v.span.x,v.span.y));
    float a=saturate(mad(-h,v.lean.x,m)),b=max(mad(h,v.lean.x,m),0),k=min(b,1);
    float area=a>=v.lean.y?h*a:mad(k,mad(b,2,-k),-a*a)*v.span.w;
    if(!full)area-=v.pos.x>v.rows.w?h:0;
    return v.color*area;
}
float4 fullArea(Edge v) : SV_Target { return area(true,v); }
float4 emptyArea(Edge v) : SV_Target { return area(false,v); }

// A line in pieces from one side to the other. The four edges of a piece are worked out side by side, each from one corner to
// the next.
struct Band {
    float4 pos : SV_Position;
    nointerpolation float4 x : ONE;     // corners, x-.5
    nointerpolation float4 y : TWO;     // y+.5
    nointerpolation float4 slope : SLOPE; // of the edges, halved
    nointerpolation float4 scale : SCALE; // 1/(4*slope), with the sign of the way down
    nointerpolation float4 color : COLOR;
};
Band band(float2 p,float2 q,float2 g,float2 k,float2 at,bool there) { // the corners in order, and where this vertex goes
    Band o;
    float4 x=float4(p.x,q.x,g.x,k.x),y=float4(p.y,q.y,g.y,k.y),dx=x.yzwx-x,dy=y.yzwx-y;
    o.x=x-.5;o.y=y+.5;
    o.slope=dy!=0?.5*dx/dy:0;
    o.scale=(dy>0?.25:-.25)/max(abs(o.slope),upright);
    o.color=color;
    o.pos=place(there,at);
    return o;
}
// Along a curve. how.x: how far the sides are from it.
Band curveBand(uint instance : SV_InstanceID,uint id : SV_VertexID) {
    Piece c=piece(instance,id);
    Curve f=curve(c);
    float n=parts(f.bend,2),i=c.i,j=i+1,r=1/n,t=i*r,u=j*r; // the outer side bends up to twice as far as the middle
    bool inside=j<n;
    float2 s=along(f,t),e=inside?along(f,u):c.b.zw;
    float2 a=mad(mad(f.c3,t,2*f.d0),t,f.e),b=inside?mad(mad(f.c3,u,2*f.d0),u,f.e):c.b.zw-c.b.xy;
    a=float2(-a.y,a.x)*(how.x*rsqrt(max(dot(a,a),1e-18)));
    b=float2(-b.y,b.x)*(how.x*rsqrt(max(dot(b,b),1e-18)));
    // A box along the piece. The sides bend less than it is long, so what they lean at its ends does not reach the other end.
    float2 along_=e-s;
    float l=dot(along_,along_);
    along_=l>1e-12?along_*rsqrt(l):float2(1,0);
    float2 far_=float2(c.corner.x?dot(e-s,along_)+abs(dot(b,along_)):-abs(dot(a,along_)),c.corner.y?how.x:-how.x)+(c.corner?reach(along_):-reach(along_));
    return band(s+a,e+b,e-b,s-a,s+along_*far_.x+float2(-along_.y,along_.x)*far_.y,i<n);
}
// Where there are corners, the four points of a curve are those of one straight piece.
Band cornerBand(uint instance : SV_InstanceID,uint id : SV_VertexID) {
    Piece c=piece(instance,id);
    float2 p=c.a.xy,q=c.a.zw,g=c.b.xy,k=c.b.zw,u=(q-p)+(g-k);
    u=dot(u,u)>1e-12?normalize(u):float2(1,0);
    float4 x=float4(p.x,q.x,g.x,k.x)-p.x,y=float4(p.y,q.y,g.y,k.y)-p.y,a=mad(x,u.x,y*u.y),b=mad(y,u.x,-x*u.y); // along it and across
    float2 lo=float2(min(min(a.x,a.y),min(a.z,a.w)),min(min(b.x,b.y),min(b.z,b.w)))-reach(u);
    float2 hi=float2(max(max(a.x,a.y),max(a.z,a.w)),max(max(b.x,b.y),max(b.z,b.w)))+reach(u);
    float2 at=c.corner?hi:lo;
    return band(p,q,g,k,p+u*at.x+float2(-u.y,u.x)*at.y,true);
}
// What is to the right of each edge, as in figureArea. The corners are cut off at the row once for both of their edges.
float4 bandArea(Band v) : SV_Target {
    float4 y=v.y-v.pos.y,s=saturate(y),e=s.yzwx,h=e-s,w=abs(h*v.slope);
    float4 m=mad(mad(y,2,-s)-e,v.slope,v.pos.x-v.x);
    float4 a=saturate(m-w),b=max(m+w,0),k=min(b,1);
    float4 area=abs(v.slope)<upright?h*saturate(m):a>=1?h:mad(k,mad(b,2,-k),-a*a)*v.scale;
    return v.color*abs(dot(area,1));
}

// The whole of the texture in what it starts out with.
void figureAll(uint id : SV_VertexID,out float4 pos : SV_Position,out nointerpolation float4 all : COLOR) {
    pos=float4(id&1?3:-1,id&2?-3:1,0,1);
    all=color*ground;
}
float4 allArea(float4 pos : SV_Position,nointerpolation float4 all : COLOR) : SV_Target { return all; }
