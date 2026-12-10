#pragma once

#include "image_boundary.hpp"

namespace endpoint_tensor {

namespace tile=pixels::tile;

constexpr bool live_tail_tile(int tx,int ty,int w,int h) {
    return tx>=0 && tx<((w+3)/4) && ty>=0 && ty<((h+3)/4);
}
constexpr bool empty_tail_window(int x,int y,int w,int h) {
    return x>=((w+3)/4) || y>=((h+3)/4) || x+1<0 || y+1<0;
}
template<unsigned C>
ESIMD_INLINE tile::F channel(F128 first,F128 second) {
    tile::F out;
    out.select<8,1>(0)=first.select<8,16>(C).read();
    out.select<8,1>(8)=second.select<8,16>(C).read();
    return out;
}

ESIMD_INLINE void front_input(const PixelIO* io,int tx,int ty,const half* w,small::HalfPair (&x)[2],int slm_base=-1) {
    auto features=tile::features(*io,tx,ty,slm_base);
    const H256 wl=load_weight_fp16<32>(w,0,0),wr=load_weight_fp16<32>(w,16,0);
    #pragma unroll
    for(unsigned i=0;i<2;++i){
        const H128 a=features.select<128,1>(128*i);
        x[i]={H128(dot(F128(0),a,wl)),H128(dot(F128(0),a,wr))};
    }
}

ESIMD_INLINE void tail_output(const PixelIO* io,int tx,int ty,const half* w,const small::HalfPair (&value)[2],int slm_base=-1) {
    const H256 a=load_weight_fp16<16>(w,0,0),b=load_weight_fp16<16>(w,0,16);
    const auto top=dot(dot(F128(0),value[0].left,a),value[0].right,b);
    const auto bot=dot(dot(F128(0),value[1].left,a),value[1].right,b);
    tile::post(*io,tx,ty,{channel<0>(top,bot),channel<1>(top,bot),channel<2>(top,bot),channel<3>(top,bot)},slm_base);
}
} // namespace endpoint_tensor
