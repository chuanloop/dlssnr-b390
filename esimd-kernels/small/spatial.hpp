#pragma once
#include "small.hpp"
#include "spatial_deep.hpp"
#include "spatial_transitions.hpp"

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

template<int C>
void record_window(StageQueue& q,const Bindings& b,bool strip=false) {
    using namespace spatial_deep;
    auto* y=b.scratch;
    const unsigned rows=strip ? spatial_strip_rows(b.grid[0],b.grid[1],C) : b.grid[1];
    auto* t=y+(size_t(b.grid[0])*rows*64u*C)/2u;
    for(unsigned wy=0;wy<b.grid[1];wy+=rows){
        const unsigned cnt=std::min(rows,b.grid[1]-wy);
        dispatch_ffn<C>(q,b,y,wy,cnt);
        b.barrier();
        attention<C,false,false>(q,b,y,t,cnt);
        b.barrier();
        output<C,false,false>(q,b,y,t,b.w[4],b.slot[0]+b.pc[18],b.slot[3],wy,cnt);
        if(wy+cnt<b.grid[1]) b.barrier();
    }
}

inline void c32_downsample(StageQueue& q,Bindings b) {
    b.slot[9]=b.slot[6];
    b.w[5]=b.w[6];
    b.pc[28]=b.pc[20]; b.pc[29]=b.pc[21];
    b.pc[21]=b.pc[17]; b.pc[22]=b.pc[18];
    b.pc[26]=0;
    spatial_deep::pool_down<32>(q,b);
    b.barrier();
    spatial_deep::down_projection<32>(q,b);
}

inline bool record_spatial(StageQueue& q,unsigned o,const Bindings& b,bool strip=false) {
    using namespace spatial_deep;
    switch(o){
    case 2:
        record_small(q,o,b); b.barrier(); c32_downsample(q,b); break;
    case 4: dispatch_ffn<64>(q,b,b.slot[6]); break;
    case 5: attention<64,false,false>(q,b,b.slot[6],b.slot[7]); break;
    case 6: downsample<64>(q,b); break;
    case 7: case 88: record_window<128>(q,b,strip); break;
    case 8: dispatch_ffn<128>(q,b,b.slot[6]); break;
    case 9: case 86: attention<128,false,false>(q,b,b.slot[6],b.slot[7]); break;
    case 10: downsample<128>(q,b); break;
    case 11: case 14: case 80: dispatch_ffn<256>(q,b,b.slot[6]); break;
    case 12: case 15: case 78: case 81: attention<256,false,false>(q,b,b.slot[6],b.slot[7]); break;
    case 13: case 79: case 82: output<256,false,false>(q,b,b.slot[6],b.slot[7],b.w[4],b.slot[0]+b.pc[18],b.slot[3]); break;
    case 16: downsample<256>(q,b); break;
    case 75: up_blend<256>(q,b); break;
    case 76: dispatch_c3_middle<256,false>(q,b); break;
    case 77: contract<256,false>(q,b,b.slot[2],b.slot[5],b.w[2],b.slot[0]+b.pc[17],b.slot[6]); break;
    case 83: up_blend<128>(q,b); break;
    case 84: dispatch_c3_middle<128,true>(q,b); break;
    case 85: contract<128,false,true>(q,b,b.slot[2],b.slot[5],b.w[2],b.slot[0]+b.pc[17],b.slot[6]); break;
    case 87: output<128,false,false>(q,b,b.slot[6],b.slot[7],b.w[4],b.slot[0]+b.pc[18],b.slot[3]); break;
    case 89: up_blend<64>(q,b); break;
    default: return record_small(q,o,b);
    }
    return true;
}
