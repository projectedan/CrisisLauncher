// Compare triangle coverage and reversed depth from an actual GS capture.
// Diagnostic scope: first presented target, triangles only, solid grey, clear once,
// GEQUAL depth, no textures/blending/alpha/fog/sprites. Both backends receive that same workload.
#include "runtime/gs/gs_cpu_backend.h"
#include "../src/rhi/triangle_test.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>

template<class T> T pod(const std::vector<uint8_t>& p) {
    if(p.size()!=sizeof(T)) throw std::runtime_error("capture ABI mismatch");
    T v; std::memcpy(&v,p.data(),sizeof(v)); return v;
}
void ppm(const std::string& path,const std::vector<uint8_t>& rgba,uint32_t w,uint32_t h) {
    std::ofstream out(path,std::ios::binary); out<<"P6\n"<<w<<' '<<h<<"\n255\n";
    for(size_t i=0;i<size_t(w)*h*4;i+=4) out.write(reinterpret_cast<const char*>(rgba.data()+i),3);
    if(!out) throw std::runtime_error("cannot write "+path);
}
int main(int argc,char** argv) try {
    if(argc<4) { std::cerr<<"gs_vulkan_compare capture.bin output-prefix shader-directory [repetitions=32]\n"; return 1; }
    const uint32_t repetitions=argc>4?uint32_t(std::stoul(argv[4])):32;
    if(!repetitions||repetitions>256) throw std::runtime_error("repetitions must be 1..256");
    std::ifstream in(argv[1],std::ios::binary); char magic[8]; uint32_t header[6];
    in.read(magic,8); in.read(reinterpret_cast<char*>(header),24);
    if(!in||std::memcmp(magic,"TC3GSCAP",8)||header[0]!=1||header[1]!=sizeof(GSPrimitiveBatch)||header[5]!=0x400000) throw std::runtime_error("bad capture header");
    in.seekg(header[5],std::ios::cur); std::vector<GSPrimitiveBatch> recorded; uint32_t target=0;
    for(;;) {
        uint8_t type; uint32_t n; in.read(reinterpret_cast<char*>(&type),1); in.read(reinterpret_cast<char*>(&n),4);
        if(!in||n>64*1024*1024) throw std::runtime_error("missing first frame");
        std::vector<uint8_t> bytes(n); in.read(reinterpret_cast<char*>(bytes.data()),n); if(!in) throw std::runtime_error("short record");
        if(type==1) recorded.push_back(pod<GSPrimitiveBatch>(bytes));
        if(type==7) { if(n!=64) throw std::runtime_error("bad present"); uint64_t regs[8]; std::memcpy(regs,bytes.data(),64); target=uint32_t((regs[0]&1?regs[2]:regs[4])&511); break; }
    }
    constexpr uint32_t w=640,h=224; constexpr float zscale=16777215.0f;
    std::vector<GSPrimitiveBatch> batches; std::vector<tc3::rhi::Vertex> vertices; std::vector<tc3::rhi::Draw> draws;
    for(auto b:recorded) {
        if(b.state.context.frame.fbp!=target||b.vertexCount!=3||b.state.prim.type<GS_PRIM_TRIANGLE||b.state.prim.type>GS_PRIM_TRIFAN) continue;
        auto& c=b.state.context; c.frame.fbw=10; c.frame.psm=GS_PSM_CT32; c.frame.fbmsk=0; c.zbuf={140,GS_PSM_Z24,false}; c.test=0x50000; c.fba=0;
        c.scissor.x0=std::min<uint16_t>(c.scissor.x0,w); c.scissor.x1=std::min<uint16_t>(c.scissor.x1,w-1);
        c.scissor.y0=std::min<uint16_t>(c.scissor.y0,h); c.scissor.y1=std::min<uint16_t>(c.scissor.y1,h-1);
        if(c.scissor.x0>c.scissor.x1||c.scissor.y0>c.scissor.y1) continue;
        b.state.prim.tme=false; b.state.prim.abe=false; b.state.prim.fge=false; b.state.prim.iip=false; b.state.pabe=false;
        for(auto& v:b.vertices) { v.r=v.g=v.b=180; v.a=255; }
        batches.push_back(b);
        tc3::rhi::Draw d{uint32_t(vertices.size()),3,int32_t(c.scissor.x0),int32_t(c.scissor.y0),uint32_t(c.scissor.x1-c.scissor.x0+1),uint32_t(c.scissor.y1-c.scissor.y0+1)};
        if(!draws.empty()&&draws.back().x==d.x&&draws.back().y==d.y&&draws.back().width==d.width&&draws.back().height==d.height) draws.back().count+=3;
        else draws.push_back(d);
        for(const auto& v:b.vertices) vertices.push_back({(v.x-float(c.xyoffset.ofx>>4))*2/float(w)-1,(v.y-float(c.xyoffset.ofy>>4))*2/float(h)-1,std::clamp(float(v.z)/zscale,0.0f,1.0f)});
    }
    if(batches.empty()) throw std::runtime_error("no triangles");
    GSCpuBackend cpu; std::vector<uint8_t> vram(0x400000); cpu.Initialize(vram.data(),uint32_t(vram.size()));
    // Multiple complete passes measure steady CPU raster cost, independent of capture I/O and pixel export.
    const uint32_t cpuRepeats=std::min(repetitions,4u); const auto start=std::chrono::steady_clock::now();
    for(uint32_t i=0;i<cpuRepeats;++i) { std::fill(vram.begin(),vram.end(),0); for(const auto& b:batches) cpu.Submit(b); }
    const double cpuMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()/cpuRepeats;
    std::vector<uint8_t> reference(size_t(w)*h*4); std::vector<float> depths(size_t(w)*h);
    for(uint32_t y=0;y<h;++y) for(uint32_t x=0;x<w;++x) {
        const size_t p=size_t(y)*w+x; const auto color=cpu.ReadVram(GS_PSM_CT32,target*32,10,x,y); std::memcpy(reference.data()+p*4,&color,4);
        depths[p]=float(cpu.ReadVram(GS_PSM_Z24,140*32,10,x,y));
    }
    auto gpu=tc3::rhi::testTriangles(w,h,vertices,draws,argv[3],repetitions,true);
    ppm(std::string(argv[2])+"_cpu.ppm",reference,w,h); ppm(std::string(argv[2])+"_gpu.ppm",gpu.rgba,w,h);
    std::vector<uint8_t> diff(size_t(w)*h*4), cpuDepthImage(diff.size()), gpuDepthImage(diff.size());
    uint32_t coverage=0,cpuPixels=0,gpuPixels=0,depthBad=0,edgeBad=0; double maxDepth=0,sumDepth=0,sumGood=0,maxEdgeDistance=0; uint32_t common=0;
    const float depthMax=*std::max_element(depths.begin(),depths.end());
    for(size_t p=0;p<size_t(w)*h;++p) {
        bool a=reference[p*4]!=0,b=gpu.rgba[p*4]!=0; cpuPixels+=a;gpuPixels+=b;coverage+=(a!=b);
        if(a!=b) { diff[p*4]=255; diff[p*4+1]=a?0:160; }
        for(int k=0;k<3;++k) {
            cpuDepthImage[p*4+k]=uint8_t(std::sqrt(std::clamp(depths[p]/depthMax,0.0f,1.0f))*255);
            gpuDepthImage[p*4+k]=uint8_t(std::sqrt(std::clamp(gpu.depth[p]*zscale/depthMax,0.0f,1.0f))*255);
        }
        if(a&&b) {
            double e=std::fabs(depths[p]-double(gpu.depth[p])*zscale); sumDepth+=e; maxDepth=std::max(maxDepth,e); depthBad+=(e>2); ++common;
            if(e<=2) sumGood+=e;
            else {
                diff[p*4]=255; diff[p*4+1]=255;
                const float px=float(p%w)+0.5f, py=float(p/w)+0.5f; double nearest=1e30;
                for(const auto& batch:batches) for(int j=0;j<3;++j) {
                    const auto& c=batch.state.context; const auto& v0=batch.vertices[j]; const auto& v1=batch.vertices[(j+1)%3];
                    const double ax=v0.x-float(c.xyoffset.ofx>>4),ay=v0.y-float(c.xyoffset.ofy>>4),bx=v1.x-float(c.xyoffset.ofx>>4),by=v1.y-float(c.xyoffset.ofy>>4);
                    const double dx=bx-ax,dy=by-ay, l=dx*dx+dy*dy;
                    if(l==0) continue;
                    const double t=std::clamp(((px-ax)*dx+(py-ay)*dy)/l,0.0,1.0);
                    nearest=std::min(nearest,std::hypot(px-ax-t*dx,py-ay-t*dy));
                }
                edgeBad+=(nearest<0.02); maxEdgeDistance=std::max(maxEdgeDistance,nearest);
            }
        }
    }
    ppm(std::string(argv[2])+"_coverage_diff.ppm",diff,w,h);
    ppm(std::string(argv[2])+"_cpu_depth.ppm",cpuDepthImage,w,h);
    ppm(std::string(argv[2])+"_gpu_depth.ppm",gpuDepthImage,w,h);
    std::cout<<"device="<<gpu.device<<"\ntriangles="<<batches.size()<<" hardwareDraws="<<draws.size()<<" target="<<target<<" size="<<w<<'x'<<h
        <<"\ncpuRasterMs="<<cpuMs<<" gpuRasterMs="<<gpu.gpuMs<<" hostEncodeSubmitReadbackMsPerRepeat="<<gpu.hostMs
        <<"\ncpuCovered="<<cpuPixels<<" gpuCovered="<<gpuPixels<<" coverageMismatch="<<coverage<<" of "<<w*h
        <<"\ndepthMeanErrorGuestUnits="<<(common?sumDepth/common:0)<<" depthMaxErrorGuestUnits="<<maxDepth<<" depthPixelsOver2="<<depthBad
        <<"\ndepthPixelsWithin2="<<(common-depthBad)<<" meanErrorWithin2="<<(common>depthBad?sumGood/(common-depthBad):0)<<" outliersNearTriangleEdge="<<edgeBad<<" maxOutlierDistanceToEdgePixels="<<maxEdgeDistance
        <<"\nvalidationErrors="<<gpu.validationErrors<<'\n';
    return gpu.validationErrors?2:0;
} catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
