#pragma once
#include <sycl/sycl.hpp>
#include <sycl/ext/intel/experimental/grf_size_properties.hpp>
#include <sycl/ext/intel/esimd.hpp>
#include <sycl/ext/intel/esimd/xmx/dpas.hpp>
#include <sycl/ext/intel/experimental/esimd/math.hpp>

namespace es = sycl::ext::intel::esimd;
namespace ee = sycl::ext::intel::experimental::esimd;
namespace sx = sycl::ext::oneapi::experimental;
namespace ix = sycl::ext::intel::experimental;

using sycl::half;
using es::simd;
using H128 = simd<half, 128>;
using H256 = simd<half, 256>;
using F128 = simd<float, 128>;
constexpr auto cached = es::properties{es::cache_hint_L1<es::cache_hint::cached>,
                                       es::cache_hint_L2<es::cache_hint::cached>};
constexpr auto stream_store = es::properties{es::cache_hint_L1<es::cache_hint::uncached>,
                                             es::cache_hint_L2<es::cache_hint::write_back>};
constexpr auto small_grf = sx::properties{ix::grf_size<128>};

template<int Pitch>
ESIMD_INLINE H128 load_a(const half* base, unsigned row, unsigned col) {
    return es::load_2d<half, 16, 8>(base + row * Pitch, Pitch * 2 - 1, 15,
                                   Pitch * 2 - 1, col, 0, cached);
}

template<int Pitch>
ESIMD_INLINE void store_c(half* base, unsigned row, unsigned col, H128 c) {
    es::store_2d<half, 16, 8>(base + row * Pitch, Pitch * 2 - 1, 15,
                             Pitch * 2 - 1, col, 0, c, stream_store);
}

template<int N>
ESIMD_INLINE H256 load_weight(const half* w,unsigned n,unsigned k) {
    const auto ptr=reinterpret_cast<const uint64_t*>(w+k*N+n*16);
    constexpr auto props = es::properties{es::alignment<64>,
        es::cache_hint_L1<es::cache_hint::cached>,
        es::cache_hint_L2<es::cache_hint::cached>};
    auto words=es::block_load<uint64_t,64>(ptr,props);
    return words.template bit_cast_view<half>().read();
}

ESIMD_INLINE F128 dot(F128 c, H128 a, H256 b) {
    return es::xmx::dpas<8, 8, float>(c, b, a);
}

template<int N>
ESIMD_INLINE simd<half, N> cubic(simd<half, N> z) {
    const auto t = es::max(es::min(z, simd<half, N>(half(4))), simd<half, N>(half(-4)));
    const auto u = ee::fma(simd<half, N>(half(-0.055908203125f)), es::abs(t),
                           simd<half, N>(half(0.447265625f)));
    const auto v = ee::fma(t, u, simd<half, N>(half(0.89453125f)));
    return z * v;
}

template<bool ViT, int N>
ESIMD_INLINE simd<half, N> attention_exp(simd<half, N> x) {
    const auto affine = ee::fma(x, simd<half, N>(half(ViT ? 0.08953857421875f : 0.044921875f)),
                                   simd<half, N>(half(ViT ? 1.708984375f : 1.30078125f)));
    auto z = es::max(es::min(affine, simd<half, N>(half(ViT ? 1.9775390625f : 1.5693359375f))),
                                        simd<half, N>(half(ViT ? 1.439453125f : 1.03125f)));
    simd<Word, N> bits = z.template bit_cast_view<Word>().read();
    bits = (bits & Word(0x3ff)) << (ViT ? 4 : 5);
    return bits.template bit_cast_view<half>().read();
}

