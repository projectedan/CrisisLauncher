#include "../src/gs/gs_packet_backend.h"
#include "runtime/gs/gs_cpu_backend.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <set>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>
using namespace tc3::rhi;using namespace tc3::gs;
struct Record {uint8_t type;std::vector<uint8_t> bytes;};
template<class T>T pod(const std::vector<uint8_t>& p,size_t at=0){if(at+sizeof(T)>p.size()) throw std::runtime_error("short GS record");T value;std::memcpy(&value,p.data()+at,sizeof(T));return value;}
#include "gs_runtime_replay.inl"
int main(int argc,char**argv) try {
    if(argc==3&&std::string(argv[1])=="--raster720") {
        GsRuntimeConfig config;config.width=64;config.height=32;config.framebufferBanks=2;
        config.renderWidth=1280;config.renderHeight=720;config.shaderDirectory=argv[2];
        config.initialPixels.resize(64*32*2+128*128);
        for(size_t i=64*32;i<64*32*2;++i) config.initialPixels[i][0]=0x00112233;
        GsFrameBuilder builder(64,32,2);GsTestPrimitive p{};p.kind=0;p.maxX=63;p.maxY=31;
        p.vertices[1].position[0]=64;p.vertices[2].position[1]=32;p.inverseArea=1.0f/2048;p.winding=1;
        for(auto& v:p.vertices) {v.rgba[0]=255;v.rgba[3]=128;}
        p.state.reserved[1]=1;p.state.test=1u<<17;p.state.zmask=1;p.state.colclamp=1;
        builder.appendMain(p);GsFramePacket packet;builder.finish(packet);GsRuntimeSession session(std::move(config));
        GsAcceptedFrame receipt;while(session.trySubmit(packet,{},0,receipt,true,1)==GsSubmitStatus::Busy) std::this_thread::yield();
        std::vector<GsTestPixel> pixels;while(!session.readDiagnostic(receipt.serial,pixels)) {std::array<GsRetiredFrame,3> done;session.retire(done);std::this_thread::yield();}
        if(pixels.size()!=1280*720) throw std::runtime_error("720p diagnostic size");
        int counts[2]{};for(int row=0;row<2;++row) for(int x=0;x<1280;++x) if((pixels[(100+row)*1280+x][0]&0xffffff)==255) ++counts[row];
        for(int row=0;row<2;++row) if(std::abs(counts[row]-int(1280*(1-(100+row+0.5)/720.0)))>2) throw std::runtime_error("720p triangle coverage");
        if(counts[0]==counts[1]||pixels.back()[0]!=0x00112233||session.validationErrors()) throw std::runtime_error("720p raster/retention/bank regression");
        std::cout<<"raster1280x720=pass subNativePixelTriangleCoverage=pass retainedInitialBank=pass validationErrors=0 rows="<<counts[0]<<","<<counts[1]<<"\n";return 0;
    }
    if(argc==3&&(std::string(argv[1])=="--bank441"||std::string(argv[1])=="--boot-clear"||std::string(argv[1])=="--upload-rows"||std::string(argv[1])=="--lines"||std::string(argv[1])=="--shadow-triangle")) {
        PacketProfile profile;profile.width=640;profile.height=224;
        const bool bank441=std::string(argv[1])=="--bank441";
        if(bank441) {GSFrameReg f{};f.fbp=441;f.fbw=10;profile.banks.push_back(f);}
        for(uint32_t base:{0u,70u}) {GSFrameReg f{};f.fbp=base;f.fbw=10;profile.banks.push_back(f);}
        GSZbufReg z{};z.zbp=bank441?140:280;z.psm=GS_PSM_Z24;profile.depths.push_back(z);
        std::vector<uint8_t> memory(0x400000,0x7f);PacketBackend adapter(profile);adapter.Initialize(memory.data(),uint32_t(memory.size()));
        auto config=adapter.RuntimeConfig(argv[2]);GSPrimitiveBatch b{};b.vertexCount=2;b.state.prim.type=GS_PRIM_SPRITE;
        auto& c=b.state.context;c.frame.fbw=16;c.frame.psm=GS_PSM_CT32;c.zbuf.zmask=1;c.test=196608;c.scissor.x1=1023;c.scissor.y1=1023;
        b.vertices[1].x=1024;b.vertices[1].y=1024;
        adapter.Submit(b);std::vector<uint8_t> mirror;adapter.SnapshotVram(mirror);
        if(std::any_of(mirror.begin(),mirror.end(),[](auto v){return v!=0;})) throw std::runtime_error("boot clear mirror mismatch");
        GSCpuBackend reference;reference.Initialize(memory.data(),uint32_t(memory.size()));reference.Submit(b);
        std::vector<uint8_t> expected;reference.SnapshotVram(expected);if(expected!=mirror) throw std::runtime_error("boot clear CPU addressing mismatch");
        if(bank441) {
            auto draw=b;draw.state.context.frame.fbp=441;draw.state.context.frame.fbw=10;
            draw.state.context.test=200705;draw.state.context.zbuf.zbp=140;draw.state.context.zbuf.psm=GS_PSM_Z24;draw.state.context.zbuf.zmask=0;
            draw.state.context.scissor.x1=639;draw.state.context.scissor.y1=223;
            draw.vertices[0].x=64;draw.vertices[0].y=32;draw.vertices[1].x=128;draw.vertices[1].y=96;
            draw.vertices[1].r=231;draw.vertices[1].g=77;draw.vertices[1].a=128;draw.vertices[1].z=12345;
            adapter.Submit(draw);reference.Submit(draw);
            draw.state.context.frame.fbp=442;draw.state.context.frame.fbw=4;
            for(uint32_t y=0;y<16;++y) for(uint32_t x=0;x<16;++x) {
                const uint32_t color=0x80000000u|(x*13)|((y*11)<<8)|(((x+y)*7)<<16);
                adapter.WriteVram(GS_PSM_CT32,300*32,1,x,y,color);reference.WriteVram(GS_PSM_CT32,300*32,1,x,y,color);
            }
            draw.state.prim.tme=true;draw.state.prim.fst=true;draw.state.context.tex0.tbp0=300*32;draw.state.context.tex0.tbw=1;
            draw.state.context.tex0.tfx=1;draw.state.context.tex0.tcc=1;draw.state.textureWidth=draw.state.textureHeight=16;
            draw.state.context.scissor.x1=draw.state.context.scissor.y1=255;
            draw.vertices[0].x=-0.5f;draw.vertices[0].y=-0.5f;draw.vertices[1].x=255.5f;draw.vertices[1].y=255.5f;
            draw.vertices[1].u=draw.vertices[1].v=256;
            draw.vertices[1].r=37;draw.vertices[1].g=119;draw.vertices[1].b=213;
            adapter.Submit(draw);reference.Submit(draw);
        }
        const bool upload=std::string(argv[1])=="--upload-rows";
        if(upload) {
            GSTransferCommand t{};t.direction=0;t.bitbltbuf.dbw=10;t.bitbltbuf.dpsm=GS_PSM_CT32;t.trxreg.rrw=512;t.trxreg.rrh=224;
            std::vector<uint32_t> image(512*224);for(uint32_t i=0;i<image.size();++i) image[i]=0x80000000u|i;
            adapter.BeginTransfer(t);reference.BeginTransfer(t);adapter.UploadImage(reinterpret_cast<const uint8_t*>(image.data()),uint32_t(image.size()*4));reference.UploadImage(reinterpret_cast<const uint8_t*>(image.data()),uint32_t(image.size()*4));
        }
        const bool lines=std::string(argv[1])=="--lines";
        if(lines) for(uint32_t i=0;i<16;++i) {
            GSPrimitiveBatch line=b;line.state.prim.type=i&1?GS_PRIM_LINE:GS_PRIM_LINESTRIP;line.state.prim.iip=i&2;line.state.context.frame.fbw=10;line.state.context.scissor.x1=639;line.state.context.scissor.y1=223;
            auto& a=line.vertices[0];auto& z=line.vertices[1];a.x=float((i&4)?300:10);a.y=float((i&8)?180:20);z.x=float((i&4)?10:300);z.y=float((i&8)?20:180);
            a.r=20;a.g=40;a.b=60;a.a=128;z.r=240;z.g=160;z.b=80;z.a=255;
            adapter.Submit(line);reference.Submit(line);
        }
        const bool shadowTriangle=std::string(argv[1])=="--shadow-triangle";
        if(shadowTriangle) {
            GSPrimitiveBatch triangle{};triangle.vertexCount=3;triangle.state.prim.type=GS_PRIM_TRISTRIP;triangle.state.colclamp=1;
            auto& c=triangle.state.context;c.frame.fbp=210;c.frame.fbw=2;c.zbuf.zmask=1;c.test=200717;c.scissor.x1=127;c.scissor.y1=127;
            const float xs[]={8,116,24},ys[]={8,14,116};for(uint32_t i=0;i<3;++i) {auto& v=triangle.vertices[i];v.x=xs[i];v.y=ys[i];v.r=70;v.g=110;v.b=180;v.a=128;}
            adapter.Submit(triangle);reference.Submit(triangle);
            GSPrimitiveBatch sample{};sample.vertexCount=2;sample.state.prim.type=GS_PRIM_SPRITE;sample.state.prim.tme=true;sample.state.prim.fst=true;sample.state.colclamp=1;
            auto& c2=sample.state.context;c2.frame.fbw=10;c2.zbuf.zmask=1;c2.test=196608;c2.scissor.x1=639;c2.scissor.y1=223;c2.tex0.tbp0=6720;c2.tex0.tbw=2;c2.tex0.tfx=1;c2.tex0.tcc=1;
            sample.state.textureWidth=128;sample.state.textureHeight=128;sample.vertices[1].x=128;sample.vertices[1].y=128;sample.vertices[1].u=2048;sample.vertices[1].v=2048;
            adapter.Submit(sample);reference.Submit(sample);
        }
        std::vector<GsFramePacket> packets(1);adapter.Finish(packets[0]);auto result=testRuntimeSession(std::move(config),packets,adapter.Atlas(),4);
        for(uint32_t y=0;y<224;++y) for(uint32_t x=0;x<640;++x) {
            const auto& pixel=result.pixels[y*640+x];if(pixel[0]!=reference.ReadVram(GS_PSM_CT32,bank441?441*32:0,10,x,y)) throw std::runtime_error("retained GPU colour mismatch");
            for(uint32_t layer=1;layer<5;++layer) if(pixel[layer]) throw std::runtime_error("retained GPU depth mismatch");
        }
        if(upload&&packets[0].primitives.size()>230) throw std::runtime_error("upload not batched by row");
        if(result.validationErrors) throw std::runtime_error("boot clear validation errors");
        std::cout<<(bank441?"fieldFramebuffer441AlphaFailFBOnlyCPUReference=pass ":shadowTriangle?"shadowTriangleGPUWriteSampleCPUReference=pass ":lines?"untexturedLinesCPUReference=pass ":upload?"uploadRowsCPUReference=pass boundedCommands=pass ":"bootClearCPUAddressing=pass ")<<"retainedGPUColourDepth=pass validationErrors=0\n";return 0;
    }
    if(argc<5) throw std::runtime_error("gs_backend_adapter_compare capture frame shaders output-prefix");
    std::ifstream in(argv[1],std::ios::binary);char magic[8];uint32_t header[6];in.read(magic,8);in.read(reinterpret_cast<char*>(header),24);
    if(!in||std::memcmp(magic,"TC3GSCAP",8)||header[0]!=1||header[1]!=sizeof(GSPrimitiveBatch)||header[5]!=0x400000) throw std::runtime_error("capture layout");
    std::vector<uint8_t> initial(header[5]);in.read(reinterpret_cast<char*>(initial.data()),initial.size());std::vector<Record> records;uint32_t frame=0,lastBegin=0;const uint32_t selected=std::stoul(argv[2]);uint64_t present[8]{};
    for(;;){uint8_t type;uint32_t n;in.read(reinterpret_cast<char*>(&type),1);in.read(reinterpret_cast<char*>(&n),4);if(!in||n>64000000) throw std::runtime_error("missing capture frame");
        Record r{type,std::vector<uint8_t>(n)};in.read(reinterpret_cast<char*>(r.bytes.data()),n);if(!in) throw std::runtime_error("short capture");records.push_back(std::move(r));
        if(type==7) {if(frame==selected){std::memcpy(present,records.back().bytes.data(),sizeof(present));break;}++frame;lastBegin=records.size();}}
    std::map<uint32_t,uint32_t> counts;for(uint32_t i=lastBegin;i<records.size();++i) if(records[i].type==1) ++counts[pod<GSPrimitiveBatch>(records[i].bytes).state.context.frame.fbp];
    const uint32_t target=std::max_element(counts.begin(),counts.end(),[](auto a,auto b){return a.second<b.second;})->first;
    const auto display=present[(present[0]&1)?3:5];PacketProfile profile;profile.width=uint32_t(((display>>32)&4095)+1)/uint32_t(((display>>23)&15)+1);profile.height=((display>>44)&2047)+1;
    std::map<uint32_t,GSFrameReg> banks;std::map<std::pair<uint32_t,uint32_t>,GSZbufReg> depths;
    for(const auto& r:records) if(r.type==1) {const auto b=pod<GSPrimitiveBatch>(r.bytes);const auto& c=b.state.context;
        if(c.frame.fbp==210) profile.shadowStride=c.frame.fbw;
        else {banks.emplace(c.frame.fbp,c.frame);depths.emplace(std::make_pair(c.zbuf.zbp,uint32_t(c.zbuf.psm)),c.zbuf);}}
    profile.banks.push_back(banks.at(target));for(auto [fbp,f]:banks) if(fbp!=target) profile.banks.push_back(f);for(auto [key,z]:depths) profile.depths.push_back(z);
    PacketBackend adapter(profile);GSRasterBackend& backend=adapter;backend.Initialize(initial.data(),uint32_t(initial.size()));auto config=adapter.RuntimeConfig(argv[3]);
    std::vector<GsFramePacket> packets;const auto start=std::chrono::steady_clock::now();
    for(const auto& r:records){const auto& p=r.bytes;switch(r.type){
    case 1:backend.Submit(pod<GSPrimitiveBatch>(p));break;
    case 2:backend.LoadClut(pod<GSTex0Reg>(p),pod<GSTexClutReg>(p,sizeof(GSTex0Reg)));break;
    case 3:backend.BeginTransfer(pod<GSTransferCommand>(p));break;
    case 4:backend.UploadImage(p.data(),uint32_t(p.size()));break;
    case 5:backend.Flush();break;case 6:backend.TextureFlush();break;
    case 7:{GSPresentationRequest request{};const auto values=pod<std::array<uint64_t,8>>(p);request.pmode=values[0];request.smode2=values[1];request.dispfb1=values[2];request.display1=values[3];request.dispfb2=values[4];request.display2=values[5];request.bgcolor=values[6];request.vsyncTick=values[7];backend.Present(request);packets.emplace_back();adapter.Finish(packets.back());break;}
    case 8:backend.ClearFramebuffer(pod<GSContext>(p),pod<uint32_t>(p,sizeof(GSContext)));break;
    case 9:{const auto v=pod<std::array<uint32_t,6>>(p);backend.WriteVram(v[0],v[1],v[2],v[3],v[4],v[5]);break;}
    case 10:backend.Reset();break;
    case 11:{std::vector<uint8_t> bytes(pod<uint32_t>(p));backend.ConsumeLocalToHostBytes(bytes.data(),uint32_t(bytes.size()));break;}
    default:throw std::runtime_error("unsupported backend record");}
        if(adapter.NeedsDrain()){packets.emplace_back();adapter.Finish(packets.back());}
    }
    if(const char* directory=std::getenv("TC3_GS_DUMP_TEXTURES")) {
        std::filesystem::create_directories(directory);auto bytes=initial;GSCpuBackend decoder;decoder.Initialize(bytes.data(),uint32_t(bytes.size()));std::set<uint32_t> dumped;
        for(const auto& record:records) {const auto& data=record.bytes;
            if(record.type==2) decoder.LoadClut(pod<GSTex0Reg>(data),pod<GSTexClutReg>(data,sizeof(GSTex0Reg)));
            if(record.type==3) decoder.BeginTransfer(pod<GSTransferCommand>(data));
            if(record.type==4) decoder.UploadImage(data.data(),uint32_t(data.size()));
            if(record.type==1) {const auto b=pod<GSPrimitiveBatch>(data);const auto& t=b.state.context.tex0;if(b.state.prim.tme&&dumped.insert(t.tbp0).second) {
                std::vector<uint32_t> rgba;decoder.DecodeTextureSnapshot(b.state,rgba);std::ofstream out(std::string(directory)+"/tex_"+std::to_string(t.tbp0)+".ppm",std::ios::binary);
                out<<"P6\n"<<b.state.textureWidth<<' '<<b.state.textureHeight<<"\n255\n";for(auto pixel:rgba) out.write(reinterpret_cast<const char*>(&pixel),3);
            }}
        }
    }
    std::cout<<"adapterFrames="<<packets.size()<<" sourceMs="<<std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()<<'\n';
    if(const char* mode=std::getenv("TC3_GS_DIAGNOSTIC")) {
        const std::string diagnostic=mode;uint32_t altered=0;
        for(auto& packet:packets) for(auto& p:packet.primitives) if(p.kind==0) {
            if(diagnostic=="no-texture") p.state.flags&=~1u;
            if(diagnostic=="no-depth"||diagnostic=="geometry") p.state.test=(p.state.test&~(3u<<17))|(1u<<17);
            if(diagnostic=="no-alpha"||diagnostic=="geometry") {p.state.test&=~(1u|0x4000u);p.state.flags&=~16u;}
            if(diagnostic=="geometry") {p.state.flags&=~(1u|64u);for(auto& v:p.vertices) {v.rgba[0]=220;v.rgba[1]=180;v.rgba[2]=100;v.rgba[3]=128;}}
            ++altered;
        }
        std::cout<<"diagnostic="<<diagnostic<<" triangles="<<altered<<'\n';
    }
    auto result=testRuntimeSession(std::move(config),packets,adapter.Atlas(),4);std::vector<uint32_t> rgba(result.pixels.size());for(size_t i=0;i<rgba.size();++i) rgba[i]=result.pixels[i][0];
    std::ofstream output(std::string(argv[4])+"_gpu.rgba",std::ios::binary);output.write(reinterpret_cast<const char*>(rgba.data()),rgba.size()*4);if(!output) throw std::runtime_error("write image");
    std::cout<<"accepted="<<result.streamAccepted<<" atlasBytes="<<result.streamAtlasBytes<<" validationErrors="<<result.validationErrors<<'\n';return result.validationErrors?2:0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
