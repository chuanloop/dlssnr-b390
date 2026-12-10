#pragma once
#include <sycl/ext/intel/experimental/esimd/memory.hpp>

namespace small {

struct WindowGrid {
    int tiles_x, tiles_y, shift_x, shift_y;
};

struct Window {
    int x, y;
    ESIMD_INLINE Window corner(unsigned token) const {
        return {x+int(token/16%2),y+int(token/32)};
    }
    ESIMD_INLINE int tile(WindowGrid geom) const {
        return x<0 || y<0 || x>=geom.tiles_x || y>=geom.tiles_y ? -1 : y*geom.tiles_x+x;
    }
};

template<int C,class Properties=decltype(cached)> ESIMD_INLINE H128 input_block(const half* base,int tile,unsigned token,unsigned col,Properties props=cached) {
    return tile<0 ? H128(half(0)) : load_a<C>(base,unsigned(tile)*16+(token&15u),col,props);
}

// SLM offsets are in half words. A 4 KiB panel holds 64x32 words
// blocked as 16x16 tiles; two panels form each C64 plane.
constexpr unsigned panel=64*32, plane=2*panel;

struct HalfPair {
    H128 left, right;
};

struct FloatPair {
    F128 left, right;
};

ESIMD_INLINE F128 seed(H128 x,const half* gain) {
    const H128 weighted=x*es::block_load<half,16>(gain,raw_gain_hint).replicate_w<8,16>(0);
    return F128(weighted);
}

ESIMD_INLINE void store_pair(unsigned base,unsigned token,HalfPair a) {
    store_kv(base,token,0,a.left);
    store_kv(base,token,16,a.right);
}

ESIMD_INLINE HalfPair load_pair(unsigned base,unsigned token) {
    return {load_kv(base,token,0),load_kv(base,token,16)};
}

template<int C> ESIMD_INLINE void normalize(H128& left,H128& right,unsigned kind,half scale) {
    if (kind==2) return;
    H128 left_square=left*left, right_square=right*right;
    simd<Word,128> lane(0,1);
    simd<Word,128> aa=left_square.bit_cast_view<Word>().read() & Word(0x7fff);
    simd<Word,128> bb=right_square.bit_cast_view<Word>().read() & Word(0x7fff);
    H128 square=aa.bit_cast_view<half>().read()+bb.bit_cast_view<half>().read();
    if constexpr (C==32) square.merge(ee::fma(right,right,left_square),lane%16==15);
    auto matrix=square.bit_cast_view<half,8,16>();
    simd<half,64> s8=matrix.select<8,1,8,1>(0,0).read()+matrix.select<8,1,8,1>(0,8).read();
    auto r8=s8.template bit_cast_view<half,8,8>();
    simd<half,32> s4=r8.template select<8,1,4,1>(0,0).read()+r8.template select<8,1,4,1>(0,4).read();
    auto r4=s4.template bit_cast_view<half,8,4>();
    simd<half,16> s2=r4.template select<8,1,2,1>(0,0).read()+r4.template select<8,1,2,1>(0,2).read();
    const simd<half,8> s=s2.template select<8,2>(0).read()+s2.template select<8,2>(1).read();
    simd<half,8> inv=es::rsqrt(es::max(simd<float,8>(s),simd<float,8>(6.198883056640625e-05f)));
    const H128 g=broadcast_rows(inv);
    left*=g;
    right*=g;
    if (kind==0) { left*=scale; right*=scale; }
}

// Each B packet is shared by the upper and lower eight rows of one 4x4 tile.
ESIMD_INLINE void pair16(FloatPair (&acc)[2],const HalfPair (&a)[2],
                         const WeightPair& lo,const WeightPair& hi) {
    #pragma unroll
    for(unsigned i=0;i<2;++i){
        acc[i].left=dot(acc[i].left,a[i].left,lo.left);
        acc[i].right=dot(acc[i].right,a[i].left,lo.right);
    }
    #pragma unroll
    for(unsigned i=0;i<2;++i){
        acc[i].left=dot(acc[i].left,a[i].right,hi.left);
        acc[i].right=dot(acc[i].right,a[i].right,hi.right);
    }
}

template<int ActKind=0,int N>
ESIMD_INLINE simd<half,N> swin_act(simd<half,N> z) {
    if constexpr (ActKind==1) return es::max(z,simd<half,N>(half(0)));
    else if constexpr (ActKind==2) {
        const auto h=ee::fma(z,simd<half,N>(half(0.184f)),simd<half,N>(half(0.505f)));
        return z*es::max(es::min(h,simd<half,N>(half(1))),simd<half,N>(half(0)));
    } else return cubic(z);
}

template<int ActKind=0>
ESIMD_INLINE void ffn32_contract(FloatPair (&out)[2],const HalfPair (&z)[2],const WeightPair& hi,const H256& lo_left,const half* w,unsigned k){
    const WeightPair lo={lo_left,load_weight_fp16<32>(w,16,k)};
    // Pin the four panel dependencies before the independent FP16 activation.
    ee::wait(lo.left); ee::wait(lo.right); ee::wait(hi.left); ee::wait(hi.right);
    H128 a=quant_e4m3(swin_act<ActKind>(z[0].left)),b=quant_e4m3(swin_act<ActKind>(z[1].left)),
         c=quant_e4m3(swin_act<ActKind>(z[0].right)),d=quant_e4m3(swin_act<ActKind>(z[1].right));
    out[0].left=dot(out[0].left,a,lo.left);out[1].left=dot(out[1].left,b,lo.left);
    out[0].right=dot(out[0].right,a,lo.right);out[1].right=dot(out[1].right,b,lo.right);
    out[0].left=dot(out[0].left,c,hi.left);out[1].left=dot(out[1].left,d,hi.left);
    out[0].right=dot(out[0].right,c,hi.right);out[1].right=dot(out[1].right,d,hi.right);
}

template<bool QuantInput=false,int ActKind=0>
ESIMD_INLINE void ffn32(const HalfPair (&x)[2],const half* expand,const half* contract,
                        const half* skip,HalfPair (&y)[2]){
    FloatPair out[2];
    #pragma unroll
    for(unsigned i=0;i<2;++i) out[i]={seed(x[i].left,skip),seed(x[i].right,skip+16)};
    HalfPair xq[2];
    if constexpr (QuantInput) {
        #pragma unroll
        for(unsigned i=0;i<2;++i) xq[i]={quant_e4m3(x[i].left),quant_e4m3(x[i].right)};
    }
    const HalfPair (&xe)[2]=QuantInput ? xq : x;
    #pragma unroll 1
    for(unsigned k=0;k<128;k+=32){
        HalfPair z[2];
        const auto contract_hi=weight_pair_fp16<32>(contract,0,k+16);
        {
            const auto w0=load_weight_fp16<128>(expand,k,0),w1=load_weight_fp16<128>(expand,k,16);
            F128 a=dot(0,xe[0].left,w0),b=dot(0,xe[1].left,w0);
            z[0].left=H128(dot(a,xe[0].right,w1));z[1].left=H128(dot(b,xe[1].right,w1));
        }
        const auto contract_lo_left=load_weight_fp16<32>(contract,0,k);
        {
            const auto w0=load_weight_fp16<128>(expand,k+16,0),w1=load_weight_fp16<128>(expand,k+16,16);
            F128 a=dot(0,xe[0].left,w0),b=dot(0,xe[1].left,w0);
            z[0].right=H128(dot(a,xe[0].right,w1));z[1].right=H128(dot(b,xe[1].right,w1));
        }
        ffn32_contract<ActKind>(out,z,contract_hi,contract_lo_left,contract,k);
    }
    #pragma unroll
    for(unsigned i=0;i<2;++i) y[i]={H128(out[i].left),H128(out[i].right)};
}

ESIMD_INLINE void qkv32(const HalfPair (&y)[2],const half* w,half scale,unsigned token,HalfPair (&query)[2]) {
    const HalfPair yq[2]={{quant_e4m3(y[0].left),quant_e4m3(y[0].right)},
                          {quant_e4m3(y[1].left),quant_e4m3(y[1].right)}};
    #pragma unroll
    for(unsigned kind=0;kind<3;++kind){
        FloatPair z[2]={{0,0},{0,0}};
        pair16(z,yq,weight_pair_fp16<96>(w,kind*32,0),weight_pair_fp16<96>(w,kind*32,16));
        HalfPair t[2];
        #pragma unroll
        for(unsigned i=0;i<2;++i){
            t[i]={H128(z[i].left),H128(z[i].right)};
            normalize<32>(t[i].left,t[i].right,kind,scale);
            t[i]={quant_e4m3(t[i].left),quant_e4m3(t[i].right)};
        }
        if(kind==0){query[0]=t[0];query[1]=t[1];}
        else if(kind==1){
            window_attention::store_key_panel(0,token,0,t[0].left,t[1].left);
            window_attention::store_key_panel(0,token,16,t[0].right,t[1].right);
        }else{
            #pragma unroll
            for(unsigned i=0;i<2;++i){
                store_kv(panel,token+8*i,0,window_attention::pack_value_rows(t[i].left));
                store_kv(panel,token+8*i,16,window_attention::pack_value_rows(t[i].right));
            }
        }
    }
}

ESIMD_INLINE H128 inverse32(simd<half,64> p) {
    const simd<half,8> even=(p.select<8,8>(0)+p.select<8,8>(2))+(p.select<8,8>(4)+p.select<8,8>(6));
    const simd<half,8> odd=(p.select<8,8>(1)+p.select<8,8>(3))+(p.select<8,8>(5)+p.select<8,8>(7));
    const simd<half,8> inv=es::inv(es::max(simd<float,8>(even+odd),simd<float,8>(6.103515625e-05f)));
    return broadcast_rows(inv);
}

ESIMD_INLINE void attend16(unsigned m,const HalfPair (&q)[2],const float* bias,unsigned key_base,unsigned val_base,HalfPair (&ctx)[2]){
    H128 p[2][4];
    simd<half,64> sum[2]={half(0),half(0)};
    #pragma unroll
    for(unsigned k=0;k<64;k+=16){
        const auto kl=window_attention::load_panel(key_base,k,0),kr=window_attention::load_panel(key_base,k,16);
        #pragma unroll
        for(unsigned i=0;i<2;++i){
            const auto score=dot(dot(F128(0),q[i].left,kl),q[i].right,kr);
            const auto mask=es::load_2d<float,16,8>(bias,255,63,255,k,m+8*i,cached);
            const H128 t=attention_exp<false>(H128(score+mask));
            sum[i]+=window_attention::probability_pairs(t);
            p[i][k/16]=t;
        }
    }
    const H128 gains[2]={inverse32(sum[0]),inverse32(sum[1])};
    FloatPair z[2]={{0,0},{0,0}};
    #pragma unroll
    for(unsigned k=0;k<64;k+=16){
        const auto vl=window_attention::load_panel(val_base,k,0),vr=window_attention::load_panel(val_base,k,16);
        #pragma unroll
        for(unsigned i=0;i<2;++i){
            const H128 a=quant_e4m3(H128(p[i][k/16]*gains[i]));
            z[i].left=dot(z[i].left,a,vl);
            z[i].right=dot(z[i].right,a,vr);
        }
    }
    #pragma unroll
    for(unsigned i=0;i<2;++i) ctx[i]={quant_e4m3(H128(z[i].left)),quant_e4m3(H128(z[i].right))};
}

ESIMD_INLINE void v32_only(const HalfPair (&y)[2],const half* w,unsigned token) {
    const HalfPair yq[2]={{quant_e4m3(y[0].left),quant_e4m3(y[0].right)},
                          {quant_e4m3(y[1].left),quant_e4m3(y[1].right)}};
    FloatPair z[2]={{0,0},{0,0}};
    pair16(z,yq,weight_pair_fp16<96>(w,64,0),weight_pair_fp16<96>(w,64,16));
    #pragma unroll
    for(unsigned i=0;i<2;++i){
        const H128 vl=quant_e4m3(H128(z[i].left));
        const H128 vr=quant_e4m3(H128(z[i].right));
        store_kv(0,token+8*i,0,window_attention::pack_value_rows(vl));
        store_kv(0,token+8*i,16,window_attention::pack_value_rows(vr));
    }
}

ESIMD_INLINE void attend16_vomerge(unsigned m,const HalfPair (&q)[2],const float* bias,
                                   unsigned key_base,unsigned val_base,
                                   const HalfPair (&y)[2],const half* gain,HalfPair (&value)[2]){
    H128 p[2][4];
    simd<half,64> sum[2]={half(0),half(0)};
    #pragma unroll
    for(unsigned k=0;k<64;k+=16){
        const auto kl=window_attention::load_panel(key_base,k,0),kr=window_attention::load_panel(key_base,k,16);
        #pragma unroll
        for(unsigned i=0;i<2;++i){
            const auto score=dot(dot(F128(0),q[i].left,kl),q[i].right,kr);
            const auto mask=es::load_2d<float,16,8>(bias,255,63,255,k,m+8*i,cached);
            const H128 t=attention_exp<false>(H128(score+mask));
            sum[i]+=window_attention::probability_pairs(t);
            p[i][k/16]=t;
        }
    }
    const H128 gains[2]={inverse32(sum[0]),inverse32(sum[1])};
    FloatPair z[2]={{0,0},{0,0}};
    #pragma unroll
    for(unsigned k=0;k<64;k+=16){
        const auto vl=window_attention::load_panel(val_base,k,0),vr=window_attention::load_panel(val_base,k,16);
        #pragma unroll
        for(unsigned i=0;i<2;++i){
            const H128 a=quant_e4m3(H128(p[i][k/16]*gains[i]));
            z[i].left=dot(z[i].left,a,vl);
            z[i].right=dot(z[i].right,a,vr);
        }
    }
    #pragma unroll
    for(unsigned i=0;i<2;++i){
        const F128 r0=seed(y[i].left,gain)+z[i].left;
        const F128 r1=seed(y[i].right,gain+16)+z[i].right;
        value[i]={H128(r0),H128(r1)};
    }
}

ESIMD_INLINE void attend16_fixp_vomerge(unsigned m,const half* fixp,unsigned val_base,
                                        const HalfPair (&y)[2],const half* gain,HalfPair (&value)[2]){
    FloatPair z[2]={{0,0},{0,0}};
    #pragma unroll
    for(unsigned k=0;k<64;k+=16){
        const auto vl=window_attention::load_panel(val_base,k,0),vr=window_attention::load_panel(val_base,k,16);
        #pragma unroll
        for(unsigned i=0;i<2;++i){
            const H128 a=es::load_2d<half,16,8>(fixp,127,63,127,k,m+8*i,cached);
            z[i].left=dot(z[i].left,a,vl);
            z[i].right=dot(z[i].right,a,vr);
        }
    }
    #pragma unroll
    for(unsigned i=0;i<2;++i){
        const F128 r0=seed(y[i].left,gain)+z[i].left;
        const F128 r1=seed(y[i].right,gain+16)+z[i].right;
        value[i]={H128(r0),H128(r1)};
    }
}

ESIMD_INLINE void attend16_fixp(unsigned m,const half* fixp,unsigned val_base,HalfPair (&ctx)[2]){
    FloatPair z[2]={{0,0},{0,0}};
    #pragma unroll
    for(unsigned k=0;k<64;k+=16){
        const auto vl=window_attention::load_panel(val_base,k,0),vr=window_attention::load_panel(val_base,k,16);
        #pragma unroll
        for(unsigned i=0;i<2;++i){
            const H128 a=es::load_2d<half,16,8>(fixp,127,63,127,k,m+8*i,cached);
            z[i].left=dot(z[i].left,a,vl);
            z[i].right=dot(z[i].right,a,vr);
        }
    }
    #pragma unroll
    for(unsigned i=0;i<2;++i) ctx[i]={quant_e4m3(H128(z[i].left)),quant_e4m3(H128(z[i].right))};
}

ESIMD_INLINE void project32(const HalfPair (&y)[2],const HalfPair (&ctx)[2],
                            const half* w,const half* gain,HalfPair (&value)[2]){
    FloatPair z[2];
    #pragma unroll
    for(unsigned i=0;i<2;++i) z[i]={seed(y[i].left,gain),seed(y[i].right,gain+16)};
    pair16(z,ctx,weight_pair_fp16<32>(w,0,0),weight_pair_fp16<32>(w,0,16));
    #pragma unroll
    for(unsigned i=0;i<2;++i) value[i]={H128(z[i].left),H128(z[i].right)};
}

// Each lane owns sixteen tokens and one 32-channel head.
template<int ActKind=0>
ESIMD_INLINE void feed_forward64(const half* input,int tile,const half* expand,const half* middle,
                                 const half* contract,const half* skip,unsigned token,unsigned part,HalfPair (&y)[2]) {
    const unsigned n=part*32;
    {
        H256 x0(half(0)), x1(half(0));
        if(tile>=0){
            x0=load_a16_u8<64>(input,unsigned(tile)*16,n);
            x1=load_a16_u8<64>(input,unsigned(tile)*16,n+16);
        }
        store_pair(plane+part*panel,token,{x0.select<128,1>(0).read(),x1.select<128,1>(0).read()});
        store_pair(plane+part*panel,token+8,{x0.select<128,1>(128).read(),x1.select<128,1>(128).read()});
    }
    es::barrier();
    {
        FloatPair reduced[2]={{0,0},{0,0}};
        #pragma unroll 1
        for(unsigned k=0;k<128;k+=32){
            FloatPair z[2]={{0,0},{0,0}};
            #pragma unroll 2
            for(unsigned j=0;j<64;j+=16){
                const unsigned base=plane+(j/32)*panel, col=j&16u;
                const H128 a=load_kv(base,token,col), b=load_kv(base,token+8,col);
                const auto w=weight_pair_fp16<256>(expand,part*128+k,j);
                z[0].left=dot(z[0].left,a,w.left);
                z[1].left=dot(z[1].left,b,w.left);
                z[0].right=dot(z[0].right,a,w.right);
                z[1].right=dot(z[1].right,b,w.right);
            }
            const auto ml=weight_pair_fp16<64>(middle,n,k);
            HalfPair rounded[2];
            #pragma unroll
            for(unsigned i=0;i<2;++i){
                rounded[i]={quant_e4m3(swin_act<ActKind>(H128(z[i].left))),quant_e4m3(swin_act<ActKind>(H128(z[i].right)))};
            }
            pair16(reduced,rounded,ml,weight_pair_fp16<64>(middle,n,k+16));
        }
        #pragma unroll
        for(unsigned i=0;i<2;++i) store_pair(part*panel,token+i*8,{quant_e4m3(H128(reduced[i].left)),quant_e4m3(H128(reduced[i].right))});
    }
    es::barrier();
    FloatPair out[2];
    #pragma unroll
    for(unsigned i=0;i<2;++i){
        const HalfPair own=load_pair(plane+part*panel,token+8*i);
        out[i]={seed(own.left,skip+n),seed(own.right,skip+n+16)};
    }
    #pragma unroll
    for(unsigned side=0;side<2;++side){
        const HalfPair mid[2]={load_pair(side*panel,token),load_pair(side*panel,token+8)};
        pair16(out,mid,weight_pair_fp16<64>(contract,n,side*32),weight_pair_fp16<64>(contract,n,side*32+16));
    }
    #pragma unroll
    for(unsigned i=0;i<2;++i) y[i]={quant_e4m3(H128(out[i].left)),quant_e4m3(H128(out[i].right))};
}

template<unsigned Kind>
ESIMD_INLINE void qkv64_rows(const half* w,half gain,unsigned token,unsigned part,HalfPair (&t)[2]){
    const unsigned n=part*96+32*Kind;
    FloatPair z[2]={{0,0},{0,0}};
    #pragma unroll
    for(unsigned side=0;side<2;++side){
        const unsigned base=plane+side*panel;
        const HalfPair a[2]={load_pair(base,token),load_pair(base,token+8)};
        pair16(z,a,weight_pair_fp16<192>(w,n,side*32),weight_pair_fp16<192>(w,n,side*32+16));
    }
    #pragma unroll
    for(unsigned i=0;i<2;++i){
        t[i]={H128(z[i].left),H128(z[i].right)};
        normalize<64>(t[i].left,t[i].right,Kind,gain);
        t[i]={quant_e4m3(t[i].left),quant_e4m3(t[i].right)};
    }
}
ESIMD_INLINE void publish_qkv64(const half* w,half gain,unsigned token,unsigned part,HalfPair (&query)[2],HalfPair (&y)[2]){
    const unsigned kv=part*panel;
    qkv64_rows<0>(w,gain,token,part,query);
    {
        HalfPair key[2];
        qkv64_rows<1>(w,gain,token,part,key);
        window_attention::store_key_panel<true>(kv,token,0,key[0].left,key[1].left);
        window_attention::store_key_panel<true>(kv,token,16,key[0].right,key[1].right);
    }
    HalfPair value[2];
    qkv64_rows<2>(w,gain,token,part,value);
    y[0]=load_pair(plane+kv,token); y[1]=load_pair(plane+kv,token+8);
    es::barrier();
    #pragma unroll
    for(unsigned i=0;i<2;++i) store_pair(plane+kv,token+8*i,
        {window_attention::pack_value_rows(value[i].left),window_attention::pack_value_rows(value[i].right)});
}

ESIMD_INLINE void project64(const HalfPair (&y)[2],const half* w,const half* gain,unsigned token,unsigned part,HalfPair (&value)[2]){
    const unsigned n=32*part;
    FloatPair out[2];
    #pragma unroll
    for(unsigned i=0;i<2;++i) out[i]={seed(y[i].left,gain+n),seed(y[i].right,gain+n+16)};
    #pragma unroll
    for(unsigned side=0;side<2;++side){
        const unsigned base=side*panel;
        const HalfPair ctx[2]={load_pair(base,token),load_pair(base,token+8)};
        pair16(out,ctx,weight_pair_fp16<64>(w,n,side*32),weight_pair_fp16<64>(w,n,side*32+16));
    }
    #pragma unroll
    for(unsigned i=0;i<2;++i) value[i]={H128(out[i].left),H128(out[i].right)};
}
} // namespace small
