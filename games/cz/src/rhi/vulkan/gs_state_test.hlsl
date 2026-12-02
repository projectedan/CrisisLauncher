struct Vertex { float4 position; float4 stq; float4 rgba; };
struct State {
    uint textureOffset, textureWidth, textureHeight, flags;
    uint test, alpha, fixedAlpha, fba;
    uint clampLow, clampHigh, fbmsk, zmask;
    uint fog, zpsm, fpsm, colclamp;
    uint4 reserved0, reserved1;
};
struct Primitive {
    Vertex vertices[3]; State state;
    int minX,maxX,minY,maxY;
    uint kind,flatDepth; float inverseArea,winding;
};
struct Parameters { uint width,height,tilesX,pixelOffset; uint primitiveOffset,offsetBase,indexBase,textureOutputOffset; uint renderWidth,renderHeight,renderOffset,initializeOnly; };
[[vk::push_constant]] ConstantBuffer<Parameters> parameters;
[[vk::binding(0,0)]] StructuredBuffer<Primitive> primitives;
[[vk::binding(1,0)]] StructuredBuffer<uint> offsets;
[[vk::binding(2,0)]] StructuredBuffer<uint> indices;
[[vk::binding(3,0)]] RWStructuredBuffer<uint> textures;
struct Pixel { uint color; uint depths[4]; };
[[vk::binding(4,0)]] StructuredBuffer<Pixel> initialPixels;
[[vk::binding(5,0)]] RWStructuredBuffer<Pixel> outputPixels;

uint4 unpack(uint v) { return uint4(v&255,(v>>8)&255,(v>>16)&255,v>>24); }
uint pack(uint4 v) { return v.x|(v.y<<8)|(v.z<<16)|(v.w<<24); }
int wrapCoord(int c,int size,uint mode,uint lo,uint hi) {
    if(mode==0) return c&(size-1);
    if(mode==1) return clamp(c,0,size-1);
    if(mode==2) return min(max(c,int(lo)),int(hi));
    return (c&int(lo))|int(hi);
}
float4 pointSample(State s,int2 uv) {
    uint minU=(s.clampLow>>4)&1023, maxU=(s.clampLow>>14)&1023;
    uint minV=((s.clampLow>>24)|(s.clampHigh<<8))&1023, maxV=(s.clampHigh>>2)&1023;
    uv.x=wrapCoord(uv.x,int(s.textureWidth),s.clampLow&3,minU,maxU);
    uv.y=wrapCoord(uv.y,int(s.textureHeight),(s.clampLow>>2)&3,minV,maxV);
    return float4(unpack(textures[s.textureOffset+uv.y*s.textureWidth+uv.x]));
}
uint4 sampleTexture(State s,float2 uv) {
    if(!(s.flags&2)) return uint4(pointSample(s,int2(uv)));
    precise float2 at=uv-0.5; int2 base=int2(floor(at)); precise float2 f=at-float2(base);
    precise float4 a=pointSample(s,base),b=pointSample(s,base+int2(1,0)),c=pointSample(s,base+int2(0,1)),d=pointSample(s,base+1);
    precise float4 top=a+(b-a)*f.x,bottom=c+(d-c)*f.x;
    return uint4(clamp(floor(top+(bottom-top)*f.y+0.5),0.0,255.0));
}
bool alphaPass(uint test,uint alpha) {
    if(!(test&1)) return true;
    uint mode=(test>>1)&7,ref=(test>>4)&255;
    if(mode==0) return false;
    if(mode==1) return true;
    if(mode==2) return alpha<ref;
    if(mode==3) return alpha<=ref;
    if(mode==4) return alpha==ref;
    if(mode==5) return alpha>=ref;
    if(mode==6) return alpha>ref;
    return alpha!=ref;
}
int3 selectRGB(uint selector,int3 source,int3 dest) { return selector==0?source:(selector==1?dest:int3(0,0,0)); }

