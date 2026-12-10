#pragma once

namespace small {

ESIMD_INLINE unsigned pixel(unsigned x,unsigned y,unsigned tiles_x) {
    return (y/4*tiles_x+x/4)*16+(y%4)*4+x%4;
}

ESIMD_INLINE simd<half,32> pool_pair(H128 x) {
    const auto top=x.select<16,1>(0).read()+x.select<16,1>(16).read();
    const auto bottom=x.select<16,1>(64).read()+x.select<16,1>(80).read();
    const auto next_top=x.select<16,1>(32).read()+x.select<16,1>(48).read();
    const auto next_bottom=x.select<16,1>(96).read()+x.select<16,1>(112).read();
    const simd<half,16> first=top+bottom,second=next_top+next_bottom;
    simd<half,32> out;
    out.select<16,1>(0)=first*half(0.25f);
    out.select<16,1>(16)=second*half(0.25f);
    return out;
}

ESIMD_INLINE void front_pool(half* out,unsigned tiles_x,Window corner,unsigned token,HalfPair value) {
    constexpr auto props=es::properties{es::alignment<32>,
        es::cache_hint_L1<es::cache_hint::uncached>,es::cache_hint_L2<es::cache_hint::write_back>};
    auto* dst=reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(out)+size_t(pixel(2*corner.x,2*corner.y+(token%16)/8,tiles_x))*32u);
    auto ul=pack_e4m3_u8(pool_pair(value.left));
    auto ur=pack_e4m3_u8(pool_pair(value.right));
    auto pl=ul.bit_cast_view<uint32_t>().read();
    auto pr=ur.bit_cast_view<uint32_t>().read();
    simd<uint32_t,16> buf;
    buf.select<4,1>(0)=pl.select<4,1>(0).read();
    buf.select<4,1>(4)=pr.select<4,1>(0).read();
    buf.select<4,1>(8)=pl.select<4,1>(4).read();
    buf.select<4,1>(12)=pr.select<4,1>(4).read();
    es::block_store<uint32_t,16>(dst,buf,props);
}

ESIMD_INLINE void downsample64(half* out,const half* w,Window win,int width,int height,
                               unsigned id,unsigned token,unsigned part,const HalfPair (&value)[2]){
    es::barrier();
    #pragma unroll
    for(unsigned i=0;i<2;++i){
        const unsigned row=token/32*8+token/16%2*2+i*4;
        auto l=quant_e4m3(pool_pair(value[i].left)),r=quant_e4m3(pool_pair(value[i].right));
        es::slm_block_store<unsigned,16>(kv_tile(part*panel,row,0)*2,l.bit_cast_view<unsigned>().read());
        es::slm_block_store<unsigned,16>(kv_tile(part*panel,row,16)*2,r.bit_cast_view<unsigned>().read());
    }
    es::barrier();
    F128 acc[2]={0,0};
    #pragma unroll
    for(unsigned k=0;k<64;k+=16){
        const auto b=load_weight_fp16<128>(w,id*16,k);
        #pragma unroll
        for(unsigned i=0;i<2;++i) acc[i]=dot(acc[i],load_kv(k/32*panel,8*i,k%32),b);
    }
    #pragma unroll
    for(unsigned i=0;i<2;++i){
        const int x=2*win.x,y=2*win.y+2*i;
        if(x>=0 && x+3<width && y>=0 && y+1<height)
            store_c_u8<128>(out,pixel(x,y,width/4),id*16,H128(acc[i]));
    }
}

ESIMD_INLINE H128 nearest_pair(simd<half,32> pair) {
    const auto left=pair.replicate_w<2,16>(0),right=pair.replicate_w<2,16>(16);
    H128 out;
    out.select<32,1>(0)=left;
    out.select<32,1>(32)=right;
    out.select<32,1>(64)=left;
    out.select<32,1>(96)=right;
    return out;
}

