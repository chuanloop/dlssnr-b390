#pragma once

template<int Rows> class SplitL0;
template<int Rows>
void split_l0(StageQueue& q, const half* x, const half* w0, const half* w1,
              const half* w2, half* f,unsigned split_rows) {
    static_assert(Rows == 8 || Rows == 16);
    constexpr int Blocks = Rows / 8;
    q.parallel_for<SplitL0<Rows>>(sycl::nd_range<1>{aligned_items(split_rows, Rows, 1) * 8, 8}, small_grf,
      [=](sycl::nd_item<1> it) SYCL_ESIMD_KERNEL {
        const unsigned tile = it.get_global_linear_id();
        const unsigned m = tile / 8 * Rows, n = tile % 8 * 64;
        if (m >= split_rows) return;
        H128 input[Blocks][4];
        {
            F128 projected[Blocks][4];
            #pragma unroll
            for (int i = 0; i < Blocks; ++i)
                #pragma unroll
                for (int j = 0; j < 4; ++j) projected[i][j] = 0;
            #pragma unroll 2
            for (unsigned k = 0; k < 512; k += 16) {
                #pragma unroll
                for (int j = 0; j < 4; ++j)
                    prefetch_weight_fp16<512>(w0,n+16*j,(k+32)&511);
                if constexpr (Blocks == 2) {
                    auto a = es::load_2d<half,16,16>(x+clamp_rows(m,split_rows-16)*512,512*2-1,15,512*2-1,k,0,cached);
                    const H128 a0 = a.template select<128,1>(0).read();
                    const H128 a1 = a.template select<128,1>(128).read();
                    #pragma unroll
                    for(unsigned j=0;j<4;++j){
                        const H256 wt=load_weight_fp16<512>(w0,n+16*j,k);
                        projected[0][j]=dot(projected[0][j],a0,wt);
                        projected[1][j]=dot(projected[1][j],a1,wt);
                    }
                } else {
                    H256 weights[4];
                    #pragma unroll
                    for(unsigned j=0;j<4;++j) weights[j]=load_weight_fp16<512>(w0,n+16*j,k);
                    const H128 a=load_a<512>(x,m,k);
                    #pragma unroll
                    for(unsigned j=0;j<4;++j) projected[0][j]=dot(projected[0][j],a,weights[j]);
                }
            }
            #pragma unroll
            for (int i = 0; i < Blocks; ++i)
                #pragma unroll
                for (int j = 0; j < 4; ++j) input[i][j] = quant_e4m3(H128(projected[i][j]));
        }
        F128 result[Blocks][4];
        #pragma unroll
        for (int i = 0; i < Blocks; ++i)
            #pragma unroll
            for (int j = 0; j < 4; ++j) result[i][j] = 0;
        if constexpr (Blocks == 2) {
            #pragma unroll 1
            for (unsigned k=0;k<256;k+=16){
                F128 z0=0,z1=0;
                #pragma unroll
                for(unsigned j=0;j<4;++j){
                    prefetch_weight_fp16<2048>(w1,4*n+((k+16)&255),16*j);
                    const H256 wt=load_weight_fp16<2048>(w1,4*n+k,16*j);
                    z0=dot(z0,input[0][j],wt);
                    z1=dot(z1,input[1][j],wt);
                }
                const H128 act0=quant_e4m3(cubic(H128(z0))),act1=quant_e4m3(cubic(H128(z1)));
                #pragma unroll
                for(unsigned j=0;j<4;++j){
                    prefetch_weight_fp16<512>(w2,n+16*j,(k+16)&255);
                    const H256 wt=load_weight_fp16<512>(w2,n+16*j,k);
                    result[0][j]=dot(result[0][j],act0,wt);
                    result[1][j]=dot(result[1][j],act1,wt);
                }
            }
        } else {
            for (unsigned k=0;k<256;k+=32){
                H256 el[4],eh[4];
                #pragma unroll
                for(unsigned j=0;j<4;++j){
                    el[j]=load_weight_fp16<2048>(w1,4*n+k,16*j);
                    eh[j]=load_weight_fp16<2048>(w1,4*n+k+16,16*j);
                }
                F128 z_lo=0,z_hi=0;
                #pragma unroll
                for(unsigned j=0;j<4;++j){
                    z_lo=dot(z_lo,input[0][j],el[j]);
                    z_hi=dot(z_hi,input[0][j],eh[j]);
                    prefetch_weight_fp16<2048>(w1,4*n+((k+32)&255),16*j);
                    prefetch_weight_fp16<512>(w2,n+16*j,(k+32)&255);
                    prefetch_weight_fp16<2048>(w1,4*n+((k+48)&255),16*j);
                    prefetch_weight_fp16<512>(w2,n+16*j,(k+48)&255);
                }
                const H128 act_lo=quant_e4m3(cubic(H128(z_lo))),act_hi=quant_e4m3(cubic(H128(z_hi)));
                #pragma unroll
                for(unsigned j=0;j<4;++j) result[0][j]=dot(result[0][j],act_lo,load_weight_fp16<512>(w2,n+16*j,k));
                #pragma unroll
                for(unsigned j=0;j<4;++j) result[0][j]=dot(result[0][j],act_hi,load_weight_fp16<512>(w2,n+16*j,k+16));
            }
        }
        #pragma unroll
        for (int i = 0; i < Blocks; ++i) {
            if (m+8*i>=split_rows) continue;
            #pragma unroll
            for (int j = 0; j < 4; ++j)
                store_c<512>(f,m+8*i,n+16*j,quant_e4m3(H128(result[i][j])));
        }
    });
}