bool fragment(Primitive p,float2 pixel,out uint4 color,out uint z) {
    State s=p.state; float4 shade; float fog; float2 uv=0;
    color=0; z=0;
    if(p.kind==0) {
        precise float x0=p.vertices[0].position.x,y0=p.vertices[0].position.y;
        precise float x1=p.vertices[1].position.x,y1=p.vertices[1].position.y;
        precise float x2=p.vertices[2].position.x,y2=p.vertices[2].position.y;
        if(p.inverseArea==0) return false;
        precise float winding=p.winding,invDenom=p.inverseArea;
        precise float px=float(pixel.x)+0.5,py=float(pixel.y)+0.5;
        precise float w0=(((y1-y2)*(px-x2)+(x2-x1)*(py-y2))*winding)*invDenom;
        precise float w1=(((y2-y0)*(px-x2)+(x0-x2)*(py-y2))*winding)*invDenom;
        precise float w2=1-w0-w1;
        if(w0 < -1e-4 || w1 < -1e-4 || w2 < -1e-4) return false;
#ifdef GS_FP64_DEPTH
        double depth=double(p.vertices[0].position.z)*double(w0)+double(p.vertices[1].position.z)*double(w1)+double(p.vertices[2].position.z)*double(w2);
#else
        precise float depth=p.vertices[0].position.z*w0+p.vertices[1].position.z*w1+p.vertices[2].position.z*w2;
#endif
        z=uint(depth+0.5);
        precise float4 interpolated=p.vertices[0].rgba*w0+p.vertices[1].rgba*w1+p.vertices[2].rgba*w2;
        shade=(s.flags&8)?interpolated:p.vertices[2].rgba;
        precise float4 stq=p.vertices[0].stq*w0+p.vertices[1].stq*w1+p.vertices[2].stq*w2;
        if(s.flags&4) uv=float2(uint(stq.x)&65535,uint(stq.y)&65535)/16.0;
        else uv=stq.xy/(abs(stq.z)>1e-8?stq.z:1)*float2(s.textureWidth,s.textureHeight);
        precise float f=p.vertices[0].position.w*w0+p.vertices[1].position.w*w1+p.vertices[2].position.w*w2;
        fog=clamp(int(f),0,255);
    } else if(p.kind==1) {
        int2 start=min(int2(p.vertices[0].position.xy),int2(p.vertices[1].position.xy));
        int2 span=max(abs(int2(p.vertices[1].position.xy)-int2(p.vertices[0].position.xy)),1);
        precise float2 t=(float2(pixel-start)+0.5)/float2(span);
        float2 a,b;
        if(s.flags&4) {
            a=float2(uint2(p.vertices[0].stq.xy)>>4); b=float2(uint2(p.vertices[1].stq.xy)>>4);
        } else {
            float qa=abs(p.vertices[0].stq.z)>1e-8?p.vertices[0].stq.z:1;
            float qb=abs(p.vertices[1].stq.z)>1e-8?p.vertices[1].stq.z:1;
            a=p.vertices[0].stq.xy/qa*float2(s.textureWidth,s.textureHeight);
            b=p.vertices[1].stq.xy/qb*float2(s.textureWidth,s.textureHeight);
        }
        precise float2 at=a+(b-a)*t;
        if(s.flags&4) { int2 fixed=int2(at*16+0.5); fixed=clamp(fixed,0,65535); uv=float2(fixed)/16.0; }
        else uv=at;
        shade=p.vertices[1].rgba; fog=p.vertices[1].position.w; z=p.flatDepth;
    } else {
        shade=p.vertices[0].rgba; fog=p.vertices[0].position.w; z=p.flatDepth;
    }
    uint4 v=uint4(clamp(shade,0.0,255.0)); color=v;
    // The software reference's points go directly to WritePixel, even if TME is set.
    if((s.flags&1)&&p.kind!=2) {
        uint4 t=sampleTexture(s,uv); uint mode=(s.flags>>8)&3; bool tcc=(s.flags&1024)!=0;
        if(mode==0) color=uint4(min((t.rgb*v.rgb)>>7,255),tcc?min((t.a*v.a)>>7,255):v.a);
        else if(mode==1) color=uint4(t.rgb,tcc?t.a:v.a);
        else color=uint4(min(((t.rgb*v.rgb)>>7)+v.a,255),tcc?(mode==2?min(t.a+v.a,255):t.a):v.a);
    }
    if(s.flags&64) {
        uint f=uint(fog); uint3 fc=unpack(s.fog).rgb;
        color.rgb=((f*color.rgb)>>8)+(((255-f)*fc)>>8);
    }
    return true;
}