template<bool ViT>
ESIMD_INLINE void norm32(H128& left, H128& right, unsigned kind, half scale) {
    if (kind == 2) return;
    H128 square;
    if constexpr (ViT) {
        // K6 marks both square products NoContraction. Keep both FP16
        // rounding points visible to the BMG backend before summing.
        H128 aa=left*left, bb=right*right;
        // A square is nonnegative. Clearing its sign in the integer domain
        // commits the rounded half before the dependency reaches ADD.
        simd<Word,128> ab=aa.bit_cast_view<Word>().read() & Word(0x7fff);
        simd<Word,128> bb_bits=bb.bit_cast_view<Word>().read() & Word(0x7fff);
        square=ab.bit_cast_view<half>().read()+bb_bits.bit_cast_view<half>().read();
    } else {
        square = H128(left*left) + H128(right*right);
    }
    auto rows = square.bit_cast_view<half,8,16>();
    auto s8 = rows.select<8,1,8,1>(0,0).read() + rows.select<8,1,8,1>(0,8).read();
    auto pair8 = s8.bit_cast_view<half,8,8>();
    auto s4 = pair8.select<8,1,4,1>(0,0).read() + pair8.select<8,1,4,1>(0,4).read();
    auto pair4 = s4.bit_cast_view<half,8,4>();
    auto s2 = pair4.select<8,1,2,1>(0,0).read() + pair4.select<8,1,2,1>(0,2).read();
    const simd<half,8> sums = s2.select<8,2>(0) + s2.select<8,2>(1);
    simd<half,8> inv = es::rsqrt(es::max(simd<float,8>(sums),simd<float,8>(6.198883056640625e-05f)));
    simd<Word,128> lane(0,1);
    const H128 gain = inv.iselect<128>(simd<Word,128>(lane/16));
    if constexpr (ViT) {
        const H128 stretch(kind==0 ? half(5.65625f) : half(1));
        left *= stretch;
        right *= stretch;
    }
    left *= gain;
    right *= gain;
    const H128 head_scale(kind==0 ? scale : half(1));
    left *= head_scale;
    right *= head_scale;
}

// Each aligned 16x16 tile is contiguous, so both orientations use block
// messages in SLM. Only GRF regions change orientation for the DPAS B input.
ESIMD_INLINE unsigned kv_tile(unsigned base, unsigned row, unsigned col) {
    return base + row/16*512 + col/16*256 + row%16*16;
}
ESIMD_INLINE void store_kv(unsigned base, unsigned row, unsigned col, H128 h) {
    es::slm_block_store<unsigned,64>(kv_tile(base,row,col)*2,h.bit_cast_view<unsigned>().read());
}
ESIMD_INLINE H128 load_kv(unsigned base,unsigned row,unsigned col) {
    auto block=es::slm_block_load<unsigned,64>(kv_tile(base,row,col)*2);
    return block.bit_cast_view<half>().read();
}

template<bool Transpose>
ESIMD_INLINE H256 slm_b(unsigned base, unsigned row, unsigned col) {
    const unsigned offset = kv_tile(base,row,col)*2;
    simd<unsigned,128> raw;
    raw.select<64,1>(0) = es::slm_block_load<unsigned,64>(offset);
    raw.select<64,1>(64) = es::slm_block_load<unsigned,64>(offset+256);
    H256 packed;
    #pragma unroll
    for (unsigned i=0;i<8;++i) {
        if constexpr (Transpose) {
            packed.bit_cast_view<unsigned>().select<16,1>(i*16) = raw.select<16,8>(i);
        } else {
            packed.select<16,2>(i*32) = raw.bit_cast_view<half>().select<16,1>(i*32);
            packed.select<16,2>(i*32+1) = raw.bit_cast_view<half>().select<16,1>(i*32+16);
        }
    }
    return packed;
}

struct WeightPair { H256 left, right; };
template<int Pitch>
ESIMD_INLINE WeightPair load_attn_keys(const half* key) {
    const auto* p = reinterpret_cast<const unsigned*>(key);
    auto left = es::load_2d<unsigned,8,16,1,true>(p,63,15,Pitch*2-1,0,0,cached);
    auto right = es::load_2d<unsigned,8,16,1,true>(p,63,15,Pitch*2-1,8,0,cached);
    return {left.bit_cast_view<half>().read(),right.bit_cast_view<half>().read()};
}

template<int Pitch>
ESIMD_INLINE WeightPair load_attn_values(const half* value) {
    return {es::load_2d<half,16,16,1,false,true>(value,63,15,Pitch*2-1,0,0,cached),
            es::load_2d<half,16,16,1,false,true>(value,63,15,Pitch*2-1,16,0,cached)};
}