ESIMD_INLINE HalfPair gather_tail(const half* input,const half* skip,const half* gains,
                                 unsigned coarse_tiles,Window corner,int tile,unsigned token) {
    if (tile<0) return {H128(half(0)),H128(half(0))};
    constexpr auto aligned=es::properties{es::alignment<16>,
        es::cache_hint_L1<es::cache_hint::cached>,es::cache_hint_L2<es::cache_hint::cached>};
    const auto* coarse=reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(input)+size_t(pixel(corner.x*2,corner.y*2+(token%16)/8,coarse_tiles))*32u);
    auto scales=es::block_load<half,64>(gains,aligned);
    auto low_raw=es::block_load<uint32_t,16>(coarse,aligned);
    auto low=unpack_e4m3_u8(low_raw.bit_cast_view<uint8_t>().read());
    auto weighted=rounded_half(simd<half,64>(low*scales.replicate_w<2,32>(32)));

    simd<half,32> left,right;
    left.select<16,1>(0)=weighted.select<16,1>(0);
    left.select<16,1>(16)=weighted.select<16,1>(32);
    right.select<16,1>(0)=weighted.select<16,1>(16);
    right.select<16,1>(16)=weighted.select<16,1>(48);

    H128 s0,s1;
    load_c32_u8(skip,unsigned(tile)*16+(token&15u),s0,s1);
    const H128 hi0=rounded_half(H128(s0*scales.replicate_w<8,16>(0)));
    const H128 hi1=rounded_half(H128(s1*scales.replicate_w<8,16>(16)));
    return {nearest_pair(left)+hi0,nearest_pair(right)+hi1};
}

struct UpTile64 {
    HalfPair left, right;
};

ESIMD_INLINE UpTile64 up_project64(const half* input,const half* w,unsigned coarse_row,unsigned n) {
    F128 top0=0,bottom0=0,top1=0,bottom1=0;
    #pragma unroll 2
    for (unsigned k=0;k<128;k+=16) {
        const H256 wa=load_weight_fp16<64>(w,n,k),wb=load_weight_fp16<64>(w,n+16,k);
        const auto top=load_a_u8<128>(input,coarse_row,k),bottom=load_a_u8<128>(input,coarse_row+8,k);
        top0=dot(top0,top,wa);
        bottom0=dot(bottom0,bottom,wa);
        top1=dot(top1,top,wb);
        bottom1=dot(bottom1,bottom,wb);
    }
    return {{H128(top0),H128(bottom0)},{H128(top1),H128(bottom1)}};
}

ESIMD_INLINE H128 up_project32(const half* input,const half* w,unsigned row,unsigned n) {
    F128 out=0;
    #pragma unroll
    for (unsigned k=0;k<64;k+=16)
        out=dot(out,load_a_u8<64>(input,row,k),load_weight_fp16<32>(w,n,k));
    return H128(out);
}

// Supply the same logical 4x4 coarse window for shifted and unshifted
// C32 fusion. A shifted row can cross two physical 4x4 storage tiles.
ESIMD_INLINE H128 up_project32_shifted(const half* input,const half* w,int origin_x,int origin_y,
                                     int width,int height,unsigned row,unsigned n) {
    constexpr auto cached16=es::properties{es::alignment<16>,
        es::cache_hint_L1<es::cache_hint::cached>,es::cache_hint_L2<es::cache_hint::cached>};
    const auto* in_u8=reinterpret_cast<const uint8_t*>(input);
    F128 out=0;
    #pragma unroll 1
    for(unsigned k=0;k<64;k+=16) {
        H128 a(half(0));
        #pragma unroll
        for(unsigned i=0;i<8;++i){
            const int x=origin_x+int((row+i)%4),y=origin_y+int((row+i)/4);
            if(x>=0 && y>=0 && x<width && y<height){
                const unsigned at=((unsigned(y)/4)*(unsigned(width)/4)+unsigned(x)/4)*16
                                 +4*(unsigned(y)%4)+unsigned(x)%4;
                auto r=es::block_load<uint32_t,4>(reinterpret_cast<const uint32_t*>(in_u8+size_t(at)*64u+k),cached16);
                a.select<16,1>(16*i)=unpack_e4m3_u8(r.bit_cast_view<uint8_t>().read());
            }
        }
        out=dot(out,a,load_weight_fp16<32>(w,n,k));
    }
    return H128(out);
}

// Only two adjacent projected coarse pixels contribute to an M8 fine tile.
ESIMD_INLINE simd<half,32> coarse_pair(unsigned token,unsigned col) {
    const unsigned r=token/32*8+token%16/8*4+token/16%2*2;
    auto packed=es::slm_block_load<uint64_t,8>(kv_tile(0,r,col)*2);
    return packed.bit_cast_view<half>().read();
}

