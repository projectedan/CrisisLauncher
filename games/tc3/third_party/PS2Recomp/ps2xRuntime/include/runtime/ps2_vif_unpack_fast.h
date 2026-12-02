// [tc3-recomp] Command-specialised VIF1 unpack, preserving the local scalar model.
// Deliberately limited to non-fill cycles and STMOD 0/3. No borrowed upstream code.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
namespace tc3vif {
template<unsigned Vn,unsigned Vl,bool Zero>
inline uint32_t component(const uint8_t* p,unsigned c) {
    if constexpr(Vl==0) {uint32_t v;std::memcpy(&v,p+4*c,4);return v;}
    else if constexpr(Vl==1) {uint16_t v;std::memcpy(&v,p+2*c,2);return Zero?v:uint32_t(int32_t(int16_t(v)));}
    else return Zero?p[c]:uint32_t(int32_t(int8_t(p[c])));
}
template<unsigned Vn,unsigned Vl,bool Zero,bool Masked>
inline void unpack(uint8_t* vu,const uint8_t* src,unsigned count,unsigned dest,unsigned cl,unsigned wl,
                   uint32_t mask,const uint32_t* row,const uint32_t* col) {
    constexpr unsigned bytes=Vl==3?2:(Vn+1)*(4>>Vl);
    if constexpr(!Masked && Vn==3 && Vl==0) {
        if(cl==wl && dest+count<=1024) {std::memcpy(vu+dest*16,src,count*16);return;}
    }
    // [tc2-recomp] Only the cycles this command can reach are set up (cycle < wl): Time Crisis II unpacks with
    // wl = 1, a handful of vectors at a time, 40,000 masked commands a chain, and the tables for the three
    // cycles it never reaches (and clearing all four) cost more than the vectors.
    uint32_t raw[4][4],rows[4][4],cols[4][4],keep[4][4];
    if constexpr(Masked) for(unsigned cy=0;cy<std::min(wl,4u);++cy)for(unsigned f=0;f<4;++f) {
        const unsigned selection=(mask>>((cy*4+f)*2))&3;
        raw[cy][f]=selection==0?~0u:0;
        rows[cy][f]=selection==1?row[f]:0;
        cols[cy][f]=selection==2?col[cy]:0;
        keep[cy][f]=selection==3?~0u:0;
    }
    unsigned cycle=0;
    for(unsigned i=0;i<count;++i,src+=bytes) {
        uint32_t old[4],value[4];
        std::memcpy(old,vu+dest*16,16);
        if constexpr(Vl==3) {
            uint16_t p;std::memcpy(&p,src,2);
            value[0]=p&31;value[1]=(p>>5)&31;value[2]=(p>>10)&31;value[3]=(p>>15)&1;
        } else if constexpr(Vn==0) {
            const auto v=component<Vn,Vl,Zero>(src,0);for(unsigned f=0;f<4;++f)value[f]=v;
        } else {
            for(unsigned f=0;f<4;++f) {
                if(f<=Vn)value[f]=component<Vn,Vl,Zero>(src,f);
                else value[f]=old[f]; // TC3 reference preserves ZW for V2 and W for V3.
            }
        }
        if constexpr(Masked) {
            const unsigned cy=std::min(cycle,3u);
            for(unsigned f=0;f<4;++f)value[f]=(value[f]&raw[cy][f])|rows[cy][f]|cols[cy][f]|(old[f]&keep[cy][f]);
        }
        std::memcpy(vu+dest*16,value,16);
        dest=(dest+1)&1023;
        if(++cycle==wl) {cycle=0;dest=(dest+cl-wl)&1023;}
    }
}
template<unsigned Vn,unsigned Vl>
inline void select(uint8_t* vu,const uint8_t* src,unsigned count,unsigned dest,unsigned cl,unsigned wl,
                   bool zero,bool masked,uint32_t mask,const uint32_t* row,const uint32_t* col) {
    if(masked && mask) {
        if(zero)unpack<Vn,Vl,true,true>(vu,src,count,dest,cl,wl,mask,row,col);
        else unpack<Vn,Vl,false,true>(vu,src,count,dest,cl,wl,mask,row,col);
    } else {
        if(zero)unpack<Vn,Vl,true,false>(vu,src,count,dest,cl,wl,mask,row,col);
        else unpack<Vn,Vl,false,false>(vu,src,count,dest,cl,wl,mask,row,col);
    }
}
inline bool tryUnpack(uint8_t* vu,const uint8_t* src,unsigned count,unsigned dest,unsigned cl,unsigned wl,
                      unsigned vn,unsigned vl,unsigned mode,bool zero,bool masked,uint32_t mask,
                      const uint32_t* row,const uint32_t* col) {
    if(!vu||!src||!count||count>256||dest>=1024||!wl||cl<wl||cl>255||wl>255||
       (mode!=0&&mode!=3)||vn>3||vl>3||(vl==3&&vn!=3))return false;
    switch(vn*4+vl) {
#define TC3_UNPACK_CASE(N,L) case N*4+L:select<N,L>(vu,src,count,dest,cl,wl,zero,masked,mask,row,col);return true;
        TC3_UNPACK_CASE(0,0) TC3_UNPACK_CASE(0,1) TC3_UNPACK_CASE(0,2)
        TC3_UNPACK_CASE(1,0) TC3_UNPACK_CASE(1,1) TC3_UNPACK_CASE(1,2)
        TC3_UNPACK_CASE(2,0) TC3_UNPACK_CASE(2,1) TC3_UNPACK_CASE(2,2)
        TC3_UNPACK_CASE(3,0) TC3_UNPACK_CASE(3,1) TC3_UNPACK_CASE(3,2) TC3_UNPACK_CASE(3,3)
#undef TC3_UNPACK_CASE
    }
    return false;
}
}
