from pathlib import Path
import re
source=Path('generated/ee/FUN_001c9040_0x1c9040.cpp').read_text()
blocks=re.findall(r'^    (\{ uint32_t addr = 0x11004000u.*)$',source,re.M)
assert len(blocks)==4
code=r'''
#include <immintrin.h>
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
struct Context {unsigned vi[16]{};__m128 vu0_vf[32]{};} state; Context* ctx=&state;
std::array<unsigned char,4096> vu;
__m128i read(unsigned address){if(address<0x11004000u||address>=0x11005000u)throw std::runtime_error("store escaped VU0");__m128i v;memcpy(&v,vu.data()+address-0x11004000u,16);return v;}
void write(unsigned address,__m128i v){if(address<0x11004000u||address>=0x11005000u)throw std::runtime_error("store escaped VU0");memcpy(vu.data()+address-0x11004000u,&v,16);}
#define READ128(a) read(a)
#define WRITE128(a,v) write(a,v)
void run(){
'''+ '\n'.join(blocks)+r'''
}
int main(){try{for(unsigned start:{0u,255u,65535u}){vu.fill(0x5a);for(unsigned i=1;i<=5;++i){ctx->vi[i]=17+i;ctx->vu0_vf[i]=_mm_setr_ps(float(i*10+1),float(i*10+2),float(i*10+3),float(i*10+4));}ctx->vi[5]=start;run();
for(unsigned i=0;i<4;++i){if(_mm_movemask_epi8(_mm_cmpeq_epi8(read(0x11004000u+((start+i)&255)*16),_mm_castps_si128(ctx->vu0_vf[i+1])))!=65535)throw std::runtime_error("wrong vector or address");if(ctx->vi[i+1]!=18+i)throw std::runtime_error("wrong VI incremented");}
if(ctx->vi[5]!=((start+4)&65535))throw std::runtime_error("VI16 increment mismatch");}
std::cout<<"actualGeneratedVSQI sourceRegisters=pass VU0Addressing=pass addressWrap=pass VI16Wrap=pass\n";return 0;}catch(const std::exception&e){std::cerr<<e.what();return 1;}}
'''
Path('logs/vsqi_generated_test.cpp').write_text(code)
