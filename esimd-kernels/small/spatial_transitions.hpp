#pragma once

namespace spatial_deep {

ESIMD_INLINE unsigned token_row(unsigned x,unsigned y,unsigned width) {
    return ((y/4)*(width/4)+x/4)*16+4*(y%4)+x%4;
}

template<int C> class UpBlend;
template<int C>
void up_blend(StageQueue& q,const Bindings& b) {
    constexpr int K=2*C;
    const auto g=geometry(b);
    const unsigned low_width=b.pc[26];
    const auto* x=b.slot[11];
    const auto* skip=b.slot[9]+b.pc[18];
    const auto* scale=b.slot[8]+b.pc[22];
    const auto* w=b.w[6];
    auto* dst=b.slot[10];
    q.parallel_for<UpBlend<C>>(spatial_range(b,C/32,2),small_grf,
      [=](sycl::nd_item<3> it) SYCL_ESIMD_KERNEL {
        const unsigned n=it.get_group(2)*32,m=it.get_local_id(2)*32;
        const H128 gain_l=es::block_load<half,16>(scale+n,raw_gain_hint).replicate_w<8,16>(0);
        const H128 gain_r=es::block_load<half,16>(scale+n+16,raw_gain_hint).replicate_w<8,16>(0);
        int row[4];unsigned left[4],right[4];
        DenseTile<4> acc;
        #pragma unroll
        for(unsigned i=0;i<4;++i){ acc.left[i]=0; acc.right[i]=0; }
        const unsigned wx=g.one_window?g.sx:it.get_group(1),wy=g.one_window?g.sy:it.get_group(0);
        #pragma unroll
        for(unsigned i=0;i<4;++i){
            const unsigned token=m+8*i;
            row[i]=image_row(g,it,token);
            const unsigned xx=2*(2*int(wx)+g.dx+int(token/16%2));
            const unsigned yy=2*(2*int(wy)+g.dy+int(token/32))+token/8%2;
            // Invalid corners use a valid, discarded source. No out-of-range speculative reads.
            left[i]=row[i]>=0?token_row(xx,yy,low_width):0;
            right[i]=row[i]>=0?token_row(xx+1,yy,low_width):0;
        }
        if(row[0]<0 && row[2]<0) return;
        constexpr auto cached16=es::properties{es::alignment<16>,
            es::cache_hint_L1<es::cache_hint::cached>,es::cache_hint_L2<es::cache_hint::cached>};
        for(unsigned k=0;k<K;k+=16){
            prefetch_columns<C>(w,n,(k+32)&(K-1));
            const auto wt=weight_pair_fp16<C>(w,n,k);
            #pragma unroll
            for(unsigned i=0;i<4;++i){
                simd<half,32> a,b;
                if constexpr(C<128){
                    const auto* px=reinterpret_cast<const uint8_t*>(x);
                    auto ra=es::block_load<uint32_t,4>(reinterpret_cast<const uint32_t*>(px+size_t(left[i])*K+k),cached16);
                    auto rb=es::block_load<uint32_t,4>(reinterpret_cast<const uint32_t*>(px+size_t(right[i])*K+k),cached16);
                    a=unpack_e4m3_u8(ra.bit_cast_view<uint8_t>().read()).replicate_w<2,16>(0);
                    b=unpack_e4m3_u8(rb.bit_cast_view<uint8_t>().read()).replicate_w<2,16>(0);
                }else{
                    a=es::block_load<half,16>(x+left[i]*K+k,cached_scale).replicate_w<2,16>(0);
                    b=es::block_load<half,16>(x+right[i]*K+k,cached_scale).replicate_w<2,16>(0);
                }
                H128 tile;
                tile.template select<32,1>(0)=a;
                tile.template select<32,1>(32)=b;
                tile.template select<32,1>(64)=a;
                tile.template select<32,1>(96)=b;
                acc.left[i]=dot(acc.left[i],tile,wt.left);
                acc.right[i]=dot(acc.right[i],tile,wt.right);
            }
        }
        #pragma unroll
        for(unsigned i=0;i<4;++i) if(row[i]>=0){
            if constexpr(C<256){
                const H128 res_l=rounded_half(H128(load_a_u8<C>(skip,row[i],n)*gain_l));
                const H128 res_r=rounded_half(H128(load_a_u8<C>(skip,row[i],n+16)*gain_r));
                store_c_u8_pair<C>(dst,row[i],n,H128(H128(acc.left[i])+res_l),H128(H128(acc.right[i])+res_r));
            }else{
                const H128 res_l=rounded_half(H128(load_a<C>(skip,row[i],n)*gain_l));
                const H128 res_r=rounded_half(H128(load_a<C>(skip,row[i],n+16)*gain_r));
                store_c<C>(dst,row[i],n,quant_e4m3(H128(H128(acc.left[i])+res_l)));
                store_c<C>(dst,row[i],n+16,quant_e4m3(H128(H128(acc.right[i])+res_r)));
            }
        }
    });
}

template<int C> class PoolDown;
template<int C>
void pool_down(StageQueue& q,const Bindings& b) {
    const unsigned width=b.pc[21], height=b.pc[22];
    const unsigned valid_width=b.pc[28], valid_height=b.pc[29];
    const unsigned source_width=unsigned(b.pc[0])*4;
    const auto* src=b.slot[3];
    auto* means=b.scratch;
    constexpr auto cached16=es::properties{es::alignment<16>,
        es::cache_hint_L1<es::cache_hint::cached>,es::cache_hint_L2<es::cache_hint::cached>};
    q.parallel_for<PoolDown<C>>(sycl::nd_range<3>{{height/4,width/4,2*C/16},{1,1,2}},small_grf,
      [=](sycl::nd_item<3> it) SYCL_ESIMD_KERNEL {
        const unsigned tx=it.get_group(1),ty=it.get_group(0),n=it.get_group(2)*16;
        const unsigned sub=it.get_local_id(2)*8,first=(ty*(width/4)+tx)*16+sub;
        H128 result(0);
        #pragma unroll
        for (int i=0;i<8;++i) {
            const unsigned x=tx*4+(i%4),y=ty*4+(sub+i)/4;
            if (x>=valid_width || y>=valid_height) continue;
            const unsigned sx=x*2,sy=y*2;
            const unsigned at=token_row(sx,sy,source_width)*C+n;
            simd<half,16> top,bottom;
            if constexpr(C<256){
                const auto* su=reinterpret_cast<const uint8_t*>(src)+at;
                auto r0=es::block_load<uint32_t,4>(reinterpret_cast<const uint32_t*>(su),cached16);
                auto r1=es::block_load<uint32_t,4>(reinterpret_cast<const uint32_t*>(su+C),cached16);
                auto r2=es::block_load<uint32_t,4>(reinterpret_cast<const uint32_t*>(su+4*C),cached16);
                auto r3=es::block_load<uint32_t,4>(reinterpret_cast<const uint32_t*>(su+5*C),cached16);
                top=unpack_e4m3_u8(r0.bit_cast_view<uint8_t>().read())+unpack_e4m3_u8(r1.bit_cast_view<uint8_t>().read());
                bottom=unpack_e4m3_u8(r2.bit_cast_view<uint8_t>().read())+unpack_e4m3_u8(r3.bit_cast_view<uint8_t>().read());
            }else{
                const auto a=es::block_load<half,16>(src+at,cached_scale);
                const auto c=es::block_load<half,16>(src+at+4*C,cached_scale);
                top=a+es::block_load<half,16>(src+at+C,cached_scale);
                bottom=c+es::block_load<half,16>(src+at+5*C,cached_scale);
            }
            const simd<half,16> sum=top+bottom;
            result.template select<16,1>(16*i)=quant_e4m3(simd<half,16>(sum*half(0.25f)));
        }
        store_c<C>(means,first,n,result);
    });
}

template<int C> class DownProjection;
template<int C>
void down_projection(StageQueue& q,const Bindings& b) {
    constexpr int N=2*C;
    const auto* means=b.scratch;
    const auto* w=b.w[5];
    auto* dst=b.slot[9]+b.pc[26];
    const unsigned rows=unsigned(b.pc[21])*unsigned(b.pc[22]);
    q.parallel_for<DownProjection<C>>(sycl::nd_range<2>{{aligned_items(rows,32,1),unsigned(N/32)},{1,2}},small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        const unsigned row=it.get_global_id(0)*32,n=it.get_global_id(1)*32;
        DenseTile<4> acc;
        #pragma unroll
        for (int i=0;i<4;++i) { acc.left[i]=0; acc.right[i]=0; }
        #pragma unroll 2
        for (unsigned k=0;k<C;k+=16) {
            prefetch_columns<N>(w,n,(k+32)&(C-1));
            const auto wt=weight_pair_fp16<N>(w,n,k);
            #pragma unroll
            for (int i=0;i<4;i+=2) {
                H256 pair=es::load_2d<half,16,16>(means+clamp_rows(row+8*i,rows-16)*C,C*2-1,15,C*2-1,k,0,cached);
                const H128 top=pair.select<128,1>(0),bot=pair.select<128,1>(128);
                acc.left[i]=dot(acc.left[i],top,wt.left);
                acc.right[i]=dot(acc.right[i],top,wt.right);
                acc.left[i+1]=dot(acc.left[i+1],bot,wt.left);
                acc.right[i+1]=dot(acc.right[i+1],bot,wt.right);
            }
        }
        #pragma unroll
        for (int i=0;i<4;++i)
            if(row+8*i<rows){
                if constexpr(N<256) store_c_u8_pair<N>(dst,row+8*i,n,H128(acc.left[i]),H128(acc.right[i]));
                else {
                    store_c<N>(dst,row+8*i,n,quant_e4m3(H128(acc.left[i])));
                    store_c<N>(dst,row+8*i,n+16,quant_e4m3(H128(acc.right[i])));
                }
            }
    });
}

template<int C>
void downsample(StageQueue& q,const Bindings& b) {
    output<C,false,false>(q,b,b.slot[6],b.slot[7],b.w[4],b.slot[0]+b.pc[18],b.slot[3]);
    b.barrier();
    pool_down<C>(q,b);
    b.barrier();
    down_projection<C>(q,b);
}

} // namespace spatial_deep