[numthreads(8,8,1)]
void csMain(uint3 id:SV_DispatchThreadID,uint3 group:SV_GroupID) {
    uint rw=parameters.renderWidth?parameters.renderWidth:parameters.width;
    uint rh=parameters.renderHeight?parameters.renderHeight:parameters.height;
    if(id.x>=rw||id.y>=rh) return;
    bool nativeResolution=rw==parameters.width&&rh==parameters.height;
    precise float2 nativeSample=nativeResolution?float2(id.xy)+0.5:(float2(id.xy)+0.5)*float2(parameters.width,parameters.height)/float2(rw,rh);
    uint2 nativePixel=min(uint2(nativeSample),uint2(parameters.width-1,parameters.height-1));
    uint localIndex=nativePixel.y*parameters.width+nativePixel.x;
    uint sourceIndex=(parameters.pixelOffset&0x7fffffff)+localIndex;
    uint index=parameters.renderWidth?parameters.renderOffset+id.y*rw+id.x:sourceIndex;
    if(parameters.initializeOnly) {outputPixels[index]=initialPixels[sourceIndex];return;}
    Pixel pixel;
    if(parameters.pixelOffset&0x80000000) pixel=outputPixels[index];
    else pixel=initialPixels[sourceIndex];
    uint tile=(nativePixel.y/8)*parameters.tilesX+nativePixel.x/8;
    uint end=offsets[parameters.offsetBase+tile+1];
    for(uint entry=offsets[parameters.offsetBase+tile];entry<end;++entry) {
        Primitive p=primitives[parameters.primitiveOffset+indices[parameters.indexBase+entry]];
        if(int(nativePixel.x)<p.minX||int(nativePixel.x)>p.maxX||int(nativePixel.y)<p.minY||int(nativePixel.y)>p.maxY) continue;
        // Offline ordered host-upload pixel: no GS draw tests or blend apply.
        if(p.kind==3) { pixel.color=pack(uint4(p.vertices[0].rgba)); continue; }
        if(p.kind==6) { pixel.color=textures[p.state.textureOffset+(nativePixel.y-p.minY)*p.state.textureWidth+nativePixel.x-p.minX]; continue; }
        if(p.kind==5) { pixel.color=0; pixel.depths[0]=0; pixel.depths[1]=0; pixel.depths[2]=0; pixel.depths[3]=0; continue; }
        if(p.kind==4) {
            uint color=pack(uint4(p.vertices[0].rgba));
            if(p.state.fba&&p.state.fpsm!=1) color|=0x80000000;
            pixel.color=(color&~p.state.fbmsk)|(pixel.color&p.state.fbmsk);
            if(p.state.fpsm==1) pixel.color&=0xffffff;
            continue;
        }
        if((p.state.reserved0.z==2&&!(nativePixel.y&1))||(p.state.reserved0.z==3&&(nativePixel.y&1))) continue;
        uint4 source; uint z;
        if(!fragment(p,nativeResolution?float2(id.xy):nativeSample-0.5,source,z)) continue;
        State s=p.state;
        bool rgb=true,alpha=true,depth=true;
        if(!alphaPass(s.test,source.a)) {
            uint fail=(s.test>>12)&3;
            if(fail==0) continue;
            if(fail==1) depth=false;
            if(fail==2) { rgb=false;alpha=false; }
            if(fail==3) { alpha=false;depth=false; }
        }
        uint4 dest=unpack(pixel.color);
        if(s.fpsm==1) dest.a=128;
        if(s.fpsm!=1&&(s.test&0x4000)&&(((dest.a>>7)&1)!=((s.test>>15)&1))) continue;
        uint ztest=(s.test>>17)&3;
        if(ztest==0||(ztest==2&&z<pixel.depths[s.reserved0.x])||(ztest==3&&z<=pixel.depths[s.reserved0.x])) continue;
        if(rgb) {
            uint4 result=source;
            if((s.flags&16)&&!((s.flags&32)&&!(source.a&128))) {
                uint a=s.alpha&3,b=(s.alpha>>2)&3,c=(s.alpha>>4)&3,d=(s.alpha>>6)&3;
                int factor=int(c==0?source.a:(c==1?dest.a:s.fixedAlpha));
                int3 value=((selectRGB(a,int3(source.rgb),int3(dest.rgb))-selectRGB(b,int3(source.rgb),int3(dest.rgb)))*factor>>7)+selectRGB(d,int3(source.rgb),int3(dest.rgb));
                result.rgb=s.colclamp?uint3(clamp(value,0,255)):(uint3(value)&255);
            }
            if(alpha&&s.fba&&s.fpsm!=1) result.a|=128;
            uint packed=pack(result); packed=(packed&~s.fbmsk)|(pixel.color&s.fbmsk);
            if(!alpha) packed=(packed&0xffffff)|(pixel.color&0xff000000);
            pixel.color=s.fpsm==1?(packed&0xffffff):packed;
        }
        if(depth&&!s.zmask) pixel.depths[s.reserved0.x]=z&(s.zpsm==49?0xffffff:(s.zpsm==50||s.zpsm==58?0xffff:0xffffffff));
    }
    outputPixels[index]=pixel;
    if(parameters.textureOutputOffset!=0xffffffff) textures[parameters.textureOutputOffset+localIndex]=pixel.color;
}

