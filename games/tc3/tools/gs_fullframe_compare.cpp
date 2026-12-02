// Compare every primitive/state affecting the first displayed target in a GS capture.
// Optional connected source uses upload-only memory plus GPU shadow snapshots; no live integration.
#include "runtime/gs/gs_cpu_backend.h"
#include "../src/rhi/gs_state_test.h"
#include "../src/rhi/gs_runtime_session.h"
#include <thread>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <unordered_map>
#include <stdexcept>

template<class T> T pod(const std::vector<uint8_t>& p,size_t offset=0) {
    if(offset+sizeof(T)>p.size()) throw std::runtime_error("short record");T v;std::memcpy(&v,p.data()+offset,sizeof(v));return v;
}
void ppm(const std::string& path,const std::vector<uint32_t>& pixels,uint32_t w,uint32_t h) {
    std::ofstream out(path,std::ios::binary);out<<"P6\n"<<w<<' '<<h<<"\n255\n";
    for(auto pixel:pixels) out.write(reinterpret_cast<const char*>(&pixel),3);
    if(!out) throw std::runtime_error("write output");
}
#include "gs_runtime_replay.inl"
struct Record { uint8_t type;std::vector<uint8_t> bytes; };
int main(int argc,char** argv) try {
    if(argc<4) {std::cerr<<"gs_fullframe_compare capture.bin output-prefix shader-directory [repetitions=16] [frame=0] [target width height]\n";return 1;}
    using namespace tc3::rhi;
    const bool runtimeSession=std::getenv("TC3_VK_RUNTIME_SESSION")!=nullptr;
    const bool persistent=runtimeSession||std::getenv("TC3_VK_PERSISTENT")!=nullptr||std::getenv("TC3_VK_STREAMING")!=nullptr;
    const bool connected=persistent||std::getenv("TC3_VK_CONNECTED")!=nullptr;
    const bool verifyCache=std::getenv("TC3_VK_VERIFY_CACHE")!=nullptr;uint32_t cacheHitChecks=0;
    const bool skipOracle=std::getenv("TC3_VK_SKIP_ORACLE")!=nullptr;
    if(skipOracle&&!connected) throw std::runtime_error("skip-oracle requires connected mode");
    if(connected&&argc>6) throw std::runtime_error("connected mode expects the main target");
    const uint32_t repetitions=argc>4?uint32_t(std::stoul(argv[4])):16;
    const uint32_t selectedFrame=argc>5?uint32_t(std::stoul(argv[5])):0;uint32_t readFrame=0;
    std::ifstream in(argv[1],std::ios::binary);char magic[8];uint32_t head[6];in.read(magic,8);in.read(reinterpret_cast<char*>(head),24);
    if(!in||std::memcmp(magic,"TC3GSCAP",8)||head[0]!=1||head[1]!=sizeof(GSPrimitiveBatch)||head[5]!=0x400000) throw std::runtime_error("incompatible capture");
    std::vector<uint8_t> vram(head[5]);in.read(reinterpret_cast<char*>(vram.data()),vram.size());
    std::vector<Record> records,history;uint64_t present[8]{};
    for(;;) {
        uint8_t type;uint32_t n;in.read(reinterpret_cast<char*>(&type),1);in.read(reinterpret_cast<char*>(&n),4);
        if(!in||n>64000000) throw std::runtime_error("missing frame");
        Record r{type,std::vector<uint8_t>(n)};in.read(reinterpret_cast<char*>(r.bytes.data()),n);if(!in) throw std::runtime_error("short payload");
        if(type==7) {
            if(readFrame<selectedFrame) {if(persistent) records.push_back({12,{}});for(auto& old:records) history.push_back(std::move(old));records.clear();++readFrame;continue;}
            if(n!=sizeof(present)) throw std::runtime_error("bad present");std::memcpy(present,r.bytes.data(),n);break;
        }
        records.push_back(std::move(r));
    }
    const auto dispfb=present[(present[0]&1)?2:4],display=present[(present[0]&1)?3:5];
    const uint32_t displayTarget=uint32_t(dispfb&511);
    uint32_t target=displayTarget,fbw=uint32_t((dispfb>>9)&63),fpsm=uint32_t((dispfb>>15)&31);
    // Captures can present the previous buffer while drawing the next one. Test the actual rendered target.
    std::map<uint32_t,uint32_t> targetCounts;
    for(const auto& rec:records) if(rec.type==1) ++targetCounts[pod<GSPrimitiveBatch>(rec.bytes).state.context.frame.fbp];
    if(!targetCounts.empty()) {
        target=std::max_element(targetCounts.begin(),targetCounts.end(),[](const auto& a,const auto& b){return a.second<b.second;})->first;
        for(const auto& rec:records) if(rec.type==1) {const auto b=pod<GSPrimitiveBatch>(rec.bytes);if(b.state.context.frame.fbp==target) {fbw=b.state.context.frame.fbw;fpsm=b.state.context.frame.psm;break;}}
    }
    if(argc>6) {
        if(argc!=9) throw std::runtime_error("target override requires width and height");
        target=uint32_t(std::stoul(argv[6]));bool found=false;
        for(const auto& rec:records) if(rec.type==1) {const auto b=pod<GSPrimitiveBatch>(rec.bytes);if(b.state.context.frame.fbp==target) {fbw=b.state.context.frame.fbw;fpsm=b.state.context.frame.psm;found=true;break;}}
        if(!found) throw std::runtime_error("requested target not rendered");
    }
    if(argc>6) {
        std::map<std::string,uint32_t> writes;
        for(const auto& rec:records) if(rec.type==1) {const auto b=pod<GSPrimitiveBatch>(rec.bytes);const auto& c=b.state.context;
            if(c.frame.fbp==target||(!c.zbuf.zmask&&c.zbuf.zbp==target)) {
                const std::string key="fbp="+std::to_string(c.frame.fbp)+" fpsm="+std::to_string(c.frame.psm)+" zbp="+std::to_string(c.zbuf.zbp)+" zpsm="+std::to_string(c.zbuf.psm)+" zmask="+std::to_string(c.zbuf.zmask)+" a="+std::to_string(b.vertices[b.vertexCount-1].a);
                ++writes[key];
            }
        }
        for(const auto& [key,n]:writes) std::cout<<"targetWriter "<<key<<" count="<<n<<'\n';
    }
    const uint32_t width=argc>6?uint32_t(std::stoul(argv[7])):uint32_t(((display>>32)&4095)+1)/uint32_t(((display>>23)&15)+1),height=argc>6?uint32_t(std::stoul(argv[8])):uint32_t(((display>>44)&2047)+1);
    if(!width||!height||width>2048||height>2048||((dispfb>>32)&0x3fffff)) throw std::runtime_error("unsupported display origin/size");
    // Connected replay retains earlier draws to the same target on GPU as well as host writes.
    // Choose the target from the selected frame first, then replay its complete captured history.
    const size_t priorRecords=history.size();
    if(connected) {history.insert(history.end(),std::make_move_iterator(records.begin()),std::make_move_iterator(records.end()));records=std::move(history);history.clear();}
    std::map<uint32_t,uint32_t> surfaceBanks{{target,0}};
    if(persistent) for(const auto& rec:records) if(rec.type==1) {const auto b=pod<GSPrimitiveBatch>(rec.bytes);const auto& c=b.state.context;
        if(c.frame.fbp!=210&&!surfaceBanks.count(c.frame.fbp)) surfaceBanks.emplace(c.frame.fbp,uint32_t(surfaceBanks.size()));
    }
    std::unique_ptr<GsFrameBuilder> frameBuilder;
    std::vector<GsFramePacket> directFrames;std::vector<double> directBuildMs;uint32_t directSnapshots=0;
    if(runtimeSession) frameBuilder=std::make_unique<GsFrameBuilder>(width,height,uint32_t(surfaceBanks.size()));
    // Independent upload/CLUT-only source: deliberately never rasterizes a primitive.
    auto uploadVram=vram;GSCpuBackend uploadOnly;uploadOnly.Initialize(uploadVram.data(),uint32_t(uploadVram.size()));
    auto replayMemory=[&](const Record& rec) {
        const auto& p=rec.bytes;switch(rec.type) {
        case 1:case 8:case 12:break; // GPU render dependencies are measured below, never silently substituted.
        case 2:uploadOnly.LoadClut(pod<GSTex0Reg>(p),pod<GSTexClutReg>(p,sizeof(GSTex0Reg)));break;
        case 3:uploadOnly.BeginTransfer(pod<GSTransferCommand>(p));break;
        case 4:uploadOnly.UploadImage(p.data(),uint32_t(p.size()));break;
        case 5:uploadOnly.Flush();break;case 6:uploadOnly.TextureFlush();break;
        case 9:{uint32_t v[6];if(p.size()!=sizeof(v)) throw std::runtime_error("bad VRAM record");std::memcpy(v,p.data(),sizeof(v));uploadOnly.WriteVram(v[0],v[1],v[2],v[3],v[4],v[5]);break;}
        case 10:uploadOnly.Reset();break;
        case 11:{std::vector<uint8_t> data(pod<uint32_t>(p));uploadOnly.ConsumeLocalToHostBytes(data.data(),uint32_t(data.size()));break;}
        default:throw std::runtime_error("unsupported memory record");
        }
    };
    for(const auto& rec:history) replayMemory(rec);
    std::vector<GsTexturePass> texturePasses;std::vector<GsFrameBoundary> frameBoundaries;size_t shadowConsumed=0;
    std::vector<GsTestPrimitive> shadowCommands;std::vector<GsTestPixel> shadowInitial(128*128);
    uint32_t shadowStride=0;
    for(const auto& rec:records) if(rec.type==1) {const auto b=pod<GSPrimitiveBatch>(rec.bytes);if(b.state.context.frame.fbp==210) {shadowStride=b.state.context.frame.fbw;break;}}
    if(connected&&shadowStride) for(uint32_t y=0;y<128;++y) for(uint32_t x=0;x<128;++x)
        shadowInitial[y*128+x][0]=uploadOnly.ReadVram(GS_PSM_CT32,6720,shadowStride,x,y);
    auto appendShadowDraw=[&](const GSPrimitiveBatch& b) {
        const auto& s=b.state;const auto& c=s.context;const uint32_t width=128,height=128;
        if(c.frame.psm!=GS_PSM_CT32||c.frame.fbw!=shadowStride||s.prim.tme||s.prim.type!=GS_PRIM_SPRITE||!c.zbuf.zmask||s.scanmsk||s.dthe||!s.colclamp)
            throw std::runtime_error("shadow state outside connected experiment");
                GsTestPrimitive prim;auto& state=prim.state;
                state.textureWidth=s.textureWidth;state.textureHeight=s.textureHeight;
                state.flags=uint32_t(s.prim.tme)|(uint32_t(s.linearFilter)<<1)|(uint32_t(s.prim.fst)<<2)|(uint32_t(s.prim.iip)<<3)|(uint32_t(s.prim.abe)<<4)|(uint32_t(s.pabe)<<5)|(uint32_t(s.prim.fge)<<6)|(uint32_t(c.tex0.tfx)<<8)|(uint32_t(c.tex0.tcc)<<10);
                state.test=uint32_t(c.test);state.alpha=uint32_t(c.alpha);state.fixedAlpha=uint32_t(c.alpha>>32)&255;state.fba=uint32_t(c.fba&1);
                state.clampLow=uint32_t(c.clamp);state.clampHigh=uint32_t(c.clamp>>32);state.fbmsk=c.frame.fbmsk;state.zmask=c.zbuf.zmask;
                state.reserved[0]=0;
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
                } else throw std::runtime_error("unimplemented primitive kind");
                prim.minX=std::max({prim.minX,int(c.scissor.x0),0});prim.maxX=std::min({prim.maxX,int(c.scissor.x1),int(width)-1});
                prim.minY=std::max({prim.minY,int(c.scissor.y0),0});prim.maxY=std::min({prim.maxY,int(c.scissor.y1),int(height)-1});
        if(prim.minX<=prim.maxX&&prim.minY<=prim.maxY) {if(frameBuilder) frameBuilder->appendShadow(prim);else shadowCommands.push_back(prim);}
    };
    uint32_t sourceChecks=0,sourceMismatches=0;uint64_t sourceTexelDifferences=0;
    std::map<std::string,std::pair<uint32_t,uint64_t>> dependentSources;
    double uploadOnlyDecodeMs=0,memoryReplayMs=0;
    GSCpuBackend oracle;oracle.Initialize(vram.data(),uint32_t(vram.size()));
    // Replay earlier frames first so both initial VRAM and persistent CLUT state are correct.
    for(const auto& rec:history) {const auto& p=rec.bytes;switch(rec.type) {
        case 1:if(!skipOracle) oracle.Submit(pod<GSPrimitiveBatch>(p));break;
        case 2:oracle.LoadClut(pod<GSTex0Reg>(p),pod<GSTexClutReg>(p,sizeof(GSTex0Reg)));break;
        case 3:oracle.BeginTransfer(pod<GSTransferCommand>(p));break;
        case 4:oracle.UploadImage(p.data(),uint32_t(p.size()));break;
        case 5:oracle.Flush();break;case 6:oracle.TextureFlush();break;
        case 8:if(!skipOracle) oracle.ClearFramebuffer(pod<GSContext>(p),pod<uint32_t>(p,sizeof(GSContext)));break;
        case 9:{uint32_t v[6];if(p.size()!=sizeof(v)) throw std::runtime_error("bad VRAM record");std::memcpy(v,p.data(),sizeof(v));oracle.WriteVram(v[0],v[1],v[2],v[3],v[4],v[5]);break;}
        case 10:oracle.Reset();break;
        case 11:{std::vector<uint8_t> data(pod<uint32_t>(p));oracle.ConsumeLocalToHostBytes(data.data(),uint32_t(data.size()));break;}
        default:throw std::runtime_error("unsupported prior frame record");
    }}
    const auto initialVram=vram;
    std::map<std::pair<uint32_t,uint32_t>,uint32_t> depthLayers;
    for(const auto& rec:records) if(rec.type==1) {const auto b=pod<GSPrimitiveBatch>(rec.bytes);if(b.state.context.frame.fbp==target||(persistent&&surfaceBanks.count(b.state.context.frame.fbp))) {
        const auto& z=b.state.context.zbuf;const auto key=std::make_pair(z.zbp,uint32_t(z.psm));
        if(!depthLayers.count(key)) {if(depthLayers.size()>=4) throw std::runtime_error("more than four depth surfaces");depthLayers.emplace(key,uint32_t(depthLayers.size()));}
    }}
    if(depthLayers.empty()) depthLayers.emplace(std::make_pair(0u,uint32_t(GS_PSM_Z24)),0);
    std::vector<GsTestPixel> initial(size_t(width)*height);
    for(uint32_t y=0;y<height;++y) for(uint32_t x=0;x<width;++x) {
        auto& pixel=initial[size_t(y)*width+x];pixel[0]=(connected?uploadOnly:oracle).ReadVram(fpsm,target*32,fbw,x,y);
        for(auto [key,layer]:depthLayers) pixel[layer+1]=(connected?uploadOnly:oracle).ReadVram(key.second,key.first*32,fbw,x,y);
    }
    std::vector<std::vector<GsTestPixel>> extraSurfaces(surfaceBanks.size()-1);
    if(persistent) for(auto [fbp,bank]:surfaceBanks) if(bank) {
        auto& surface=extraSurfaces[bank-1];surface.resize(initial.size());uint32_t psm=0,bw=0;
        for(const auto& rec:records) if(rec.type==1) {const auto b=pod<GSPrimitiveBatch>(rec.bytes);if(b.state.context.frame.fbp==fbp) {psm=b.state.context.frame.psm;bw=b.state.context.frame.fbw;break;}}
        if(bw!=fbw||(psm!=GS_PSM_CT32&&psm!=GS_PSM_CT24)) throw std::runtime_error("persistent bank format/stride unsupported");
        for(uint32_t y=0;y<height;++y) for(uint32_t x=0;x<width;++x) {auto& pixel=surface[size_t(y)*width+x];pixel[0]=uploadOnly.ReadVram(psm,fbp*32,bw,x,y);
            for(auto [key,layer]:depthLayers) pixel[layer+1]=uploadOnly.ReadVram(key.second,key.first*32,bw,x,y);}
    }
    std::vector<GsTestPrimitive> primitives;std::vector<uint32_t> atlas,controlAtlas;
    struct SharedItem {GSPrimitiveBatch batch;uint32_t textureOffset;};std::vector<SharedItem> sharedItems;
    struct Texture {uint32_t offset,count;};std::unordered_map<std::string,Texture> cache;cache.reserve(256);std::multimap<uint64_t,Texture> unique;
    std::map<std::array<uint16_t,512>,uint32_t> palettes;uint32_t paletteId=0;
    auto updatePalette=[&] {const auto clut=(connected?uploadOnly:oracle).ReplayClut();
        auto [found,inserted]=palettes.emplace(clut,uint32_t(palettes.size()));paletteId=found->second;};
    updatePalette();
    GSTransferCommand activeTransfer{};uint32_t orderedUploadPixels=0;
    std::array<uint64_t,512> pageVersions{};
    std::map<std::string,std::vector<uint32_t>> dependencyCache;
    auto pagesFor=[](uint32_t psm,uint32_t base,uint32_t bw,uint32_t x,uint32_t y,uint32_t w,uint32_t h) {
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
    auto dirty=[&](uint32_t psm,uint32_t base,uint32_t bw,uint32_t x,uint32_t y,uint32_t w,uint32_t h) {
        for(uint32_t page:pagesFor(psm,base,bw,x,y,w,h)) ++pageVersions[page];
    };
    uint32_t frameDecodes=0;double frameSourceDecodeMs=0;
    auto framePrepStart=std::chrono::steady_clock::now();
    auto reportPrep=[&] {
        std::cout<<"cpuFrame="<<frameBoundaries.size()<<" decodeMisses="<<frameDecodes<<" textureDecodeMs="<<frameSourceDecodeMs
            <<" sourcePreparationMs="<<std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-framePrepStart).count()<<'\n';
        frameDecodes=0;frameSourceDecodeMs=0;framePrepStart=std::chrono::steady_clock::now();
    };
    auto finishFrame=[&] {
        reportPrep();
        if(frameBuilder) {const auto start=std::chrono::steady_clock::now();directFrames.emplace_back();frameBuilder->finish(directFrames.back());
            directBuildMs.push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count());framePrepStart=std::chrono::steady_clock::now();}
        frameBoundaries.push_back({uint32_t(primitives.size()),uint32_t(texturePasses.size())});
    };
    uint64_t generation=0;uint32_t counts[8]{};std::map<uint64_t,uint32_t> alphaModes,testModes;
    double decodeMs=0,rasterMs=0;const auto prepStart=std::chrono::steady_clock::now();
    for(const auto& rec:records) {const auto& p=rec.bytes;
        const uint32_t uploadBegin=rec.type==4?uploadOnly.GetTransferSnapshot().copiedPixels:0;
        {const auto t=std::chrono::steady_clock::now();replayMemory(rec);memoryReplayMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();}
        switch(rec.type) {
        case 1: {
            const auto b=pod<GSPrimitiveBatch>(p);const auto& s=b.state;const auto& c=s.context;
            if(connected&&c.frame.fbp==210) appendShadowDraw(b);
            if(c.frame.fbp==target||(persistent&&surfaceBanks.count(c.frame.fbp))) {
                ++counts[uint32_t(s.prim.type)&7];++alphaModes[c.alpha];++testModes[c.test];
                if(c.frame.psm!=0&&c.frame.psm!=1) throw std::runtime_error("target format outside RGBA32/RGB24 test");
                if(c.frame.fbw!=fbw) throw std::runtime_error("target stride changed");
                if(s.scanmsk||s.dthe||!s.colclamp) throw std::runtime_error("untested scanmask/dither/colour-wrap state");
                if(s.prim.tme) {
                    const auto checkAxis=[](uint32_t mode,uint32_t lo,uint32_t hi,uint32_t size) {
                        if((mode==2&&(lo>hi||hi>=size))||(mode==3&&((lo|hi)>=size))) throw std::runtime_error("region addresses outside decoded snapshot");
                    };
                    checkAxis(uint32_t(c.clamp&3),uint32_t((c.clamp>>4)&1023),uint32_t((c.clamp>>14)&1023),s.textureWidth);
                    checkAxis(uint32_t((c.clamp>>2)&3),uint32_t((c.clamp>>24)&1023),uint32_t((c.clamp>>34)&1023),s.textureHeight);
                }
                GsTestPrimitive prim;auto& state=prim.state;
                state.textureWidth=s.textureWidth;state.textureHeight=s.textureHeight;
                state.flags=uint32_t(s.prim.tme)|(uint32_t(s.linearFilter)<<1)|(uint32_t(s.prim.fst)<<2)|(uint32_t(s.prim.iip)<<3)|(uint32_t(s.prim.abe)<<4)|(uint32_t(s.pabe)<<5)|(uint32_t(s.prim.fge)<<6)|(uint32_t(c.tex0.tfx)<<8)|(uint32_t(c.tex0.tcc)<<10);
                state.test=uint32_t(c.test);state.alpha=uint32_t(c.alpha);state.fixedAlpha=uint32_t(c.alpha>>32)&255;state.fba=uint32_t(c.fba&1);
                state.clampLow=uint32_t(c.clamp);state.clampHigh=uint32_t(c.clamp>>32);state.fbmsk=c.frame.fbmsk;state.zmask=c.zbuf.zmask;
                state.reserved[0]=depthLayers.at({c.zbuf.zbp,uint32_t(c.zbuf.psm)});
                if(persistent) state.reserved[1]=surfaceBanks.at(c.frame.fbp);
                state.fog=uint32_t(s.fogR)|(uint32_t(s.fogG)<<8)|(uint32_t(s.fogB)<<16);state.zpsm=c.zbuf.psm;state.fpsm=c.frame.psm;
                if(s.prim.tme) {
                    // Sampling depends on the loaded palette, not the CLUT load command/cbp.
                    const uint32_t fields[]={uint32_t(c.tex0.tbp0),uint32_t(c.tex0.tbw),uint32_t(c.tex0.psm),uint32_t(c.tex0.cpsm),uint32_t(c.tex0.csm),uint32_t(c.tex0.csa),s.textureWidth,s.textureHeight};
                    std::string key(reinterpret_cast<const char*>(fields),sizeof(fields));
                    if(persistent&&c.tex0.tbp0!=6720) {
                        auto foundDeps=dependencyCache.find(key);
                        if(foundDeps==dependencyCache.end()) foundDeps=dependencyCache.emplace(key,pagesFor(c.tex0.psm,c.tex0.tbp0,c.tex0.tbw,0,0,s.textureWidth,s.textureHeight)).first;
                        for(uint32_t page:foundDeps->second) key.append(reinterpret_cast<const char*>(&pageVersions[page]),sizeof(uint64_t));
                    } else key.append(reinterpret_cast<const char*>(&generation),sizeof(generation));
                    key.append(reinterpret_cast<const char*>(&s.texa),sizeof(s.texa));
                    const uint32_t psm=c.tex0.psm;
                    if(psm==GS_PSM_T8||psm==GS_PSM_T8H||psm==GS_PSM_T4||psm==GS_PSM_T4HL||psm==GS_PSM_T4HH) {
                        if(persistent) key.append(reinterpret_cast<const char*>(&paletteId),sizeof(paletteId));
                        else {const auto clut=(connected?uploadOnly:oracle).ReplayClut();key.append(reinterpret_cast<const char*>(clut.data()),sizeof(clut));}
                    }
                    auto found=cache.find(key);
                    if(found==cache.end()) {
                        const bool gpuSource=connected&&c.tex0.tbp0==6720;
                        std::vector<uint32_t> rgba;
                        if(!skipOracle) {const auto t=std::chrono::steady_clock::now();oracle.ReplayDecodeTexture(s,rgba);
                            decodeMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();}
                        std::vector<uint32_t> source;
                        if(skipOracle&&gpuSource) source.resize(size_t(s.textureWidth)*s.textureHeight,0);
                        else {const auto sourceStart=std::chrono::steady_clock::now();uploadOnly.ReplayDecodeTexture(s,source);
                            const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-sourceStart).count();
                            uploadOnlyDecodeMs+=ms;++frameDecodes;frameSourceDecodeMs+=ms;}
                        if(skipOracle) rgba=source;
                        if(source.size()!=rgba.size()) throw std::runtime_error("source size mismatch");
                        uint64_t differences=0;for(size_t i=0;i<rgba.size();++i) differences+=(rgba[i]!=source[i]);
                        ++sourceChecks;if(differences) {
                            ++sourceMismatches;sourceTexelDifferences+=differences;
                            const std::string name="tbp="+std::to_string(c.tex0.tbp0)+" psm="+std::to_string(c.tex0.psm)+" size="+std::to_string(s.textureWidth)+"x"+std::to_string(s.textureHeight);
                            auto& stats=dependentSources[name];++stats.first;stats.second+=differences;
                        }

                        if(gpuSource&&(c.tex0.psm!=GS_PSM_CT32||s.textureWidth!=128||s.textureHeight!=128||c.tex0.tbw!=shadowStride||!shadowStride)) throw std::runtime_error("shadow texture alias outside connected experiment");
                        const auto& selected=connected?source:rgba;
                        uint64_t hash=14695981039346656037ull;for(auto v:selected) {hash^=v;hash*=1099511628211ull;}
                        Texture tex{uint32_t(atlas.size()),uint32_t(rgba.size())};bool exists=false;auto range=unique.equal_range(hash);
                        for(auto it=range.first;it!=range.second;++it) if(!gpuSource&&it->second.count==selected.size()&&std::equal(selected.begin(),selected.end(),atlas.begin()+it->second.offset)) {tex=it->second;exists=true;break;}
                        if(!exists) {
                            controlAtlas.insert(controlAtlas.end(),rgba.begin(),rgba.end());
                            if(gpuSource) {
                                atlas.resize(atlas.size()+rgba.size(),0); // GPU overwrites this slot before any main-pass sample.
                                if(frameBuilder) {frameBuilder->snapshotShadow(tex.offset);++directSnapshots;}
                                else if(persistent) {
                                    std::vector<GsTestPrimitive> updates(shadowCommands.begin()+shadowConsumed,shadowCommands.end());
                                    shadowConsumed=shadowCommands.size();texturePasses.push_back({128,128,tex.offset,std::move(updates),shadowInitial,true});
                                } else texturePasses.push_back({128,128,tex.offset,shadowCommands,shadowInitial});
                            } else {atlas.insert(atlas.end(),selected.begin(),selected.end());unique.emplace(hash,tex);}
                        }
                        found=cache.emplace(key,tex).first;
                    }
                    if(verifyCache&&persistent&&c.tex0.tbp0!=6720) {
                        std::vector<uint32_t> fresh;uploadOnly.ReplayDecodeTexture(s,fresh);++cacheHitChecks;
                        if(fresh.size()!=found->second.count||!std::equal(fresh.begin(),fresh.end(),atlas.begin()+found->second.offset)) throw std::runtime_error("stale persistent texture cache");
                    }
                    state.textureOffset=found->second.offset;
                }
                if(!skipOracle) sharedItems.push_back({b,state.textureOffset});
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
                } else throw std::runtime_error("unimplemented primitive kind");
                prim.minX=std::max({prim.minX,int(c.scissor.x0),0});prim.maxX=std::min({prim.maxX,int(c.scissor.x1),int(width)-1});
                prim.minY=std::max({prim.minY,int(c.scissor.y0),0});prim.maxY=std::min({prim.maxY,int(c.scissor.y1),int(height)-1});
                if(prim.minX<=prim.maxX&&prim.minY<=prim.maxY) {if(frameBuilder) frameBuilder->appendMain(prim);else primitives.push_back(prim);}
            }
            if(!skipOracle) {const auto t=std::chrono::steady_clock::now();oracle.Submit(b);rasterMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();}
            if(persistent?c.frame.fbp==210:c.frame.fbp!=target) ++generation;break;
        }
        case 2:oracle.LoadClut(pod<GSTex0Reg>(p),pod<GSTexClutReg>(p,sizeof(GSTex0Reg)));if(persistent) updatePalette();break;
        case 3:activeTransfer=pod<GSTransferCommand>(p);oracle.BeginTransfer(activeTransfer);
            if(persistent&&(activeTransfer.direction==0||activeTransfer.direction==2)) {const auto& t=activeTransfer;
                dirty(t.bitbltbuf.dpsm,t.bitbltbuf.dbp,t.bitbltbuf.dbw,t.trxpos.dsax,t.trxpos.dsay,t.trxreg.rrw,t.trxreg.rrh);}
            break;
        case 4: {
            oracle.UploadImage(p.data(),uint32_t(p.size()));++generation;
            const auto& t=activeTransfer;
            if(connected&&t.direction==0&&t.bitbltbuf.dbp==6720) {
                if(t.bitbltbuf.dpsm!=GS_PSM_CT32||uint32_t(t.trxpos.dsax)+t.trxreg.rrw>64||uint32_t(t.trxpos.dsay)+t.trxreg.rrh>32)
                    throw std::runtime_error("shadow upload outside first CT32 page");
                const uint32_t end=uploadOnly.GetTransferSnapshot().copiedPixels;
                for(uint32_t n=uploadBegin;n<end;++n) {
                    const uint32_t x=t.trxpos.dsax+n%t.trxreg.rrw,y=t.trxpos.dsay+n/t.trxreg.rrw;
                    GsTestPrimitive patch{};patch.kind=3;patch.minX=patch.maxX=int(x);patch.minY=patch.maxY=int(y);
                    const uint32_t color=uploadOnly.ReadVram(GS_PSM_CT32,6720,shadowStride,x,y);
                    for(uint32_t c=0;c<4;++c) patch.vertices[0].rgba[c]=float((color>>(c*8))&255);
                    if(frameBuilder) frameBuilder->appendShadow(patch);else shadowCommands.push_back(patch);
                }
            }
            const bool bankUpload=persistent&&t.bitbltbuf.dbp%32==0&&surfaceBanks.count(t.bitbltbuf.dbp/32);
            if(t.direction==0&&(t.bitbltbuf.dbp==target*32||bankUpload)) {
                const bool firstPage=uint32_t(t.trxpos.dsax)+t.trxreg.rrw<=64&&uint32_t(t.trxpos.dsay)+t.trxreg.rrh<=32;
                if(t.bitbltbuf.dpsm!=fpsm||(t.bitbltbuf.dbw!=fbw&&!firstPage)) throw std::runtime_error("target upload format/stride alias unsupported");
                // Offline test representation of an ordered host upload. Live code should copy
                // transfer rectangles directly, rather than expand them into point records.
                const uint32_t uploadEnd=uploadOnly.GetTransferSnapshot().copiedPixels;
                for(uint32_t n=uploadBegin;n<uploadEnd;++n) {
                        const uint32_t x=t.trxpos.dsax+n%t.trxreg.rrw,y=t.trxpos.dsay+n/t.trxreg.rrw;
                        if(x>=width||y>=height) continue;
                        GsTestPrimitive patch{};patch.kind=3;patch.minX=patch.maxX=int(x);patch.minY=patch.maxY=int(y);
                        const uint32_t color=uploadOnly.ReadVram(t.bitbltbuf.dpsm,t.bitbltbuf.dbp,fbw,x,y);
                        if(persistent) patch.state.reserved[1]=surfaceBanks.at(t.bitbltbuf.dbp/32);
                        for(uint32_t c=0;c<4;++c) patch.vertices[0].rgba[c]=float((color>>(c*8))&255);
                        if(frameBuilder) frameBuilder->appendMain(patch);else primitives.push_back(patch);++orderedUploadPixels;
                    }
            }
            break;
        }
        case 12:finishFrame();break;
        case 5:oracle.Flush();break;
        case 6:oracle.TextureFlush();break;
        case 8:throw std::runtime_error("clear API record requires an ordered clear operation");
        case 9: {uint32_t v[6];if(p.size()!=sizeof(v)) throw std::runtime_error("bad VRAM record");std::memcpy(v,p.data(),sizeof(v));oracle.WriteVram(v[0],v[1],v[2],v[3],v[4],v[5]);if(persistent) dirty(v[0],v[1],v[2],v[3],v[4],1,1);++generation;break;}
        case 10:oracle.Reset();if(persistent) {for(auto& version:pageVersions) ++version;updatePalette();}++generation;break;
        case 11: {std::vector<uint8_t> data(pod<uint32_t>(p));oracle.ConsumeLocalToHostBytes(data.data(),uint32_t(data.size()));break;}
        default:throw std::runtime_error("unsupported record");
        }
    }
    if(persistent) finishFrame();
    std::vector<uint32_t> reference(size_t(width)*height);
    for(uint32_t y=0;y<height;++y) for(uint32_t x=0;x<width;++x) reference[size_t(y)*width+x]=oracle.ReadVram(fpsm,target*32,fbw,x,y);
    const double prepMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-prepStart).count();
    auto sharedVram=initialVram;GSCpuBackend shared;shared.Initialize(sharedVram.data(),uint32_t(sharedVram.size()));
    if(!skipOracle) for(const auto& item:sharedItems) {shared.ReplayTexture(item.batch.state.prim.tme?controlAtlas.data()+item.textureOffset:nullptr);shared.Submit(item.batch);}
    uint32_t sharedMismatch=0;std::vector<uint32_t> sharedReference(reference.size());
    if(!skipOracle) for(uint32_t y=0;y<height;++y) for(uint32_t x=0;x<width;++x) {const auto i=size_t(y)*width+x;sharedReference[i]=shared.ReadVram(fpsm,target*32,fbw,x,y);sharedMismatch+=((sharedReference[i]&0xffffff)!=(reference[i]&0xffffff));}
    if(!skipOracle) ppm(std::string(argv[2])+"_shared_cpu.ppm",sharedReference,width,height);
    const auto binStart=std::chrono::steady_clock::now();const uint32_t tx=(width+7)/8,ty=(height+7)/8;
    std::vector<std::vector<uint32_t>> bins(size_t(tx)*ty);
    if(!persistent) for(uint32_t i=0;i<primitives.size();++i) {const auto& p=primitives[i];for(uint32_t y=uint32_t(p.minY)/8;y<=uint32_t(p.maxY)/8;++y) for(uint32_t x=uint32_t(p.minX)/8;x<=uint32_t(p.maxX)/8;++x) bins[size_t(y)*tx+x].push_back(i);}
    std::vector<uint32_t> offsets,indices;for(const auto& bin:bins) {offsets.push_back(uint32_t(indices.size()));indices.insert(indices.end(),bin.begin(),bin.end());}offsets.push_back(uint32_t(indices.size()));
    const double binMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-binStart).count();
    GsStateResult result;
    if(frameBuilder) {
        GsRuntimeConfig config;config.width=width;config.height=height;config.framebufferBanks=uint32_t(surfaceBanks.size());config.shaderDirectory=argv[3];
        config.initialPixels=initial;for(const auto& bank:extraSurfaces) config.initialPixels.insert(config.initialPixels.end(),bank.begin(),bank.end());
        config.initialPixels.insert(config.initialPixels.end(),shadowInitial.begin(),shadowInitial.end());
        config.forceFp32=std::getenv("TC3_VK_FORCE_FP32");config.diagnosticGate=std::getenv("TC3_VK_STREAM_STRESS");
        if(const char* limit=std::getenv("TC3_VK_STREAM_UPLOAD_LIMIT")) config.acceptedUploadLimit=std::stoull(limit);
        result=testRuntimeSession(std::move(config),directFrames,atlas,repetitions);result.frameBuildMs=directBuildMs;
        std::cout<<"runtimeSession=1 directFrames="<<directFrames.size()<<" aggregateRemapMs=0 gpuSnapshots="<<directSnapshots<<'\n';
    } else result=testGsStates(width,height,primitives,offsets,indices,atlas,initial,argv[3],repetitions,texturePasses,frameBoundaries,extraSurfaces);
    size_t visiblePrimitiveCount=primitives.size();
    if(frameBuilder) for(const auto& frame:directFrames) visiblePrimitiveCount+=frame.primitives.size();
    const size_t texturePassCount=frameBuilder?directSnapshots:texturePasses.size();
    for(uint32_t f=0;f<result.frameGpuMs.size();++f) std::cout<<"gpuFrame="<<f<<" ms="<<result.frameGpuMs[f]
        <<" cpuTileBuildMs="<<(f<result.frameBuildMs.size()?result.frameBuildMs[f]:0)<<'\n';
    std::cout<<"verifiedTextureLookups="<<cacheHitChecks<<'\n';
    if(result.streaming) {
        std::cout<<"streaming=1 accepted="<<result.streamAccepted<<" busyReturns="<<result.streamBusy<<" atlasBytesTotal="<<result.streamAtlasBytes
            <<" busyMaxUs="<<result.streamBusyMaxUs<<" gateTest="<<result.streamGateTest<<'\n';
        for(uint32_t f=0;f<result.frameAtlasBytes.size();++f) std::cout<<"streamFrame="<<f<<" atlasUploadBytes="<<result.frameAtlasBytes[f]
            <<" workUploadBytes="<<result.frameWorkBytes[f]<<" cpuPacketBuildMs="<<result.framePacketBuildMs[f]<<" cpuSubmitMs="<<result.frameSubmitMs[f]<<'\n';
    }
    if(skipOracle) {
        std::vector<uint32_t> gpu(result.pixels.size());for(size_t i=0;i<gpu.size();++i) gpu[i]=result.pixels[i][0];
        ppm(std::string(argv[2])+"_gpu.ppm",gpu,width,height);
        std::ofstream rgbaOut(std::string(argv[2])+"_gpu.rgba",std::ios::binary);rgbaOut.write(reinterpret_cast<const char*>(gpu.data()),gpu.size()*4);
        if(!rgbaOut) throw std::runtime_error("write raw GPU output");
        std::cout<<"frame="<<selectedFrame<<" connected="<<connected<<" oracleDisabled=1 framebufferBanks="<<surfaceBanks.size()<<" priorRecords="<<priorRecords<<" gpuTexturePasses="<<texturePassCount
            <<"\ncpuOriginalRasterMs="<<rasterMs<<" oracleTextureDecodeMs="<<decodeMs<<" uploadOnlyDecodeMs="<<uploadOnlyDecodeMs
            <<" memoryReplayMs="<<memoryReplayMs<<" sourcePreparationMs="<<prepMs<<" cpuBinningMs="<<binMs<<" gpuRasterMs="<<result.gpuMs
            <<"\nvalidationErrors="<<result.validationErrors<<"\n";
        return result.validationErrors?2:0;
    }
    {std::vector<uint32_t> raw(result.pixels.size());for(size_t i=0;i<raw.size();++i) raw[i]=result.pixels[i][0];
     std::ofstream rgbaOut(std::string(argv[2])+"_gpu.rgba",std::ios::binary);rgbaOut.write(reinterpret_cast<const char*>(raw.data()),raw.size()*4);if(!rgbaOut) throw std::runtime_error("write raw GPU output");}
    std::vector<uint32_t> gpu(reference.size()),difference(reference.size());uint64_t totalError=0;uint32_t over0=0,over2=0,over8=0,alphaMismatch=0,maxError=0;
    for(size_t i=0;i<reference.size();++i) {gpu[i]=result.pixels[i][0];uint32_t worst=0,delta=0;for(int c=0;c<3;++c) {uint32_t e=uint32_t(std::abs(int((gpu[i]>>(c*8))&255)-int((reference[i]>>(c*8))&255)));totalError+=e;worst=std::max(worst,e);delta|=std::min(255u,e*8)<<(c*8);}difference[i]=delta;over0+=(worst!=0);over2+=(worst>2);over8+=(worst>8);alphaMismatch+=((gpu[i]>>24)!=(reference[i]>>24));maxError=std::max(maxError,worst);}
    if(alphaMismatch) {
        std::map<std::pair<uint32_t,uint32_t>,uint32_t> pairs;
        for(size_t i=0;i<reference.size();++i) if((gpu[i]>>24)!=(reference[i]>>24)) ++pairs[{reference[i]>>24,gpu[i]>>24}];
        for(auto [pair,count]:pairs) std::cout<<"alphaDifference cpu="<<pair.first<<" gpu="<<pair.second<<" pixels="<<count<<'\n';
    }
    ppm(std::string(argv[2])+"_cpu.ppm",reference,width,height);ppm(std::string(argv[2])+"_gpu.ppm",gpu,width,height);ppm(std::string(argv[2])+"_diff_x8.ppm",difference,width,height);
    std::cout<<"frame="<<selectedFrame<<"\n"<<"connected="<<connected<<" framebufferBanks="<<surfaceBanks.size()<<" priorRecords="<<priorRecords<<" gpuTexturePasses="<<texturePassCount<<"\n"<<"device="<<result.device<<" fp64Depth="<<result.fp64Depth<<" size="<<width<<'x'<<height<<" target="<<target<<" displayTarget="<<displayTarget
        <<"\ntriangles="<<(counts[3]+counts[4]+counts[5])<<" sprites="<<counts[6]<<" points="<<counts[0]<<" visiblePrimitives="<<visiblePrimitiveCount<<" tileEntries="<<indices.size()<<" uniqueTextures="<<unique.size()<<" orderedUploadPixels="<<orderedUploadPixels<<" textureBytes="<<atlas.size()*4<<" depthSurfaces="<<depthLayers.size()
        <<"\noraclePreparationMs="<<prepMs<<" cpuOriginalRasterMs="<<rasterMs<<" sharedTextureDecodeMs="<<decodeMs<<" cpuBinningMs="<<binMs<<" gpuRasterMs="<<result.gpuMs<<" hostUploadSubmitReadbackAmortizedMs="<<result.hostMs
        <<"\nrgbMeanAbsoluteError="<<double(totalError)/(reference.size()*3)<<" maxChannelError="<<maxError<<" pixelsDifferent="<<over0<<" pixelsOver2="<<over2<<" pixelsOver8="<<over8<<" totalPixels="<<reference.size()<<" alphaMismatch="<<alphaMismatch
        <<"\nsharedDecodeCpuPixelsDifferentFromOriginal="<<sharedMismatch<<"\nvalidationErrors="<<result.validationErrors<<"\nblendStates:";
    for(auto [state,n]:alphaModes) std::cout<<' '<<std::hex<<state<<std::dec<<'='<<n;
    std::cout<<"\ntestStates:";for(auto [state,n]:testModes) std::cout<<' '<<std::hex<<state<<std::dec<<'='<<n;std::cout<<'\n';
    std::cout<<"uploadOnlySourceChecks="<<sourceChecks<<" mismatchedSnapshots="<<sourceMismatches<<" differingTexels="<<sourceTexelDifferences<<" memoryReplayMs="<<memoryReplayMs<<" uploadOnlyDecodeMs="<<uploadOnlyDecodeMs<<'\n';
    for(const auto& [name,stats]:dependentSources) std::cout<<"renderDependentTexture "<<name<<" snapshots="<<stats.first<<" differingTexels="<<stats.second<<'\n';
    return result.validationErrors?2:0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
