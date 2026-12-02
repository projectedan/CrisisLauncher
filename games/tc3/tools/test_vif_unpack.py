"""Build a game-free differential test using the unchanged generic VIF1 loop as oracle.
Run generated C++ with tools/test_vif_unpack.bat. No disc or captured data required.
"""
from pathlib import Path
root=Path(__file__).resolve().parents[1]
s=(root/'third_party/PS2Recomp/ps2xRuntime/src/lib/ps2_vif1_interpreter.cpp').read_text()
s=s[s.index('void PS2Memory::processVIF1Data(const'):]
start=s.index('                uint32_t srcIndex = 0u;')
end=s.index('                if(checkFast)',start)
oracle=s[start:end].replace('m_vu1Data','vu').replace('vif1_regs.','regs.').replace('PS2_VU1_DATA_SIZE','16384u')
head=r'''
#include "runtime/ps2_vif_unpack_fast.h"
#include <array>
#include <cstdio>
#include <stdexcept>
struct Regs {uint32_t mode,mask,row[4],col[4];};
static void reference(uint8_t* vu,const uint8_t* srcBase,unsigned writeVectorCount,unsigned vuAddr,
                      unsigned cl,unsigned wl,unsigned vn,unsigned vl,bool zeroExtend,bool maskEnable,Regs& regs) {
    const unsigned components=vn+1,bits=vl==0?32:vl==1?16:vl==2?8:vn==3?4:16;
    const unsigned bytesPerVector=(vl==3&&vn==3)?2:(components*bits+7)/8;
    const unsigned sourceVectorCount=writeVectorCount;
'''
tail=r'''
}
int main() {
    std::array<uint8_t,16384> a,b;std::array<uint8_t,4100> source;
    uint32_t seed=0x4f125ab7;auto random=[&] {seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;return seed;};
    unsigned tested=0;
    for(unsigned trial=0;trial<50000;++trial) {
        for(unsigned i=0;i<a.size();i+=4) {auto n=random();std::memcpy(a.data()+i,&n,4);}
        b=a;for(unsigned i=0;i<source.size();i+=4){auto n=random();std::memcpy(source.data()+i,&n,4);}
        const unsigned counts[]={1,2,3,4,15,16,255,256};const unsigned dests[]={0,1,1022,1023};
        const unsigned cycles[][2]={{1,1},{3,1},{4,3},{255,1},{255,255},{8,4},{7,4},{4,1}};
        unsigned vn=random()%4,vl=random()%4;if(vl==3)vn=3;
        const auto count=counts[random()%8],dest=dests[random()%4],c=random()%8;
        const auto cl=cycles[c][0],wl=cycles[c][1];const bool zero=random()&1,masked=random()&1;
        Regs regs{random()&1?0u:3u,random(),{random(),random(),random(),random()},{random(),random(),random(),random()}};
        if(trial%7==0)regs.mask=0;if(trial%11==0)regs.mask=~0u;
        const Regs saved=regs;const auto* src=source.data()+random()%4;
        reference(a.data(),src,count,dest,cl,wl,vn,vl,zero,masked,regs);
        if(!tc3vif::tryUnpack(b.data(),src,count,dest,cl,wl,vn,vl,saved.mode,zero,masked,saved.mask,saved.row,saved.col)
           ||a!=b||std::memcmp(&regs,&saved,sizeof(regs))) {
            std::fprintf(stderr,"FAIL trial=%u vn=%u vl=%u cl=%u wl=%u mask=%08x\n",trial,vn,vl,cl,wl,saved.mask);return 1;
        }
        ++tested;
    }
    // Unsupported paths must reject before touching any byte.
    a=b;uint32_t row[4]{},col[4]{};
    for(unsigned mode:{1u,2u})if(tc3vif::tryUnpack(b.data(),source.data(),256,1023,1,1,3,0,mode,false,false,0,row,col)||a!=b)return 2;
    if(tc3vif::tryUnpack(b.data(),source.data(),256,1023,1,4,3,0,0,false,false,0,row,col)||a!=b)return 3;
    if(tc3vif::tryUnpack(b.data(),source.data(),256,1023,1,1,2,3,0,false,false,0,row,col)||a!=b)return 4;
    std::printf("%u random/boundary VIF unpack cases matched original scalar loop; fallback guards passed\n",tested);
}
'''
output=root/'out/vulkan_test/vif_unpack_differential.cpp'
output.write_text(head+oracle+tail)
print(output)
