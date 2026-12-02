struct State {
    uint offset, width, height, flags;
    uint test, clampLow, clampHigh, fba;
    uint blend, fixedAlpha, padding0, padding1;
};
[[vk::push_constant]] ConstantBuffer<State> state;
[[vk::binding(0,0)]] StructuredBuffer<uint> pixels;
struct VertexOut {
    float4 position : SV_Position;
    [[vk::location(0)]] noperspective float3 stq : TEXCOORD0;
    [[vk::location(1)]] noperspective float4 shade : COLOR0;
};
VertexOut vsMain([[vk::location(0)]] float3 position : POSITION,
                 [[vk::location(1)]] float3 stq : TEXCOORD0,
                 [[vk::location(2)]] float4 shade : COLOR0) {
    VertexOut o; o.position=float4(position,1); o.stq=stq; o.shade=shade; return o;
}
int wrapCoord(int c, int size, uint mode) {
    return mode==1 ? clamp(c,0,size-1) : (c & (size-1));
}
float4 samplePoint(int2 uv) {
    uv.x=wrapCoord(uv.x,int(state.width),state.clampLow&3);
    uv.y=wrapCoord(uv.y,int(state.height),(state.clampLow>>2)&3);
    uint v=pixels[state.offset+uv.y*state.width+uv.x];
    return float4(v&255,(v>>8)&255,(v>>16)&255,v>>24);
}
struct FragmentOut {
    [[vk::location(0)]] [[vk::index(0)]] float4 color : SV_Target0;
    [[vk::location(0)]] [[vk::index(1)]] float4 factor : SV_Target1;
};
FragmentOut psMain(VertexOut i) {
    uint4 shade=uint4(clamp(i.shade,0.0,255.0));
    uint4 c=shade;
    if(state.flags&1) {
        precise float2 uv;
        if(state.flags&4) uv=i.stq.xy;
        else uv=i.stq.xy/(abs(i.stq.z)>1e-8?i.stq.z:1)*float2(state.width,state.height);
        float4 tex;
        if(state.flags&2) {
            precise float2 at=uv-0.5; int2 base=int2(floor(at)); precise float2 f=at-float2(base);
            precise float4 a=samplePoint(base), b=samplePoint(base+int2(1,0)), d=samplePoint(base+int2(0,1)), e=samplePoint(base+1);
            precise float4 top=a+(b-a)*f.x, bottom=d+(e-d)*f.x;
            tex=floor(top+(bottom-top)*f.y+0.5);
        } else tex=samplePoint(int2(uv));
        uint4 t=uint4(tex); uint mode=(state.flags>>3)&3; bool tcc=(state.flags&32)!=0;
        if(mode==0) c=uint4(min((t.rgb*shade.rgb)>>7,255),tcc?min((t.a*shade.a)>>7,255):shade.a);
        else if(mode==1) c=uint4(t.rgb,tcc?t.a:shade.a);
        else c=uint4(min(((t.rgb*shade.rgb)>>7)+shade.a,255),tcc?(mode==2?min(t.a+shade.a,255):t.a):shade.a);
    }
    if(state.test&1) {
        uint method=(state.test>>1)&7, ref=(state.test>>4)&255; bool pass=false;
        if(method==1) pass=true;
        else if(method==2) pass=c.a<ref;
        else if(method==3) pass=c.a<=ref;
        else if(method==4) pass=c.a==ref;
        else if(method==5) pass=c.a>=ref;
        else if(method==6) pass=c.a>ref;
        else if(method==7) pass=c.a!=ref;
        if(!pass) discard;
    }
    float alpha=float(c.a)/128.0;
    if(state.fba) c.a|=128;
    FragmentOut o; o.color=float4(c)/255.0;
    o.factor=float4(0,0,0,alpha); return o;
}
