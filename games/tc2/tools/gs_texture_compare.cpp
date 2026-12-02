// Stage 2: actual captured triangle textures/shading, shared palette decode, no blending.
// Both test paths use GEQUAL depth + alpha KEEP and clear once. Original replay supplies texture snapshots.
#include "runtime/gs/gs_cpu_backend.h"
#include "../src/rhi/triangle_test.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>

template<class T> T pod(const std::vector<uint8_t>& b,size_t offset=0) {
    if(offset+sizeof(T)>b.size()) throw std::runtime_error("short record"); T v; std::memcpy(&v,b.data()+offset,sizeof(v)); return v;
}
void ppm(const std::string& path,const std::vector<uint8_t>& rgba,uint32_t w,uint32_t h) {
    std::ofstream o(path,std::ios::binary); o<<"P6\n"<<w<<' '<<h<<"\n255\n";
    for(size_t i=0;i<size_t(w)*h*4;i+=4) o.write(reinterpret_cast<const char*>(rgba.data()+i),3);
    if(!o) throw std::runtime_error("write output");
}
struct Record { uint8_t type; std::vector<uint8_t> bytes; };
struct Item { GSPrimitiveBatch batch; uint32_t offset=0; };
int main(int argc,char** argv) try {
    if(argc<4) { std::cerr<<"gs_texture_compare capture.bin output-prefix shader-directory\n"; return 1; }
    const bool states=argc>4&&(std::string(argv[4])=="states"||std::string(argv[4])=="states-no-blend");
    const bool blending=(states&&std::string(argv[4])!="states-no-blend")||(argc>4&&std::string(argv[4])=="blend");
    std::ifstream in(argv[1],std::ios::binary); char magic[8]; uint32_t head[6]; in.read(magic,8); in.read(reinterpret_cast<char*>(head),24);
    if(!in||std::memcmp(magic,"TC3GSCAP",8)||head[0]!=1||head[1]!=sizeof(GSPrimitiveBatch)||head[5]!=0x400000) throw std::runtime_error("bad capture");
    std::vector<uint8_t> vram(head[5]); in.read(reinterpret_cast<char*>(vram.data()),vram.size());
    std::vector<Record> records; uint32_t target=0;
    for(;;) {
        uint8_t t; uint32_t n; in.read(reinterpret_cast<char*>(&t),1); in.read(reinterpret_cast<char*>(&n),4);
        if(!in||n>64000000) throw std::runtime_error("short capture");
        Record r{t,std::vector<uint8_t>(n)}; in.read(reinterpret_cast<char*>(r.bytes.data()),n); if(!in) throw std::runtime_error("short payload");
        if(t==7) { const auto pmode=pod<uint64_t>(r.bytes); target=uint32_t(pod<uint64_t>(r.bytes,pmode&1?16:32)&511); break; }
        records.push_back(std::move(r));
    }
    constexpr uint32_t w=640,h=224; GSCpuBackend oracle; oracle.Initialize(vram.data(),uint32_t(vram.size()));
    std::vector<Item> items; std::vector<uint32_t> atlas; std::vector<tc3::rhi::Vertex> vertices; std::vector<tc3::rhi::Draw> draws;
    struct Texture { uint32_t offset,count; };
    std::map<std::string,Texture> decoded; std::multimap<uint64_t,Texture> unique;
    uint64_t generation=0; uint32_t uniqueCount=0; const auto prepStart=std::chrono::steady_clock::now();
    for(const auto& rec:records) { const auto& p=rec.bytes;
        switch(rec.type) {
        case 1: {
            const auto original=pod<GSPrimitiveBatch>(p); auto b=original;
            if(b.vertexCount==3&&b.state.prim.type>=GS_PRIM_TRIANGLE&&b.state.prim.type<=GS_PRIM_TRIFAN&&b.state.context.frame.fbp==target) {
                auto& c=b.state.context; auto& s=b.state;
                if((c.clamp&15)!=0&&(c.clamp&15)!=5) throw std::runtime_error("unimplemented region clamp in capture");
                uint32_t textureOffset=0;
                if(s.prim.tme) {
                    std::string key(reinterpret_cast<const char*>(&c.tex0),sizeof(c.tex0));
                    key.append(reinterpret_cast<const char*>(&s.texa),sizeof(s.texa)); key.append(reinterpret_cast<const char*>(&generation),sizeof(generation));
                    auto found=decoded.find(key);
                    if(found==decoded.end()) {
                        std::vector<uint32_t> rgba; oracle.ReplayDecodeTexture(s,rgba);
                        uint64_t hash=14695981039346656037ull;
                        for(auto v:rgba) { hash^=v; hash*=1099511628211ull; }
                        Texture tex{uint32_t(atlas.size()),uint32_t(rgba.size())}; bool exists=false;
                        auto range=unique.equal_range(hash);
                        for(auto it=range.first;it!=range.second;++it)
                            if(it->second.count==rgba.size()&&std::equal(rgba.begin(),rgba.end(),atlas.begin()+it->second.offset)) { tex=it->second; exists=true; break; }
                        if(!exists) { atlas.insert(atlas.end(),rgba.begin(),rgba.end()); unique.emplace(hash,tex); ++uniqueCount; }
                        found=decoded.emplace(key,tex).first;
                    }
                    textureOffset=found->second.offset;
                }
                // First texture stage uses the same simplified depth/alpha/fog/blend policy on both paths.
                const uint32_t blendMode=blending&&s.prim.abe&&c.alpha!=0x2a ? 1u:0u;
                if(blendMode&&c.alpha!=0x44) throw std::runtime_error("blend mode not covered by this stage");
                s.prim.abe=blendMode!=0; s.prim.fge=false; s.pabe=false;
                c.test=(c.test&0xfffull)|0x50000; c.frame.fbmsk=0; c.frame.psm=GS_PSM_CT32; c.frame.fbw=10; c.zbuf={140,GS_PSM_Z24,false};
                bool preserveAlpha=false;
                if(states) {
                    const auto& old=original.state.context;
                    c.test=(old.test&0xfffull)|(old.test&0x70000ull); c.zbuf.zmask=old.zbuf.zmask;
                    // Constant NEVER alpha tests: implement the captured FB_ONLY and RGB_ONLY cases.
                    if((old.test&1)&&((old.test>>1)&7)==0) {
                        const auto fail=(old.test>>12)&3;
                        if(fail==1||fail==3) {
                            c.test&=~1ull; c.zbuf.zmask=true;
                            if(fail==3) { preserveAlpha=true; c.frame.fbmsk=0xff000000u; }
                        }
                    }
                }
                c.scissor.x0=std::min<uint16_t>(c.scissor.x0,w); c.scissor.x1=std::min<uint16_t>(c.scissor.x1,w-1);
                c.scissor.y0=std::min<uint16_t>(c.scissor.y0,h); c.scissor.y1=std::min<uint16_t>(c.scissor.y1,h-1);
                if(c.scissor.x0>c.scissor.x1||c.scissor.y0>c.scissor.y1) { oracle.Submit(original); if(original.state.context.frame.fbp!=target) ++generation; break; }
                tc3::rhi::RasterState rs; rs.textureOffset=textureOffset; rs.textureWidth=s.textureWidth; rs.textureHeight=s.textureHeight;
                rs.flags=uint32_t(s.prim.tme)|(uint32_t(s.linearFilter)<<1)|(uint32_t(s.prim.fst)<<2)|(uint32_t(c.tex0.tfx)<<3)|(uint32_t(c.tex0.tcc)<<5);
                rs.blend=blendMode; if(c.zbuf.zmask) rs.flags|=64; if(preserveAlpha) rs.flags|=128; rs.test=uint32_t(c.test); rs.clampLow=uint32_t(c.clamp); rs.clampHigh=uint32_t(c.clamp>>32); rs.fba=uint32_t(c.fba&1);
                tc3::rhi::Draw d{uint32_t(vertices.size()),3,c.scissor.x0,c.scissor.y0,uint32_t(c.scissor.x1-c.scissor.x0+1),uint32_t(c.scissor.y1-c.scissor.y0+1),rs};
                if(!draws.empty()&&draws.back().x==d.x&&draws.back().y==d.y&&draws.back().width==d.width&&draws.back().height==d.height&&std::memcmp(&draws.back().state,&rs,sizeof(rs))==0) draws.back().count+=3;
                else draws.push_back(d);
                const auto& flat=b.vertices[2];
                for(const auto& v:b.vertices) {
                    const auto& col=s.prim.iip?v:flat;
                    vertices.push_back({(v.x-float(c.xyoffset.ofx>>4))*2/w-1,(v.y-float(c.xyoffset.ofy>>4))*2/h-1,std::clamp(float(v.z)/16777215.0f,0.0f,1.0f),
                        s.prim.fst?float(v.u)/16:v.s,s.prim.fst?float(v.v)/16:v.t,v.q,float(col.r),float(col.g),float(col.b),float(col.a)});
                }
                items.push_back({b,textureOffset});
            }
            oracle.Submit(original); if(original.state.context.frame.fbp!=target) ++generation; break;
        }
        case 2: oracle.LoadClut(pod<GSTex0Reg>(p),pod<GSTexClutReg>(p,sizeof(GSTex0Reg))); ++generation; break;
        case 3: oracle.BeginTransfer(pod<GSTransferCommand>(p)); break;
        case 4: oracle.UploadImage(p.data(),uint32_t(p.size())); ++generation; break;
        case 5: oracle.Flush(); break;
        case 6: oracle.TextureFlush(); break;
        case 8: oracle.ClearFramebuffer(pod<GSContext>(p),pod<uint32_t>(p,sizeof(GSContext))); ++generation; break;
        case 9: { uint32_t v[6]; if(p.size()!=sizeof(v)) throw std::runtime_error("bad VRAM record"); std::memcpy(v,p.data(),sizeof(v)); oracle.WriteVram(v[0],v[1],v[2],v[3],v[4],v[5]); ++generation; break; }
        case 10: oracle.Reset(); ++generation; break;
        case 11: { std::vector<uint8_t> bytes(pod<uint32_t>(p)); oracle.ConsumeLocalToHostBytes(bytes.data(),uint32_t(bytes.size())); break; }
        default: throw std::runtime_error("unsupported record");
        }
    }
    const double prepMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-prepStart).count();
    std::vector<uint8_t> cpuVram(0x400000); GSCpuBackend cpu; cpu.Initialize(cpuVram.data(),uint32_t(cpuVram.size()));
    const auto start=std::chrono::steady_clock::now();
    for(int repeat=0;repeat<4;++repeat) { std::fill(cpuVram.begin(),cpuVram.end(),0); for(const auto& item:items) { cpu.ReplayTexture(item.batch.state.prim.tme?atlas.data()+item.offset:nullptr); cpu.Submit(item.batch); } }
    const double cpuMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()/4;
    std::vector<uint8_t> reference(size_t(w)*h*4); for(uint32_t y=0;y<h;++y) for(uint32_t x=0;x<w;++x) { const auto pixel=cpu.ReadVram(GS_PSM_CT32,target*32,10,x,y); std::memcpy(reference.data()+(size_t(y)*w+x)*4,&pixel,4); }
    auto gpu=tc3::rhi::testTriangles(w,h,vertices,draws,argv[3],32,true,atlas);
    std::vector<uint8_t> diff(reference.size()); uint64_t sum=0; uint32_t maxError=0,over2=0,over8=0,nearEdge=0; double maxEdgeDistance=0;
    for(size_t i=0;i<size_t(w)*h;++i) { uint32_t worst=0; for(int k=0;k<3;++k) { auto e=uint32_t(std::abs(int(reference[i*4+k])-int(gpu.rgba[i*4+k]))); sum+=e; worst=std::max(worst,e); diff[i*4+k]=uint8_t(std::min(255u,e*8)); } maxError=std::max(maxError,worst); over2+=(worst>2); over8+=(worst>8);
        if(worst>8) {
            const double px=double(i%w)+0.5, py=double(i/w)+0.5; double nearest=1e30;
            for(const auto& item:items) for(int j=0;j<3;++j) {
                const auto& c=item.batch.state.context; const auto& a=item.batch.vertices[j]; const auto& b=item.batch.vertices[(j+1)%3];
                const double ax=a.x-double(c.xyoffset.ofx>>4),ay=a.y-double(c.xyoffset.ofy>>4),dx=b.x-a.x,dy=b.y-a.y,length=dx*dx+dy*dy;
                if(length==0) continue;
                const double at=std::clamp(((px-ax)*dx+(py-ay)*dy)/length,0.0,1.0);
                nearest=std::min(nearest,std::hypot(px-ax-at*dx,py-ay-at*dy));
            }
            nearEdge+=(nearest<0.02); maxEdgeDistance=std::max(maxEdgeDistance,nearest);
        }
    }
    ppm(std::string(argv[2])+"_cpu.ppm",reference,w,h); ppm(std::string(argv[2])+"_gpu.ppm",gpu.rgba,w,h); ppm(std::string(argv[2])+"_diff_x8.ppm",diff,w,h);
    std::cout<<"capturedStateStage="<<states<<"\n"<<"blendStage="<<blending<<"\n"<<"device="<<gpu.device<<"\ntriangles="<<items.size()<<" draws="<<draws.size()<<" uniqueTextures="<<uniqueCount<<" textureBytes="<<atlas.size()*4
        <<"\nreferenceReplayDecodePrepMs="<<prepMs<<" cpuRasterMs="<<cpuMs<<" gpuRasterMs="<<gpu.gpuMs<<" hostAmortizedMs="<<gpu.hostMs
        <<"\nrgbMeanAbsoluteError="<<double(sum)/(w*h*3)<<" maxChannelError="<<maxError<<" pixelsOver2="<<over2<<" pixelsOver8="<<over8<<" totalPixels="<<w*h
        <<"\nlargeDifferencesNearTriangleEdges="<<nearEdge<<" maxDistanceToTriangleEdge="<<maxEdgeDistance<<"\nvalidationErrors="<<gpu.validationErrors<<'\n';
    return gpu.validationErrors?2:0;
} catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
