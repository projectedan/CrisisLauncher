struct Pixel {uint color;uint depths[4];};
[[vk::binding(0,0)]] StructuredBuffer<Pixel> pixels;
[[vk::binding(1,0)]] RWStructuredBuffer<uint> outputPixels;
struct Parameters {uint sourceWidth,sourceHeight,sourceOffset,width;uint height,bgra,fieldMode,oddField;};
[[vk::push_constant]] ConstantBuffer<Parameters> p;
[numthreads(8,8,1)]
void presentMain(uint3 id:SV_DispatchThreadID) {
    if(id.x>=p.width||id.y>=p.height) return;
    float scale=min(float(p.width)/p.sourceWidth,float(p.height)/p.sourceHeight);
    float2 size=float2(p.sourceWidth,p.sourceHeight)*scale;
    float2 position=(float2(id.xy)+0.5-(float2(p.width,p.height)-size)*0.5)/size;
    uint value=0xff000000;
    if(all(position>=0)&&all(position<1)) {
        uint2 source=min(uint2(position*float2(p.sourceWidth,p.sourceHeight)),uint2(p.sourceWidth-1,p.sourceHeight-1));
        if(p.fieldMode) source.y=min(((source.y>>1)<<1)+p.oddField,p.sourceHeight-1);
        value=pixels[p.sourceOffset+source.y*p.sourceWidth+source.x].color|0xff000000;
        if(p.bgra) value=(value&0xff00ff00)|((value&255)<<16)|((value>>16)&255);
    }
    outputPixels[id.y*p.width+id.x]=value;
}
