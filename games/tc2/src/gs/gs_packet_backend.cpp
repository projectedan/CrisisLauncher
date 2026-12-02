#include "gs_packet_backend.h"
#include "runtime/gs/gs_cpu_backend.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <map>
#include <unordered_map>
#include <stdexcept>
namespace tc3::gs {
using namespace tc3::rhi;
static auto pagesFor=[](uint32_t psm,uint32_t base,uint32_t bw,uint32_t x,uint32_t y,uint32_t w,uint32_t h) {
        uint32_t pw=64,ph=32;
        switch(psm) {
        case GS_PSM_CT16:case GS_PSM_CT16S:case GS_PSM_Z16:case GS_PSM_Z16S:ph=64;break;
        case GS_PSM_T8:pw=128;ph=64;break;
        case GS_PSM_T4:pw=128;ph=128;break;
        case GS_PSM_CT32:case GS_PSM_CT24:case GS_PSM_Z32:case GS_PSM_Z24:case GS_PSM_T8H:case GS_PSM_T4HL:case GS_PSM_T4HH:break;
        default:throw std::runtime_error("texture dependency format unsupported");
        }
        std::array<bool,512> used{};std::vector<uint32_t> pages;
        if(w&&h) for(uint32_t row=y/ph;row<=(y+h-1)/ph;++row) for(uint32_t col=x/pw;col<=(x+w-1)/pw;++col) {
            const uint32_t page=(base/32+row*((bw*64)/pw)+col)&511;used[page]=true;
            if(base%32) used[(page+1)&511]=true; // Swizzle block offset may spill into the following page.
        }
        for(uint32_t i=0;i<512;++i) if(used[i]) pages.push_back(i);return pages;
    };
struct PacketBackend::Impl {
    PacketProfile profile;std::vector<uint8_t> vram;GSCpuBackend memory;
    GsFrameBuilder builder;std::map<uint32_t,uint32_t> surfaceBanks;
    std::map<std::pair<uint32_t,uint32_t>,uint32_t> depthLayers;
    std::array<uint64_t,512> versions{};uint64_t generation=0;
    std::map<std::array<uint16_t,512>,uint32_t> palettes;uint32_t paletteId=0;
    struct Texture {uint32_t offset,count;};std::unordered_map<std::string,Texture> cache;
    std::multimap<uint64_t,Texture> unique;std::map<std::string,std::vector<uint32_t>> dependencies;
    std::vector<uint32_t> atlas;uint64_t atlasEpoch=0;bool recycleAtlas=false;GSTransferCommand transfer{};
    explicit Impl(PacketProfile p):profile(std::move(p)),builder(profile.width,profile.height,uint32_t(profile.banks.size())) {
        if(profile.banks.empty()||profile.depths.size()>4) throw std::runtime_error("invalid GS adapter profile");
        for(uint32_t i=0;i<profile.banks.size();++i) surfaceBanks.emplace(profile.banks[i].fbp,i);
        for(uint32_t i=0;i<profile.depths.size();++i) depthLayers.emplace(std::make_pair(profile.depths[i].zbp,uint32_t(profile.depths[i].psm)),i);
        cache.reserve(256);
    }
    void palette() {auto [it,_]=palettes.emplace(memory.SnapshotClut(),uint32_t(palettes.size()));paletteId=it->second;}
    void dirty(uint32_t psm,uint32_t base,uint32_t bw,uint32_t x,uint32_t y,uint32_t w,uint32_t h) {
        for(uint32_t page:pagesFor(psm,base,bw,x,y,w,h)) ++versions[page];
    }
    void prepareAtlas() {
        if(recycleAtlas) {atlas.clear();cache.clear();unique.clear();builder.resetAtlasTracking();++atlasEpoch;recycleAtlas=false;}
    }
    uint32_t texture(const GSDrawState& s) {
        prepareAtlas();
        const auto& t=s.context.tex0;const bool shadow=t.tbp0==6720;
        if(shadow&&(t.psm!=GS_PSM_CT32||s.textureWidth!=128||s.textureHeight!=128||t.tbw!=profile.shadowStride)) throw std::runtime_error("GS adapter shadow texture alias");
        const uint32_t fields[]={uint32_t(t.tbp0),uint32_t(t.tbw),uint32_t(t.psm),uint32_t(t.cpsm),uint32_t(t.csm),uint32_t(t.csa),s.textureWidth,s.textureHeight};
        std::string key(reinterpret_cast<const char*>(fields),sizeof(fields));
        if(shadow) key.append(reinterpret_cast<const char*>(&generation),sizeof(generation));
        else {auto found=dependencies.find(key);if(found==dependencies.end()) found=dependencies.emplace(key,pagesFor(t.psm,t.tbp0,t.tbw,0,0,s.textureWidth,s.textureHeight)).first;
            for(uint32_t page:found->second) key.append(reinterpret_cast<const char*>(&versions[page]),sizeof(uint64_t));}
        key.append(reinterpret_cast<const char*>(&s.texa),sizeof(s.texa));
        const uint32_t psm=t.psm;if(psm==GS_PSM_T8||psm==GS_PSM_T8H||psm==GS_PSM_T4||psm==GS_PSM_T4HL||psm==GS_PSM_T4HH) key.append(reinterpret_cast<const char*>(&paletteId),sizeof(paletteId));
        auto found=cache.find(key);if(found!=cache.end()) return found->second.offset;
        std::vector<uint32_t> rgba;if(shadow) rgba.resize(size_t(s.textureWidth)*s.textureHeight,0);else memory.DecodeTextureSnapshot(s,rgba);
        uint64_t hash=14695981039346656037ull;for(auto pixel:rgba) {hash^=pixel;hash*=1099511628211ull;}
        Texture tex{uint32_t(atlas.size()),uint32_t(rgba.size())};bool exists=false;
        if(!shadow) {const auto range=unique.equal_range(hash);for(auto it=range.first;it!=range.second;++it) if(it->second.count==rgba.size()&&std::equal(rgba.begin(),rgba.end(),atlas.begin()+it->second.offset)) {tex=it->second;exists=true;break;}}
        if(!exists) {if((uint64_t(atlas.size())+rgba.size())*4>64ull<<20) throw std::length_error("GS adapter atlas budget exhausted");
            atlas.insert(atlas.end(),rgba.begin(),rgba.end());if(shadow) builder.snapshotShadow(tex.offset);else unique.emplace(hash,tex);}
        return cache.emplace(std::move(key),tex).first->second.offset;
    }
    GsTestPrimitive convert(const GSPrimitiveBatch& b,bool shadow) {
        const auto& s=b.state;const auto& c=s.context;const uint32_t width=shadow?128:profile.width,height=shadow?128:profile.height;
        if(!b.vertexCount||b.vertexCount>3) throw std::runtime_error("GS adapter unsupported vertex count="+std::to_string(b.vertexCount));
        if(c.frame.psm!=GS_PSM_CT32&&c.frame.psm!=GS_PSM_CT24) throw std::runtime_error("GS adapter unsupported target format");
        if(shadow) {if(c.frame.fbw!=profile.shadowStride||s.prim.tme||!c.zbuf.zmask||((c.test>>17)&3)!=1) throw std::runtime_error("GS adapter unsupported shadow state: kind="+std::to_string(s.prim.type)+" count="+std::to_string(b.vertexCount)+" textured="+std::to_string(s.prim.tme)+" zmask="+std::to_string(c.zbuf.zmask)+" test="+std::to_string(c.test)+" stride="+std::to_string(c.frame.fbw));}
        else if(!surfaceBanks.count(c.frame.fbp)) throw std::runtime_error("unknown framebuffer="+std::to_string(c.frame.fbp));
        if(s.prim.tme) {
            const auto check=[](uint32_t mode,uint32_t lo,uint32_t hi,uint32_t size){if((mode==2&&(lo>hi||hi>=size))||(mode==3&&((lo|hi)>=size))) throw std::runtime_error("GS adapter texture region outside snapshot");};
            check(c.clamp&3,(c.clamp>>4)&1023,(c.clamp>>14)&1023,s.textureWidth);check((c.clamp>>2)&3,(c.clamp>>24)&1023,(c.clamp>>34)&1023,s.textureHeight);
        }
                GsTestPrimitive prim;auto& state=prim.state;
                state.colclamp=s.colclamp&1;state.reserved[2]=s.scanmsk&3;
                state.textureWidth=s.textureWidth;state.textureHeight=s.textureHeight;
                state.flags=uint32_t(s.prim.tme)|(uint32_t(s.linearFilter)<<1)|(uint32_t(s.prim.fst)<<2)|(uint32_t(s.prim.iip)<<3)|(uint32_t(s.prim.abe)<<4)|(uint32_t(s.pabe)<<5)|(uint32_t(s.prim.fge)<<6)|(uint32_t(c.tex0.tfx)<<8)|(uint32_t(c.tex0.tcc)<<10);
                state.test=uint32_t(c.test);state.alpha=uint32_t(c.alpha);state.fixedAlpha=uint32_t(c.alpha>>32)&255;state.fba=uint32_t(c.fba&1);
                state.clampLow=uint32_t(c.clamp);state.clampHigh=uint32_t(c.clamp>>32);state.fbmsk=c.frame.fbmsk;state.zmask=c.zbuf.zmask;
                if(!shadow&&!(c.zbuf.zmask&&((c.test>>17)&3)==1)&&!depthLayers.count({c.zbuf.zbp,uint32_t(c.zbuf.psm)})) throw std::runtime_error("unknown depth base="+std::to_string(c.zbuf.zbp)+" psm="+std::to_string(c.zbuf.psm)+" test="+std::to_string(c.test)+" zmask="+std::to_string(c.zbuf.zmask));
                state.reserved[0]=(shadow||(c.zbuf.zmask&&((c.test>>17)&3)==1))?0:depthLayers.at({c.zbuf.zbp,uint32_t(c.zbuf.psm)});
                state.reserved[1]=shadow?0:surfaceBanks.at(c.frame.fbp);
                state.fog=uint32_t(s.fogR)|(uint32_t(s.fogG)<<8)|(uint32_t(s.fogB)<<16);state.zpsm=c.zbuf.psm;state.fpsm=c.frame.psm;
                for(uint32_t i=0;i<b.vertexCount;++i) {
                    const auto& v=b.vertices[i];auto& o=prim.vertices[i];
                    o.position[0]=v.x-float(c.xyoffset.ofx>>4);o.position[1]=v.y-float(c.xyoffset.ofy>>4);o.position[2]=float(v.z);o.position[3]=v.fog;
                    o.stq[0]=s.prim.fst?float(v.u):v.s;o.stq[1]=s.prim.fst?float(v.v):v.t;o.stq[2]=v.q;
                    o.rgba[0]=v.r;o.rgba[1]=v.g;o.rgba[2]=v.b;o.rgba[3]=v.a;
                }
                if(b.vertexCount==3&&s.prim.type>=GS_PRIM_TRIANGLE&&s.prim.type<=GS_PRIM_TRIFAN) {
                    const auto& a=prim.vertices[0].position;const auto& v=prim.vertices[1].position;const auto& q=prim.vertices[2].position;
                    const float denominator=(v[1]-q[1])*(a[0]-q[0])+(q[0]-v[0])*(a[1]-q[1]);
                    prim.inverseArea=std::fabs(denominator)<0.001f?0.0f:1.0f/std::fabs(denominator);prim.winding=denominator<0?-1.0f:1.0f;
                    prim.kind=0;prim.minX=int(std::floor(std::min({prim.vertices[0].position[0],prim.vertices[1].position[0],prim.vertices[2].position[0]})));
                    prim.maxX=int(std::ceil(std::max({prim.vertices[0].position[0],prim.vertices[1].position[0],prim.vertices[2].position[0]})));
                    prim.minY=int(std::floor(std::min({prim.vertices[0].position[1],prim.vertices[1].position[1],prim.vertices[2].position[1]})));
                    prim.maxY=int(std::ceil(std::max({prim.vertices[0].position[1],prim.vertices[1].position[1],prim.vertices[2].position[1]})));
                } else if(s.prim.type==GS_PRIM_SPRITE&&b.vertexCount==2) {
                    prim.kind=1;prim.flatDepth=static_cast<uint32_t>(b.vertices[1].z);
                    for(int i=0;i<2;++i) {prim.vertices[i].position[0]=float(int(b.vertices[i].x)-int(c.xyoffset.ofx>>4));prim.vertices[i].position[1]=float(int(b.vertices[i].y)-int(c.xyoffset.ofy>>4));}
                    prim.minX=int(std::min(prim.vertices[0].position[0],prim.vertices[1].position[0]));prim.maxX=prim.minX+std::max(1,int(std::abs(prim.vertices[1].position[0]-prim.vertices[0].position[0])))-1;
                    prim.minY=int(std::min(prim.vertices[0].position[1],prim.vertices[1].position[1]));prim.maxY=prim.minY+std::max(1,int(std::abs(prim.vertices[1].position[1]-prim.vertices[0].position[1])))-1;
                } else if(s.prim.type==GS_PRIM_POINT&&b.vertexCount==1) {
                    prim.kind=2;prim.flatDepth=static_cast<uint32_t>(b.vertices[0].z);prim.minX=prim.maxX=int(b.vertices[0].x)-int(c.xyoffset.ofx>>4);prim.minY=prim.maxY=int(b.vertices[0].y)-int(c.xyoffset.ofy>>4);
                } else throw std::runtime_error("unimplemented primitive kind="+std::to_string(s.prim.type)+" vertices="+std::to_string(b.vertexCount)+" textured="+std::to_string(s.prim.tme));
                prim.minX=std::max({prim.minX,int(c.scissor.x0),0});prim.maxX=std::min({prim.maxX,int(c.scissor.x1),int(width)-1});
                prim.minY=std::max({prim.minY,int(c.scissor.y0),0});prim.maxY=std::min({prim.maxY,int(c.scissor.y1),int(height)-1});
        if(prim.minX>prim.maxX||prim.minY>prim.maxY) return prim; // Fully clipped draws have no memory side effects.
        if(!shadow) {const auto& frame=profile.banks.at(surfaceBanks.at(c.frame.fbp));
            if(frame.fbw!=c.frame.fbw&&(prim.maxX>=64||prim.maxY>=32)) throw std::runtime_error("GS target stride changed: fbp="+std::to_string(c.frame.fbp)+" stride="+std::to_string(c.frame.fbw)+" expected="+std::to_string(frame.fbw)+" psm="+std::to_string(c.frame.psm)+" kind="+std::to_string(prim.kind)+" bounds="+std::to_string(prim.minX)+","+std::to_string(prim.minY)+".."+std::to_string(prim.maxX)+","+std::to_string(prim.maxY)+" scissor="+std::to_string(c.scissor.x0)+","+std::to_string(c.scissor.y0)+".."+std::to_string(c.scissor.x1)+","+std::to_string(c.scissor.y1)+" v0="+std::to_string(prim.vertices[0].position[0])+","+std::to_string(prim.vertices[0].position[1])+" v1="+std::to_string(prim.vertices[1].position[0])+","+std::to_string(prim.vertices[1].position[1])+" flags="+std::to_string(state.flags)+" zmask="+std::to_string(state.zmask)+" zbp="+std::to_string(c.zbuf.zbp)+" mask="+std::to_string(c.frame.fbmsk)+" test="+std::to_string(c.test)+" psm="+std::to_string(c.frame.psm)+" textured="+std::to_string(b.state.prim.tme)+" zbp="+std::to_string(c.zbuf.zbp)+" zmask="+std::to_string(c.zbuf.zmask)+" scissor="+std::to_string(c.scissor.x0)+","+std::to_string(c.scissor.y0)+".."+std::to_string(c.scissor.x1)+","+std::to_string(c.scissor.y1)+" xy0="+std::to_string(b.vertices[0].x-float(c.xyoffset.ofx>>4))+","+std::to_string(b.vertices[0].y-float(c.xyoffset.ofy>>4))+" xy1="+std::to_string(b.vertices[1].x-float(c.xyoffset.ofx>>4))+","+std::to_string(b.vertices[1].y-float(c.xyoffset.ofy>>4)));}
        return prim;
    }
    void patchRow(uint32_t psm,uint32_t base,uint32_t bw,uint32_t x,uint32_t y,uint32_t count) {
        const bool shadow=base==6720;auto bank=surfaceBanks.find(base/32);
        if(!shadow&&(base%32||bank==surfaceBanks.end())) return;
        const uint32_t width=shadow?128:profile.width,height=shadow?128:profile.height;if(x>=width||y>=height) return;
        count=std::min(count,width-x);const uint32_t expectedBw=shadow?profile.shadowStride:profile.banks[bank->second].fbw;
        if(psm!=GS_PSM_CT32&&psm!=GS_PSM_CT24) throw std::runtime_error("GS adapter target upload format alias");
        if(bw!=expectedBw&&(x+count>64||y>=32)) throw std::runtime_error("GS adapter target upload stride alias");
        prepareAtlas();if((uint64_t(atlas.size())+count)*4>(64ull<<20)) throw std::length_error("GS adapter upload atlas exhausted");
        GsTestPrimitive p{};p.kind=6;p.minX=x;p.maxX=x+count-1;p.minY=p.maxY=y;
        p.state.textureOffset=uint32_t(atlas.size());p.state.textureWidth=count;p.state.textureHeight=1;
        for(uint32_t i=0;i<count;++i) atlas.push_back(memory.ReadVram(psm,base,expectedBw,x+i,y));
        if(shadow) builder.appendShadow(p);else {p.state.reserved[1]=bank->second;builder.appendMain(p);}
    }
    void patch(uint32_t psm,uint32_t base,uint32_t bw,uint32_t x,uint32_t y) {
        const bool shadow=base==6720;auto bank=surfaceBanks.find(base/32);
        if(!shadow&&(base%32||bank==surfaceBanks.end())) return;
        const uint32_t width=shadow?128:profile.width,height=shadow?128:profile.height;if(x>=width||y>=height) return;
        const uint32_t expectedBw=shadow?profile.shadowStride:profile.banks[bank->second].fbw;
        if(psm!=GS_PSM_CT32&&psm!=GS_PSM_CT24) throw std::runtime_error("GS adapter target upload format alias");
        if(bw!=expectedBw&&(x>=64||y>=32)) throw std::runtime_error("GS adapter target upload stride alias");
        GsTestPrimitive p{};p.kind=3;p.minX=p.maxX=x;p.minY=p.maxY=y;
        const uint32_t color=memory.ReadVram(psm,base,expectedBw,x,y);for(uint32_t c=0;c<4;++c) p.vertices[0].rgba[c]=float((color>>(c*8))&255);
        if(shadow) builder.appendShadow(p);else {p.state.reserved[1]=bank->second;builder.appendMain(p);}
    }
};
PacketBackend::PacketBackend(PacketProfile p):impl_(std::make_unique<Impl>(std::move(p))) {}
PacketBackend::~PacketBackend()=default;
void PacketBackend::Initialize(uint8_t* data,uint32_t bytes) {auto& x=*impl_;x.vram.assign(data,data+bytes);x.memory.Initialize(x.vram.data(),bytes);x.palette();}
void PacketBackend::Reset() {auto& x=*impl_;x.memory.Reset();for(auto& v:x.versions) ++v;++x.generation;x.palette();}
void PacketBackend::Submit(const GSPrimitiveBatch& b) {
    auto& x=*impl_;if(((b.state.context.test>>17)&3)==0) return; // NEVER depth test: no framebuffer/depth side effects.
    // Untextured GS lines: match the reference's integer coverage and interpolation, then
    // send covered samples through the existing GPU point/depth/blend path (no CPU raster writes).
    if((b.state.prim.type==GS_PRIM_LINE||b.state.prim.type==GS_PRIM_LINESTRIP)&&b.vertexCount==2&&!b.state.prim.tme) {
        const auto& a=b.vertices[0];const auto& z=b.vertices[1];int px=int(a.x),py=int(a.y),ex=int(z.x),ey=int(z.y);
        const int dx=std::abs(ex-px),dy=-std::abs(ey-py),sx=px<ex?1:-1,sy=py<ey?1:-1,total=std::max({dx,-dy,1});int error=dx+dy,step=0;
        for(;;) {
            const float t=float(step)/float(total);GSPrimitiveBatch point=b;point.state.prim.type=GS_PRIM_POINT;point.vertexCount=1;auto& v=point.vertices[0];v.x=float(px);v.y=float(py);
            auto channel=[&](float first,float last){return uint8_t(std::clamp(int(first+(last-first)*t),0,255));};
            v.r=b.state.prim.iip?channel(a.r,z.r):z.r;v.g=b.state.prim.iip?channel(a.g,z.g):z.g;v.b=b.state.prim.iip?channel(a.b,z.b):z.b;v.a=b.state.prim.iip?channel(a.a,z.a):z.a;
            v.z=a.z+(z.z-a.z)*t;v.fog=channel(a.fog,z.fog);Submit(point);
            if(px==ex&&py==ey) break;const int twice=2*error;if(twice>=dy){error+=dy;px+=sx;}if(twice<=dx){error+=dx;py+=sy;}++step;
        }return;
    }
    // [tc3-recomp] Boot clears all 4MiB through a 1024x1024 CT32 view, not a display bank.
    // That view covers every GS page exactly once; mirror the zero fill and clear all retained aliases.
    const auto& c=b.state.context;
    if(b.state.prim.type==GS_PRIM_SPRITE&&b.vertexCount==2&&c.frame.fbp==0&&c.frame.fbw==16&&
       c.frame.psm==GS_PSM_CT32&&!c.frame.fbmsk&&c.zbuf.zmask&&c.test==196608&&
       !b.state.prim.tme&&!b.state.prim.abe&&!b.state.prim.fge&&!c.fba&&!b.state.scanmsk&&
       c.scissor.x0==0&&c.scissor.y0==0&&c.scissor.x1==1023&&c.scissor.y1==1023&&
       b.vertices[0].x-float(c.xyoffset.ofx>>4)==0&&b.vertices[0].y-float(c.xyoffset.ofy>>4)==0&&
       b.vertices[1].x-float(c.xyoffset.ofx>>4)==1024&&b.vertices[1].y-float(c.xyoffset.ofy>>4)==1024&&
       b.vertices[1].r==0&&b.vertices[1].g==0&&b.vertices[1].b==0&&b.vertices[1].a==0) {
        std::fill(x.vram.begin(),x.vram.end(),0);x.memory.TextureFlush();for(auto& v:x.versions) ++v;++x.generation;
        GsTestPrimitive clear{};clear.kind=5;clear.maxX=int(x.profile.width)-1;clear.maxY=int(x.profile.height)-1;
        for(uint32_t bank=0;bank<x.profile.banks.size();++bank) {clear.state.reserved[1]=bank;x.builder.appendMain(clear);}
        clear.maxX=127;clear.maxY=127;x.builder.appendShadow(clear);
        std::fprintf(stderr,"[tc3:vk-layout] whole-VRAM zero clear mapped to retained colour/depth/shadow surfaces\n");return;
    }
    // The later demo clears a 256-wide CT32 view one page into the retained441 surface.
    // CT32 page interiors have identical swizzling; relocate each64x32 page, not a new bank.
    if(c.frame.fbp==442&&c.frame.fbw==4&&c.frame.psm==GS_PSM_CT32&&
       b.state.prim.type==GS_PRIM_SPRITE&&b.vertexCount==2&&
       (c.test&0x300full)==0x1001&&((c.test>>17)&3)==1&&x.surfaceBanks.count(441)) {
        const auto& retained=x.profile.banks[x.surfaceBanks.at(441)];
        const int ox=int(c.xyoffset.ofx>>4),oy=int(c.xyoffset.ofy>>4);
        const int left=std::max({int(c.scissor.x0),0,int(std::min(b.vertices[0].x,b.vertices[1].x))-ox});
        const int right=std::min(int(c.scissor.x1),int(std::max(b.vertices[0].x,b.vertices[1].x))-ox-1);
        const int top=std::max({int(c.scissor.y0),0,int(std::min(b.vertices[0].y,b.vertices[1].y))-oy});
        const int bottom=std::min(int(c.scissor.y1),int(std::max(b.vertices[0].y,b.vertices[1].y))-oy-1);
        if(left>right||top>bottom) return;
        if(right>=256||!retained.fbw) throw std::runtime_error("GS442 alias outside stride");
        const int lastPage=1+(bottom/32)*4+right/64;
        if((lastPage/int(retained.fbw))*32+31>=int(x.profile.height)) throw std::runtime_error("GS442 alias outside retained surface");
        for(int py=top/32;py<=bottom/32;++py) for(int px=left/64;px<=right/64;++px) {
            const int page=1+py*4+px,dx=(page%int(retained.fbw))*64-px*64,dy=(page/int(retained.fbw))*32-py*32;
            auto alias=b;auto& target=alias.state.context;target.frame.fbp=441;target.frame.fbw=retained.fbw;
            target.zbuf.zmask=1;target.xyoffset.ofx=target.xyoffset.ofy=0;
            target.scissor.x0=std::max(left,px*64)+dx;target.scissor.x1=std::min(right,px*64+63)+dx;
            target.scissor.y0=std::max(top,py*32)+dy;target.scissor.y1=std::min(bottom,py*32+31)+dy;
            for(uint32_t i=0;i<2;++i) {alias.vertices[i].x=float(int(b.vertices[i].x)-ox+dx);alias.vertices[i].y=float(int(b.vertices[i].y)-oy+dy);}
            Submit(alias);
        }
        return;
    }
    const bool shadow=b.state.context.frame.fbp==210;
    if(!shadow&&!x.surfaceBanks.count(b.state.context.frame.fbp)) throw std::runtime_error("GS adapter framebuffer outside profile: fbp="+std::to_string(c.frame.fbp)+" stride="+std::to_string(c.frame.fbw)+" test="+std::to_string(c.test)+" psm="+std::to_string(c.frame.psm)+" textured="+std::to_string(b.state.prim.tme)+" zbp="+std::to_string(c.zbuf.zbp)+" zmask="+std::to_string(c.zbuf.zmask)+" scissor="+std::to_string(c.scissor.x0)+","+std::to_string(c.scissor.y0)+".."+std::to_string(c.scissor.x1)+","+std::to_string(c.scissor.y1)+" xy0="+std::to_string(b.vertices[0].x-float(c.xyoffset.ofx>>4))+","+std::to_string(b.vertices[0].y-float(c.xyoffset.ofy>>4))+" xy1="+std::to_string(b.vertices[1].x-float(c.xyoffset.ofx>>4))+","+std::to_string(b.vertices[1].y-float(c.xyoffset.ofy>>4)));
    auto p=x.convert(b,shadow);if(p.minX>p.maxX||p.minY>p.maxY) return;
    if(!shadow&&b.state.prim.tme) p.state.textureOffset=x.texture(b.state);
    if(p.minX<=p.maxX&&p.minY<=p.maxY) {if(shadow) x.builder.appendShadow(p);else x.builder.appendMain(p);}
    if(shadow) ++x.generation;
}
void PacketBackend::LoadClut(const GSTex0Reg& t,const GSTexClutReg& c) {impl_->memory.LoadClut(t,c);impl_->palette();}
void PacketBackend::BeginTransfer(const GSTransferCommand& t) {auto& x=*impl_;x.transfer=t;
    if(t.direction==2&&(t.bitbltbuf.sbp==6720||(t.bitbltbuf.sbp%32==0&&x.surfaceBanks.count(t.bitbltbuf.sbp/32)))) throw std::runtime_error("GS adapter GPU local-copy source unsupported");
    x.memory.BeginTransfer(t);if(t.direction==0||t.direction==2) x.dirty(t.bitbltbuf.dpsm,t.bitbltbuf.dbp,t.bitbltbuf.dbw,t.trxpos.dsax,t.trxpos.dsay,t.trxreg.rrw,t.trxreg.rrh);
    if(t.direction==2) for(uint32_t y=0;y<t.trxreg.rrh;++y) for(uint32_t xx=0;xx<t.trxreg.rrw;++xx) x.patch(t.bitbltbuf.dpsm,t.bitbltbuf.dbp,t.bitbltbuf.dbw,t.trxpos.dsax+xx,t.trxpos.dsay+y);
}
void PacketBackend::UploadImage(const uint8_t* data,uint32_t bytes) {auto& x=*impl_;const uint32_t begin=x.memory.GetTransferSnapshot().copiedPixels;x.memory.UploadImage(data,bytes);++x.generation;
    const uint32_t end=x.memory.GetTransferSnapshot().copiedPixels;const auto& t=x.transfer;if(t.direction==0&&t.trxreg.rrw) for(uint32_t n=begin;n<end;) {const uint32_t count=std::min(end-n,uint32_t(t.trxreg.rrw)-n%t.trxreg.rrw);x.patchRow(t.bitbltbuf.dpsm,t.bitbltbuf.dbp,t.bitbltbuf.dbw,t.trxpos.dsax+n%t.trxreg.rrw,t.trxpos.dsay+n/t.trxreg.rrw,count);n+=count;}
}
void PacketBackend::Flush() {impl_->memory.Flush();}void PacketBackend::TextureFlush() {impl_->memory.TextureFlush();}void PacketBackend::Sync(GSSyncReason r) {impl_->memory.Sync(r);}
PresentationFrame PacketBackend::Present(const GSPresentationRequest&) {return {};}
bool PacketBackend::ClearFramebuffer(const GSContext& c,uint32_t color) {auto& x=*impl_;const bool shadow=c.frame.fbp==210;const uint32_t width=shadow?128:x.profile.width,height=shadow?128:x.profile.height;
    if(!shadow&&!x.surfaceBanks.count(c.frame.fbp)) throw std::runtime_error("GS adapter clear target outside profile");
    if(c.frame.psm!=GS_PSM_CT32&&c.frame.psm!=GS_PSM_CT24) throw std::runtime_error("GS adapter clear format unsupported");
    GsTestPrimitive p{};p.kind=4;p.minX=c.scissor.x0;p.minY=c.scissor.y0;p.maxX=std::min<uint32_t>(std::max(c.scissor.x0,c.scissor.x1),width-1);p.maxY=std::min<uint32_t>(std::max(c.scissor.y0,c.scissor.y1),height-1);
    p.state.fpsm=c.frame.psm;p.state.fbmsk=c.frame.fbmsk;p.state.fba=c.fba&1;for(uint32_t ch=0;ch<4;++ch) p.vertices[0].rgba[ch]=float((color>>(ch*8))&255);
    if(p.minX<=p.maxX&&p.minY<=p.maxY) {if(shadow) {x.builder.appendShadow(p);++x.generation;}else {p.state.reserved[1]=x.surfaceBanks.at(c.frame.fbp);x.builder.appendMain(p);}}
    return true;
}
uint32_t PacketBackend::ConsumeLocalToHostBytes(uint8_t* d,uint32_t n) {return impl_->memory.ConsumeLocalToHostBytes(d,n);}
uint32_t PacketBackend::ReadVram(uint32_t p,uint32_t b,uint32_t w,uint32_t x,uint32_t y) const {return impl_->memory.ReadVram(p,b,w,x,y);}
void PacketBackend::WriteVram(uint32_t p,uint32_t b,uint32_t w,uint32_t x,uint32_t y,uint32_t v) {auto& s=*impl_;s.memory.WriteVram(p,b,w,x,y,v);s.dirty(p,b,w,x,y,1,1);s.patch(p,b,w,x,y);++s.generation;}
void PacketBackend::SnapshotVram(std::vector<uint8_t>& out) const {impl_->memory.SnapshotVram(out);}GSTransferSnapshot PacketBackend::GetTransferSnapshot() const {return impl_->memory.GetTransferSnapshot();}
GsRuntimeConfig PacketBackend::RuntimeConfig(const std::string& shaders) const {const auto& x=*impl_;GsRuntimeConfig c;c.width=x.profile.width;c.height=x.profile.height;c.framebufferBanks=x.profile.banks.size();c.shaderDirectory=shaders;
    const size_t pixels=size_t(c.width)*c.height;c.initialPixels.resize(pixels*c.framebufferBanks+128*128);
    for(uint32_t bank=0;bank<c.framebufferBanks;++bank) {const auto& frame=x.profile.banks[bank];for(uint32_t y=0;y<c.height;++y) for(uint32_t xx=0;xx<c.width;++xx) {auto& pixel=c.initialPixels[bank*pixels+y*c.width+xx];pixel[0]=x.memory.ReadVram(frame.psm,frame.fbp*32,frame.fbw,xx,y);
        for(uint32_t layer=0;layer<x.profile.depths.size();++layer) {const auto& z=x.profile.depths[layer];pixel[layer+1]=x.memory.ReadVram(z.psm,z.zbp*32,frame.fbw,xx,y);}}}
    for(uint32_t y=0;y<128;++y) for(uint32_t xx=0;xx<128;++xx) c.initialPixels[pixels*c.framebufferBanks+y*128+xx][0]=x.memory.ReadVram(GS_PSM_CT32,6720,x.profile.shadowStride,xx,y);
    return c;
}
void PacketBackend::Reconfigure(PacketProfile profile) {
    std::vector<uint8_t> memory;impl_->memory.SnapshotVram(memory);auto next=std::make_unique<Impl>(std::move(profile));
    next->vram=std::move(memory);next->memory.Initialize(next->vram.data(),uint32_t(next->vram.size()));next->memory.CopyMemoryDecodeState(impl_->memory);next->transfer=impl_->transfer;next->palette();impl_=std::move(next);
}
bool PacketBackend::NeedsDrain() const {return impl_->builder.nearCapacity();}
void PacketBackend::Finish(GsFramePacket& packet) {impl_->builder.finish(packet);packet.atlasEpoch=impl_->atlasEpoch;if(impl_->atlas.size()*4>(48ull<<20)) impl_->recycleAtlas=true;}const std::vector<uint32_t>& PacketBackend::Atlas() const {return impl_->atlas;}
}
