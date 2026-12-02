// Compare actual hardware blend quantization against GS signed integer (Cs-Cd)*As/128+Cd.
#include "../src/rhi/triangle_test.h"
#include <algorithm>
#include <cmath>
#include <iostream>
int main(int argc,char** argv) try {
    if(argc!=2) return 1;
    using namespace tc3::rhi; std::vector<Vertex> vertices; std::vector<Draw> draws;
    auto quad=[&](float x,float y,float w,float h,float z,float r,float a) {
        const float xy[6][2]={{x,y},{x+w,y},{x,y+h},{x+w,y},{x+w,y+h},{x,y+h}};
        for(auto& p:xy) vertices.push_back({p[0]/8-1,p[1]/8-1,z,0,0,1,r,r,r,a});
    };
    quad(0,0,16,16,0.2f,100,128); draws.push_back({0,6,0,0,16,16});
    for(int y=0;y<16;++y) for(int x=0;x<16;++x) quad(float(x),float(y),1,1,0.4f,float(x*17),float(y*8));
    Draw overlay{6,uint32_t(vertices.size()-6),0,0,16,16}; overlay.state.blend=1; draws.push_back(overlay);
    auto gpu=testTriangles(16,16,vertices,draws,argv[1],1,true);
    int maxError=0,roundUp=0,exact=0; double signedSum=0;
    for(int y=0;y<16;++y) for(int x=0;x<16;++x) {
        const int expected=int(std::floor(double((x*17-100)*(y*8))/128))+100;
        const int error=int(gpu.rgba[(y*16+x)*4])-expected;
        maxError=std::max(maxError,std::abs(error)); signedSum+=error; roundUp+=(error==1); exact+=(error==0);
    }
    std::cout<<"GS integer blend vs Vulkan, 256 colour/alpha cases: exact="<<exact<<" roundedUpOne="<<roundUp<<" maxError="<<maxError<<" signedMean="<<signedSum/256<<" validationErrors="<<gpu.validationErrors<<'\n';
    return maxError>1||gpu.validationErrors?2:0;
} catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
