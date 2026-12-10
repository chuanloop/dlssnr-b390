#pragma once
#include "spatial_deep.hpp"
#include "spatial_transitions.hpp"
#include "small.hpp"

template<int C>
inline void dispatch_ffn(StageQueue& q,const Bindings& b,half* y,unsigned wy_base=0,unsigned wy_count=0) {
    if(b.swin_mode) spatial_deep::ffn<C,false,true>(q,b,y,wy_base,wy_count);
    else spatial_deep::ffn<C,false,false>(q,b,y,wy_base,wy_count);
}

template<int C,bool TiledMid>
inline void dispatch_c3_middle(StageQueue& q,const Bindings& b) {
    if(b.swin_mode) spatial_deep::c3_middle<C,TiledMid,true>(q,b);
    else spatial_deep::c3_middle<C,TiledMid,false>(q,b);
}

inline bool record_spatial(StageQueue& q,unsigned ordinal,const Bindings& b,bool strip=false) {
    using namespace spatial_deep;
    if ((ordinal>=9 && ordinal<=13) || (ordinal>=178 && ordinal<=182)) {
        auto* y=b.scratch;
        const unsigned rows=strip ? spatial_strip_rows(b.grid[0],b.grid[1],128) : b.grid[1];
        auto* t=y+(size_t(b.grid[0])*rows*64u*128u)/2u;
        for(unsigned wy=0;wy<b.grid[1];wy+=rows){
            const unsigned cnt=std::min(rows,b.grid[1]-wy);
            dispatch_ffn<128>(q,b,y,wy,cnt);
            b.barrier();
            attention<128,false,false>(q,b,y,t,cnt);
            b.barrier();
            output<128,false,false>(q,b,y,t,b.w[4],b.slot[0]+b.pc[18],b.slot[3],wy,cnt);
            if(wy+cnt<b.grid[1]) b.barrier();
        }
    } else if (ordinal==14) {
        dispatch_ffn<128>(q,b,b.slot[6]);
    } else if (ordinal==15 || ordinal==176) {
        attention<128,false,false>(q,b,b.slot[6],b.slot[7]);
    } else if (ordinal==16) {
        downsample<128>(q,b);
    } else if ((ordinal>=17 && ordinal<=38 && (ordinal-17)%3==0) ||
               (ordinal>=152 && ordinal<=170 && (ordinal-152)%3==0)) {
        dispatch_ffn<256>(q,b,b.slot[6]);
    } else if (ordinal==39 || ordinal==150 || (ordinal>=18 && ordinal<=36 && (ordinal-18)%3==0) ||
               (ordinal>=153 && ordinal<=171 && (ordinal-153)%3==0)) {
        attention<256,false,false>(q,b,b.slot[6],b.slot[7]);
    } else if (ordinal==151 || (ordinal>=19 && ordinal<=37 && (ordinal-19)%3==0) ||
               (ordinal>=154 && ordinal<=172 && (ordinal-154)%3==0)) {
        output<256,false,false>(q,b,b.slot[6],b.slot[7],
                              b.w[4],b.slot[0]+b.pc[18],b.slot[3]);
    } else if (ordinal==40) {
        downsample<256>(q,b);
    } else if (ordinal==147) {
        up_blend<256>(q,b);
    } else if (ordinal==148) {
        dispatch_c3_middle<256,false>(q,b);
    } else if (ordinal==149) {
        contract<256,false>(q,b,b.slot[2],b.slot[5],b.w[2],b.slot[0]+b.pc[17],b.slot[6]);
    } else if (ordinal==173) {
        up_blend<128>(q,b);
    } else if (ordinal==174) {
        dispatch_c3_middle<128,true>(q,b);
    } else if (ordinal==175) {
        contract<128,false,true>(q,b,b.slot[2],b.slot[5],b.w[2],b.slot[0]+b.pc[17],b.slot[6]);
    } else if (ordinal==177) {
        output<128,false,false>(q,b,b.slot[6],b.slot[7],
                                b.w[4],b.slot[0]+b.pc[18],b.slot[3]);
    } else {
        return record_small(q,ordinal,b);
    }
    return true;
}