template<int N>
ESIMD_INLINE WeightPair weight_pair(const half* w, unsigned n, unsigned k) {
    return {load_weight<N>(w,n,k),load_weight<N>(w,n+16,k)};
}

template<int MBlocks>
struct DenseTile { F128 left[MBlocks], right[MBlocks]; };

template<int K, int MBlocks>
ESIMD_INLINE void dense_beat(DenseTile<MBlocks>& tile,const half* x,
                              unsigned m,unsigned k,const WeightPair& weights) {
    #pragma unroll
    for (int i=0;i<MBlocks;i+=2) {
        auto a=es::load_2d<half,16,16>(x+(m+i*8)*K,K*2-1,15,K*2-1,k,0,cached);
        const H128 top=a.template select<128,1>(0), bottom=a.template select<128,1>(128);
        tile.left[i]=dot(tile.left[i],top,weights.left);
        tile.right[i]=dot(tile.right[i],top,weights.right);
        tile.left[i+1]=dot(tile.left[i+1],bottom,weights.left);
        tile.right[i+1]=dot(tile.right[i+1],bottom,weights.right);
    }
}

template<int K,int N,int MBlocks>
ESIMD_INLINE void accumulate(DenseTile<MBlocks>& tile,const half* x,const half* w,
                             unsigned m,unsigned n) {
    auto current = weight_pair<N>(w,n,0);
    for (unsigned k=0;k<K-32;k+=32) {
        const unsigned ahead=k+32;
        const auto* pf=reinterpret_cast<const uint64_t*>(w+ahead*N+n*16);
        es::prefetch<uint64_t,64>(pf,cached);
        es::prefetch<uint64_t,64>(pf+64,cached);
        const auto* next_pf=reinterpret_cast<const uint64_t*>(w+(ahead+16)*N+n*16);
        es::prefetch<uint64_t,64>(next_pf,cached);
        es::prefetch<uint64_t,64>(next_pf+64,cached);
        es::prefetch_2d<half,32,8*MBlocks>(x+m*K,K*2-1,8*MBlocks-1,K*2-1,ahead,0,cached);
        const auto next = weight_pair<N>(w,n,k+16);
        dense_beat<K>(tile,x,m,k,current);
        current = weight_pair<N>(w,n,k+32);
        dense_beat<K>(tile,x,m,k+16,next);
    }
    const auto last = weight_pair<N>(w,n,K-16);
    dense_beat<K>(tile,x,m,K-32,current);
    dense_beat<K>(tile,x,m,K-16,last);
}

constexpr auto cached_scale = es::properties{es::alignment<32>,
    es::cache_hint_L1<es::cache_hint::cached>,es::cache_hint_L2<es::cache_hint::cached>};

template<int N>
ESIMD_INLINE H256 load_skip(const half* skip,unsigned m,unsigned n) {
    return es::load_2d<half,16,16>(skip+m*N,N*2-1,15,N*2-1,n,0,cached);
}

template<int Kind,int MBlocks>
ESIMD_INLINE void dense_tile(const half* x,const half* w,const half* skip,const half* scale,
                             half* out,unsigned m,unsigned n) {
    constexpr int K = Kind==0 ? 1024 : 512;
    constexpr int N = Kind==0 ? 4096 : 512;
    DenseTile<MBlocks> tile;
    if constexpr (Kind>=3) {
        const auto scale32 = es::block_load<half,32>(scale+n,cached_scale);
        #pragma unroll
        for (int j=0;j<2;++j) {
            const unsigned col=n+16*j;
            const H256 gain = scale32.replicate_w<16,16>(16*j);
            auto& acc = j==0 ? tile.left : tile.right;
            // Split L1/L3 round the residual product to FP16 before DPAS.
            #pragma unroll
            for (int i=0;i<MBlocks;i+=2) {
                H256 seed = load_skip<N>(skip,m+8*i,col)*gain;
                acc[i] = seed.select<128,1>(0).read();
                acc[i+1] = seed.select<128,1>(128).read();
            }
        }
    } else {
        #pragma unroll
        for (int i=0;i<MBlocks;++i) {
            tile.left[i] = 0;
            tile.right[i] = 0;
        }
    }
    accumulate<K,N>(tile,x,w,m,n);
    #pragma unroll
    for (int i=0;i<MBlocks;++i) {
        H128 left = tile.left[i], right = tile.right[i];
        if constexpr (Kind==0) {
            left = cubic(left);
            right = cubic(right);
        }
        store_c<N>(out,m+8*i,n,left);
        store_c<N>(out,m+8*i,n+16,right);
    }
}