ESIMD_INLINE H128 up_blend_raw(simd<half,32> projection,H128 skip,simd<half,16> gain) {
    const auto side=rounded_half(H128(skip*gain.replicate_w<8,16>(0)));
    return H128(nearest_pair(projection)+side);
}

ESIMD_INLINE H128 up_blend(simd<half,32> projection,H128 skip,simd<half,16> gain) {
    return quant_e4m3(up_blend_raw(projection,skip,gain));
}

ESIMD_INLINE H128 skip_block64(const half* skip,int tile,unsigned token,unsigned col) {
    return tile<0 ? H128(half(0)) : load_a_u8<64>(skip,unsigned(tile)*16+(token&15u),col);
}

template<unsigned Start, unsigned I>
ESIMD_INLINE void store_up64_one(Window win,WindowGrid geom,const UpTile64& projected,
        const half* skip,simd<half,16> gain0,simd<half,16> gain1,half* out,unsigned n,
        int tile,HalfPair d) {
    if(tile>=0){
        constexpr unsigned t=Start+I*8,row=t%16/8*4+t/16%2*2;
        auto a=Start==0?projected.left.left:projected.left.right;
        auto b=Start==0?projected.right.left:projected.right.right;
        const unsigned m=unsigned(tile)*16+t%16;
        store_c_u8_pair<64>(out,m,n,
            up_blend_raw(a.template select<32,1>(row*16).read(),d.left,gain0),
            up_blend_raw(b.template select<32,1>(row*16).read(),d.right,gain1));
    }
}
template<unsigned Start>
ESIMD_INLINE void store_up64_window(Window win,WindowGrid geom,UpTile64 projected,
        const half* skip,simd<half,16> gain0,simd<half,16> gain1,half* out,unsigned n){
    // Two adjacent 4x4 tiles, each containing two M8 subtiles (explicitly unrolled to avoid private alloca in IGC 2026.2).
    const int t0=win.corner(Start+0).tile(geom), t1=win.corner(Start+8).tile(geom),
              t2=win.corner(Start+16).tile(geom), t3=win.corner(Start+24).tile(geom);
    const HalfPair d0={skip_block64(skip,t0,Start+0,n),skip_block64(skip,t0,Start+0,n+16)};
    const HalfPair d1={skip_block64(skip,t1,Start+8,n),skip_block64(skip,t1,Start+8,n+16)};
    const HalfPair d2={skip_block64(skip,t2,Start+16,n),skip_block64(skip,t2,Start+16,n+16)};
    const HalfPair d3={skip_block64(skip,t3,Start+24,n),skip_block64(skip,t3,Start+24,n+16)};
    store_up64_one<Start,0>(win,geom,projected,skip,gain0,gain1,out,n,t0,d0);
    store_up64_one<Start,1>(win,geom,projected,skip,gain0,gain1,out,n,t1,d1);
    store_up64_one<Start,2>(win,geom,projected,skip,gain0,gain1,out,n,t2,d2);
    store_up64_one<Start,3>(win,geom,projected,skip,gain0,gain1,out,n,t3,d3);
}

class UpsampleKernel64;
inline void upsample64(StageQueue& q,WindowGrid geom,unsigned gx,unsigned gy,unsigned coarse_width,
                       const half* input,const half* w,const half* skip,const half* gain,half* out) {
    q.parallel_for<UpsampleKernel64>(sycl::nd_range<3>{{gy,gx,2},{1,1,2}},small_grf,
      [=](sycl::nd_item<3> item) SYCL_ESIMD_KERNEL {
        const unsigned wx=item.get_group(1),wy=item.get_group(0);
        const unsigned n=item.get_local_linear_id()*32;
        const Window win{2*int(wx)+geom.shift_x,2*int(wy)+geom.shift_y};
        const unsigned coarse_row=(wy*coarse_width+wx)*16;
        const auto projected=up_project64(input,w,coarse_row,n);
        auto scale=es::block_load<half,32>(gain+n,raw_gain_hint);
        const simd<half,16> g0=scale.select<16,1>(0),g1=scale.select<16,1>(16);
        store_up64_window<0>(win,geom,projected,skip,g0,g1,out,n);
        store_up64_window<32>(win,geom,projected,skip,g0,g1,out,n);
    });
}

} // namespace small
