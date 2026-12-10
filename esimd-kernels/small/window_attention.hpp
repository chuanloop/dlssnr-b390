#pragma once

namespace window_attention {
ESIMD_INLINE simd<half,64> probability_pairs(H128 p) {
    auto rows=p.bit_cast_view<half,8,16>();
    return rows.select<8,1,8,1>(0,0).read()+rows.select<8,1,8,1>(0,8).read();
}

struct AttentionTile { H128 left,right; };

template<bool PairedColumns=false>
ESIMD_INLINE void store_key_panel(unsigned base,unsigned row,unsigned col,H128 top,H128 bottom) {
    simd<unsigned,128> packed;
    if constexpr(PairedColumns){
        auto a=top.bit_cast_view<uint64_t>().read(),b=bottom.bit_cast_view<uint64_t>().read();
        #pragma unroll
        for(unsigned pair=0;pair<4;++pair){
            simd<uint64_t,16> both;
            both.select<8,1>(0)=a.select<8,4>(pair);
            both.select<8,1>(8)=b.select<8,4>(pair);
            auto words=both.bit_cast_view<unsigned>();
            packed.select<16,1>(pair*32)=words.select<16,2>(0);
            packed.select<16,1>(pair*32+16)=words.select<16,2>(1);
        }
    }else{
        auto a=top.bit_cast_view<unsigned>().read(),b=bottom.bit_cast_view<unsigned>().read();
        #pragma unroll
        for(unsigned i=0;i<8;++i){
            packed.select<8,1>(i*16)=a.select<8,8>(i);
            packed.select<8,1>(i*16+8)=b.select<8,8>(i);
        }
    }
    es::slm_block_store<uint64_t,64>(kv_tile(base,row,col)*2,packed.bit_cast_view<uint64_t>().read());
}

ESIMD_INLINE H128 pack_value_rows(H128 value) {
    H128 packed;
    #pragma unroll
    for (unsigned i=0;i<4;++i) {
        packed.select<16,2>(i*32)=value.select<16,1>(i*32);
        packed.select<16,2>(i*32+1)=value.select<16,1>(i*32+16);
    }
    return packed;
}

ESIMD_INLINE H256 load_panel(unsigned base,unsigned row,unsigned col) {
    auto packed=es::slm_block_load<uint64_t,64>(kv_tile(base,row,col)*2);
    return packed.bit_cast_view<half>().read();
}

ESIMD_INLINE AttentionTile attend_local(unsigned m,H128 q0,H128 q1,const float* bias,
                                        unsigned key_base,unsigned value_base) {
    H128 p[4];
    #pragma unroll
    for (unsigned i=0;i<4;++i) {
        const unsigned k=i*16;
        const F128 raw=dot(dot(F128(0),q0,load_panel(key_base,k,0)),q1,load_panel(key_base,k,16));
        const F128 mask=es::load_2d<float,16,8>(bias,255,63,255,k,m,cached);
        p[i]=attention_exp<false>(H128(raw+mask));
    }
    auto part=probability_pairs(p[0]);
    part+=probability_pairs(p[1]);
    part+=probability_pairs(p[2]);
    part+=probability_pairs(p[3]);
    const simd<half,8> even=(part.select<8,8>(0)+part.select<8,8>(2))+
                             (part.select<8,8>(4)+part.select<8,8>(6));
    const simd<half,8> odd=(part.select<8,8>(1)+part.select<8,8>(3))+
                            (part.select<8,8>(5)+part.select<8,8>(7));
    const simd<half,8> sum=even+odd;
    simd<half,8> inv=es::inv(es::max(simd<float,8>(sum),simd<float,8>(6.103515625e-05f)));
    const H128 inv_rows=broadcast_rows(inv);
    F128 left(0),right(0);
    #pragma unroll
    for (unsigned i=0;i<4;++i) {
        const H128 a=quant_e4m3(H128(p[i]*inv_rows));
        left=dot(left,a,load_panel(value_base,i*16,0));
        right=dot(right,a,load_panel(value_base,i*16,16));
    }
    return {quant_e4m3(H128(left)),quant_e4m3(H128(right))};
}

}