template<int Kind> class Dense;
template<int Kind>
void dense(StageQueue& q,const half* x,const half* w,const half* skip,const half* scale,
           half* out,unsigned active_rows=Kind==0 ? vit_rows : split_rows) {
    static_assert(Kind==0 || Kind==3 || Kind==4);
    constexpr int N=Kind==0 ? 4096 : 512;
    q.parallel_for<Dense<Kind>>(sycl::nd_range<2>{{active_rows/32,N/32},{3,2}},small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        const unsigned m=it.get_global_id(0)*32, n=it.get_global_id(1)*32;
        if constexpr (Kind==0) dense_tile<Kind,4>(x,w,nullptr,nullptr,out,m,n);
        else dense_tile<Kind,4>(x,w,skip,scale,out,m,n);
    });
}

template<int K>
ESIMD_INLINE void dense_n16_beat(F128 (&acc)[4],const half* x,unsigned m,unsigned k,const H256& weight) {
    #pragma unroll
    for (int i=0;i<4;i+=2) {
        auto a = es::load_2d<half,16,16>(x+(m+8*i)*K,K*2-1,15,K*2-1,k,0,cached);
        const H128 top = a.template select<128,1>(0);
        const H128 bottom = a.template select<128,1>(128);
        acc[i] = dot(acc[i],top,weight);
        acc[i+1] = dot(acc[i+1],bottom,weight);
    }
}

template<int Kind> class DenseN16;
template<int Kind>
void dense_n16(StageQueue& q,const half* x,const half* w,const half* skip,const half* scale,
               half* out,unsigned active_rows=vit_rows) {
    static_assert(Kind==1 || Kind==2);
    constexpr int K=Kind==1 ? 4096 : 1024;
    constexpr int N=1024;
    q.parallel_for<DenseN16<Kind>>(sycl::nd_range<2>{{active_rows/32,N/16},{3,2}},small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        const unsigned m=it.get_global_id(0)*32, n=it.get_global_id(1)*16;
        F128 acc[4] = {0,0,0,0};
        auto current = load_weight<N>(w,n,0);
        for (unsigned k=0;k<K-32;k+=32) {
            const unsigned ahead=k+32;
            const auto* pf=reinterpret_cast<const uint64_t*>(w+ahead*N+n*16);
            const auto* next_pf=reinterpret_cast<const uint64_t*>(w+(ahead+16)*N+n*16);
            es::prefetch<uint64_t,64>(pf,cached);
            es::prefetch<uint64_t,64>(next_pf,cached);
            es::prefetch_2d<half,32,32>(x+m*K,K*2-1,31,K*2-1,ahead,0,cached);
            const auto next = load_weight<N>(w,n,k+16);
            dense_n16_beat<K>(acc,x,m,k,current);
            current = load_weight<N>(w,n,ahead);
            dense_n16_beat<K>(acc,x,m,k+16,next);
        }
        const auto last = load_weight<N>(w,n,K-16);
        dense_n16_beat<K>(acc,x,m,K-32,current);
        dense_n16_beat<K>(acc,x,m,K-16,last);

        const F128 gain = es::block_load<half,16>(scale+n,cached_scale).replicate_w<8,16>(0);
        #pragma unroll
        for (int i=0;i<4;i+=2) {
            H256 residual = load_skip<N>(skip,m+8*i,n);
            const F128 top = residual.select<128,1>(0).read();
            const F128 bottom = residual.select<128,1>(128).read();
            store_c<N>(out,m+8*i,n,ee::fma(gain,top,acc[i]));
            store_c<N>(out,m+8*i+8,n,ee::fma(gain,bottom,acc[i+1]));
        }
    });
}

