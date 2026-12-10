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

template<int Pitch,class Properties=decltype(cached)>
ESIMD_INLINE H128 load_a(const half* base, unsigned row, unsigned col,Properties props=cached) {
    return es::load_2d<half, 16, 8>(base + row * Pitch, Pitch * 2 - 1, 15,
                                   Pitch * 2 - 1, col, 0, props);
}

template<int Pitch,class Properties=decltype(stream_store)>
ESIMD_INLINE void store_c(half* base, unsigned row, unsigned col, H128 c,Properties props=stream_store) {
    es::store_2d<half, 16, 8>(base + row * Pitch, Pitch * 2 - 1, 15,
                             Pitch * 2 - 1, col, 0, c, props);
}

template<int N>
ESIMD_INLINE H256 load_weight_fp16(const half* w,unsigned n,unsigned k) {
    const auto ptr=reinterpret_cast<const uint64_t*>(w+k*N+n*16);
    constexpr auto props = es::properties{es::alignment<64>,
        es::cache_hint_L1<es::cache_hint::cached>,
        es::cache_hint_L2<es::cache_hint::cached>};
    auto words=es::block_load<uint64_t,64>(ptr,props);
    return words.template bit_cast_view<half>().read();
}

using U8Panel=simd<uint32_t,64>;
constexpr auto cached_align64=es::properties{es::alignment<64>,es::cache_hint_L1<es::cache_hint::cached>,
                                              es::cache_hint_L2<es::cache_hint::cached>};
constexpr auto weight_stream_align64=es::properties{es::alignment<64>,es::cache_hint_L1<es::cache_hint::cached>,
                                                    es::cache_hint_L2<es::cache_hint::cached>};
constexpr auto weight_stream=es::properties{es::cache_hint_L1<es::cache_hint::cached>,
                                            es::cache_hint_L2<es::cache_hint::cached>};
template<int N>
ESIMD_INLINE const uint32_t* byte_panel(const half* w,unsigned n,unsigned k){
    return reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(w)+size_t(k)*N+n*16);
}

template<int N,bool StreamW=false>
ESIMD_INLINE U8Panel load_weight_u8_raw(const half* w,unsigned n,unsigned k){
    if constexpr (StreamW)
        return es::block_load<uint32_t,64>(byte_panel<N>(w,n,k),weight_stream_align64);
    else
        return es::block_load<uint32_t,64>(byte_panel<N>(w,n,k),cached_align64);
}

ESIMD_INLINE H256 unpack_weight_u8(U8Panel raw) {
    simd<int16_t,256> s=simd<int16_t,256>(raw.bit_cast_view<int8_t>().read());
    simd<uint16_t,256> restored=(s.bit_cast_view<uint16_t>().read()<<7)&uint16_t(0xbfff);
    return restored.bit_cast_view<half>().read();
}

template<int N,bool StreamW=false>
ESIMD_INLINE H256 load_weight(const half* w,unsigned n,unsigned k){
    return unpack_weight_u8(load_weight_u8_raw<N,StreamW>(w,n,k));
}

template<int N>
ESIMD_INLINE void prefetch_weight_fp16(const half* w,unsigned n,unsigned k) {
    es::prefetch<uint64_t,64>(reinterpret_cast<const uint64_t*>(w+size_t(k)*N+n*16),cached);
}

template<int N,bool StreamW=false>
ESIMD_INLINE void prefetch_weight_u8(const half* w,unsigned n,unsigned k){
    if constexpr (StreamW)
        es::prefetch<uint32_t,64>(byte_panel<N>(w,n,k),weight_stream);
    else
        es::prefetch<uint32_t,64>(byte_panel<N>(w,n,k),cached);
}

struct U8Pair { U8Panel left,right; };
template<int N,bool StreamW=false>
ESIMD_INLINE U8Pair load_raw_pair(const half* w,unsigned n,unsigned k){
    return {load_weight_u8_raw<N,StreamW>(w,n,k),load_weight_u8_raw<N,StreamW>(w,n+16,k)};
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

template<int N>
ESIMD_INLINE simd<half, N> quant_e4m3(simd<half, N> x) {
    simd<half, N> c = es::max(es::min(x, simd<half, N>(half(448.0f))), simd<half, N>(half(-448.0f)));
    const simd<Word, N> bits = c.template bit_cast_view<Word>().read();
    const simd<Word, N> mag = bits & Word(0x7fff);
    simd<Word, N> norm_bits = (bits + Word(0x3f) + ((bits >> 7) & Word(1))) & Word(0xff80);
    simd<half, N> out = norm_bits.template bit_cast_view<half>().read();
    const simd<half, N> three(half(3.0f));
    simd<half, N> s0 = c + three;
    simd<Word, N> sb = s0.template bit_cast_view<Word>().read() & Word(0x7fff);
    const simd<half, N> sub = sb.template bit_cast_view<half>().read() - three;
    out.merge(sub, mag < Word(0x2400));
    return out;
}

constexpr auto stream_store64 = es::properties{es::alignment<64>,
    es::cache_hint_L1<es::cache_hint::uncached>,
    es::cache_hint_L2<es::cache_hint::write_back>};

template<int N>
ESIMD_INLINE simd<uint8_t, N> pack_e4m3_u8(simd<half, N> x) {
    simd<half, N> c = es::max(es::min(x, simd<half, N>(half(448.0f))), simd<half, N>(half(-448.0f)));
    simd<Word, N> bits = c.template bit_cast_view<Word>().read();
    simd<Word, N> mag = bits & Word(0x7fff);
    const simd<Word, N> sign8 = (bits >> 8) & Word(0x80);
    simd<Word, N> code = ((mag + Word(0x3f) + ((mag >> 7) & Word(1))) >> 7) - Word(64);
    simd<half, N> absc = mag.template bit_cast_view<half>().read();
    simd<half, N> s0 = absc + simd<half, N>(half(2.0f));
    const simd<Word, N> sub_code = s0.template bit_cast_view<Word>().read() & Word(0x000f);
    code.merge(sub_code, mag < Word(0x2400));
    return simd<uint8_t, N>(sign8 | code);
}

template<int N>
ESIMD_INLINE simd<half, N> unpack_e4m3_u8(simd<uint8_t, N> b) {
    const simd<Word, N> w = b;
    const simd<Word, N> mag_raw = (w & Word(0x007f)) << 7;
    simd<Word, N> mag_bits = mag_raw + Word(0x2000);
    simd<half, N> sub_h = ee::fma(mag_bits.template bit_cast_view<half>().read(),
                                  simd<half, N>(half(2.0f)), simd<half, N>(half(-0.015625f)));
    mag_bits.merge(sub_h.template bit_cast_view<Word>().read(), mag_raw < Word(0x0400));
    simd<Word, N> out = mag_bits | ((w << 8) & Word(0x8000));
    return out.template bit_cast_view<half>().read();
}


ESIMD_INLINE void store_c32_u8(half* base, unsigned row, H128 left, H128 right) {
    auto ul = pack_e4m3_u8(left);
    auto ur = pack_e4m3_u8(right);
    auto pl = ul.bit_cast_view<uint32_t>().read();
    auto pr = ur.bit_cast_view<uint32_t>().read();
    simd<uint32_t, 64> buf;
    auto mat = buf.bit_cast_view<uint32_t, 8, 8>();
    mat.select<8, 1, 4, 1>(0, 0) = pl.bit_cast_view<uint32_t, 8, 4>().read();
    mat.select<8, 1, 4, 1>(0, 4) = pr.bit_cast_view<uint32_t, 8, 4>().read();
    auto* dst = reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(base) + size_t(row) * 32u);
    es::block_store<uint32_t, 64>(dst, buf, stream_store64);
}

ESIMD_INLINE void load_c32_u8(const half* base, unsigned row, H128& left, H128& right) {
    const auto* src = reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(base) + size_t(row) * 32u);
    auto buf = es::block_load<uint32_t, 64>(src, cached_align64);
    auto mat = buf.bit_cast_view<uint32_t, 8, 8>();
    simd<uint32_t, 32> pl = mat.select<8, 1, 4, 1>(0, 0).read();
    simd<uint32_t, 32> pr = mat.select<8, 1, 4, 1>(0, 4).read();
    left  = unpack_e4m3_u8(pl.bit_cast_view<uint8_t>().read());
    right = unpack_e4m3_u8(pr.bit_cast_view<uint8_t>().read());
}

template<int Pitch>
ESIMD_INLINE void store_c_u8(half* base, unsigned row, unsigned col, H128 c) {
    auto u = pack_e4m3_u8(c);
    auto w = u.template bit_cast_view<uint32_t>().read();
    auto* dst = reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(base) + size_t(row) * Pitch);
    es::store_2d<uint32_t, 4, 8>(dst, Pitch - 1, 15, Pitch - 1, col / 4, 0, w, stream_store);
}

template<int Pitch>
ESIMD_INLINE void store_c_u8_pair(half* base, unsigned row, unsigned col, H128 left, H128 right) {
    auto ul = pack_e4m3_u8(left);
    auto ur = pack_e4m3_u8(right);
    auto pl = ul.template bit_cast_view<uint32_t>().read();
    auto pr = ur.template bit_cast_view<uint32_t>().read();
    simd<uint32_t, 64> buf;
    auto mat = buf.template bit_cast_view<uint32_t, 8, 8>();
    mat.select<8, 1, 4, 1>(0, 0) = pl.template bit_cast_view<uint32_t, 8, 4>().read();
    mat.select<8, 1, 4, 1>(0, 4) = pr.template bit_cast_view<uint32_t, 8, 4>().read();
    auto* dst = reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(base) + size_t(row) * Pitch);
    es::store_2d<uint32_t, 8, 8>(dst, Pitch - 1, 15, Pitch - 1, col / 4, 0, buf, stream_store);
}

template<int Pitch>
ESIMD_INLINE void store_zero_u8_pair(half* base, unsigned row, unsigned col) {
    simd<uint32_t, 64> buf(0);
    auto* dst = reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(base) + size_t(row) * Pitch);
    es::store_2d<uint32_t, 8, 8>(dst, Pitch - 1, 15, Pitch - 1, col / 4, 0, buf, stream_store);
}

template<int Pitch>
ESIMD_INLINE H128 load_a_u8(const half* base, unsigned row, unsigned col) {
    const auto* src = reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(base) + size_t(row) * Pitch);
    auto w = es::load_2d<uint32_t, 4, 8>(src, Pitch - 1, 15, Pitch - 1, col / 4, 0, cached);
    return unpack_e4m3_u8(w.template bit_cast_view<uint8_t>().read());
}

template<int Pitch>
ESIMD_INLINE H256 load_a16_u8(const half* base, unsigned row, unsigned col) {
    const auto* src = reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(base) + size_t(row) * Pitch);
    auto w = es::load_2d<uint32_t, 4, 16>(src, Pitch - 1, 31, Pitch - 1, col / 4, 0, cached);
    return unpack_e4m3_u8(w.template bit_cast_view<uint8_t>().read());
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

ESIMD_INLINE H128 broadcast_rows(const simd<half,8>& scalars) {
    H128 out;
    #pragma unroll
    for (unsigned i=0;i<8;++i)
        out.select<16,1>(i*16)=scalars.replicate_w<16,1>(i);
    return out;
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
    const H128 gain = broadcast_rows(inv);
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

ESIMD_INLINE WeightPair unpack_pair(U8Pair raw){
    return {unpack_weight_u8(raw.left),unpack_weight_u8(raw.right)};
}
template<int N>
ESIMD_INLINE WeightPair weight_pair_fp16(const half* w, unsigned n, unsigned k) {
    return {load_weight_fp16<N>(w,n,k),load_weight_fp16<N>(w,n+16,k)};
}

template<int MBlocks>
struct DenseTile { F128 left[MBlocks], right[MBlocks]; };

constexpr unsigned aligned_items(unsigned rows,unsigned tile,unsigned local) {
    return ((rows+tile*local-1)/(tile*local))*local;
}

// floor(2^32/d) estimates the quotient to within one for all u32 inputs.
struct RowDivisor {
    unsigned width,reciprocal;
    explicit RowDivisor(unsigned n):width(n),reciprocal(unsigned((uint64_t(1)<<32)/n)) {}
    ESIMD_INLINE unsigned quotient(unsigned value) const {
        if(width==1) return value;
        const unsigned q=unsigned((uint64_t(value)*reciprocal)>>32);
        return q+unsigned(value-q*width>=width);
    }
};

ESIMD_INLINE unsigned clamp_rows(unsigned row,unsigned last_row) {
    return es::min(row,last_row);
}

template<int K, int MBlocks>
ESIMD_INLINE void dense_beat(DenseTile<MBlocks>& tile,const half* x,
                              unsigned m,unsigned k,const WeightPair& weights,unsigned active_rows) {
    H128 a[MBlocks];
    #pragma unroll
    for(int i=0;i+1<MBlocks;i+=2){
        auto pair=es::load_2d<half,16,16>(x+(active_rows ? clamp_rows(m+8*i,active_rows-16) : m+8*i)*K,K*2-1,15,K*2-1,k,0,cached);
        a[i]=pair.template select<128,1>(0);a[i+1]=pair.template select<128,1>(128);
    }
    #pragma unroll
    for(int i=0;i<(MBlocks/2)*2;++i) tile.left[i]=dot(tile.left[i],a[i],weights.left);
    #pragma unroll
    for(int i=0;i<(MBlocks/2)*2;++i) tile.right[i]=dot(tile.right[i],a[i],weights.right);
    if constexpr (MBlocks%2) {
        const auto a=load_a<K>(x,clamp_rows(m+8*(MBlocks-1),active_rows-8),k);
        tile.left[MBlocks-1]=dot(tile.left[MBlocks-1],a,weights.left);
        tile.right[MBlocks-1]=dot(tile.right[MBlocks-1],a,weights.right);
    }
}

template<int K,int N,bool Compressed=true,int MBlocks>
ESIMD_INLINE void accumulate(DenseTile<MBlocks>& tile,const half* x,const half* w,
                             unsigned m,unsigned n,unsigned active_rows=0) {
    if constexpr (!Compressed) {
        auto current=weight_pair_fp16<N>(w,n,0);
        #pragma unroll 2
        for(unsigned k=0;k<K;k+=16){
            const unsigned next=(k+16)%K;
            const auto following=weight_pair_fp16<N>(w,n,next);
            prefetch_weight_fp16<N>(w,n,(k+64)%K);
            prefetch_weight_fp16<N>(w,n+16,(k+64)%K);
            dense_beat<K>(tile,x,m,k,current,active_rows);
            current=following;
        }
    } else if constexpr (MBlocks==4) {
        constexpr bool SW=(K>=1024 && N>=1024);
        // Eight live accumulators leave room for two compressed K16 stages.
        auto current=load_raw_pair<N,SW>(w,n,0);
        #pragma unroll 1
        for(unsigned k=0;k<K-32;k+=32){
            auto next=load_raw_pair<N,SW>(w,n,k+16);
            if(k+64<K){
                prefetch_weight_u8<N,SW>(w,n,k+64);
                prefetch_weight_u8<N,SW>(w,n+16,k+64);
            }
            dense_beat<K>(tile,x,m,k,unpack_pair(current),active_rows);
            if(k+80<K){
                prefetch_weight_u8<N,SW>(w,n,k+80);
                prefetch_weight_u8<N,SW>(w,n+16,k+80);
            }
            current=load_raw_pair<N,SW>(w,n,k+32);
            dense_beat<K>(tile,x,m,k+16,unpack_pair(next),active_rows);
        }
        auto last=load_raw_pair<N,SW>(w,n,K-16);
        dense_beat<K>(tile,x,m,K-32,unpack_pair(current),active_rows);
        dense_beat<K>(tile,x,m,K-16,unpack_pair(last),active_rows);
    } else {
        static_assert(K%64==0);
        constexpr bool SW=(K>=1024 && N>=1024);
        auto a=load_raw_pair<N,SW>(w,n,0),b=load_raw_pair<N,SW>(w,n,16);
        #pragma unroll 1
        for(unsigned k=0;k<K-64;k+=64){
            auto c=load_raw_pair<N,SW>(w,n,k+32),d=load_raw_pair<N,SW>(w,n,k+48);
            prefetch_weight_u8<N,SW>(w,n,k+64);
            prefetch_weight_u8<N,SW>(w,n+16,k+64);
            dense_beat<K>(tile,x,m,k,unpack_pair(a),active_rows);
            prefetch_weight_u8<N,SW>(w,n,k+80);
            prefetch_weight_u8<N,SW>(w,n+16,k+80);
            dense_beat<K>(tile,x,m,k+16,unpack_pair(b),active_rows);
            a=load_raw_pair<N,SW>(w,n,k+64);
            prefetch_weight_u8<N,SW>(w,n,k+96);
            prefetch_weight_u8<N,SW>(w,n+16,k+96);
            dense_beat<K>(tile,x,m,k+32,unpack_pair(c),active_rows);
            b=load_raw_pair<N,SW>(w,n,k+80);
            prefetch_weight_u8<N,SW>(w,n,k+112);
            prefetch_weight_u8<N,SW>(w,n+16,k+112);
            dense_beat<K>(tile,x,m,k+48,unpack_pair(d),active_rows);
        }
        dense_beat<K>(tile,x,m,K-64,unpack_pair(a),active_rows);
        auto c=load_raw_pair<N,SW>(w,n,K-32);
        dense_beat<K>(tile,x,m,K-48,unpack_pair(b),active_rows);
        auto d=load_raw_pair<N,SW>(w,n,K-16);
        dense_beat<K>(tile,x,m,K-32,unpack_pair(c),active_rows);
        dense_beat<K>(tile,x,m,K-16,unpack_pair(d),active_rows);
    }
}

constexpr auto cached_scale = es::properties{es::alignment<32>,
    es::cache_hint_L1<es::cache_hint::cached>,es::cache_hint_L2<es::cache_hint::cached>};

template<int N>
ESIMD_INLINE H256 load_skip(const half* skip,unsigned m,unsigned n) {
    return es::load_2d<half,16,16>(skip+m*N,N*2-1,15,N*2-1,n,0,cached);
}

template<int Kind,int MBlocks>
ESIMD_INLINE void dense_tile(const half* x,const half* w,const half* skip,const half* scale,
                             half* out,unsigned m,unsigned n,unsigned active_rows) {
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
                H256 seed = load_skip<N>(skip,clamp_rows(m+8*i,active_rows-16),col)*gain;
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
    accumulate<K,N>(tile,x,w,m,n,active_rows);
    #pragma unroll
    for (int i=0;i<MBlocks;++i) {
        if(m+8*i>=active_rows) continue;
        H128 left = tile.left[i], right = tile.right[i];
        if constexpr (Kind==0) {
            left = cubic(left);
            right = cubic(right);
        }
        left = quant_e4m3(left);
        right = quant_e4m3(right);
        store_c<N>(out,m+8*i,n,left);
        store_c<N>(out,m+8*i,n+16,right);
    }
}

template<unsigned GroupN>
ESIMD_INLINE void swizzle_mn(unsigned gm,unsigned gn,unsigned Gm,unsigned Gn,
                             unsigned& om,unsigned& on) {
    const unsigned flat=gm*Gn+gn;
    const unsigned tiles_in_super=Gm*GroupN;
    const unsigned super=flat/tiles_in_super;
    const unsigned rem=flat-super*tiles_in_super;
    const unsigned n_base=super*GroupN;
    const unsigned cur_gn=(n_base+GroupN<=Gn)?GroupN:(Gn-n_base);
    om=rem/cur_gn;
    on=n_base+(rem-om*cur_gn);
}

template<int Kind> class Dense;
template<int Kind>
void dense(StageQueue& q,const half* x,const half* w,const half* skip,const half* scale,
           half* out,unsigned active_rows) {
    static_assert(Kind==0 || Kind==3 || Kind==4);
    constexpr int N=Kind==0 ? 4096 : 512;
    constexpr unsigned rows=32;
    q.parallel_for<Dense<Kind>>(sycl::nd_range<2>{{aligned_items(active_rows,rows,3),N/32},{3u,2u}},small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        if constexpr (Kind==0) {
            unsigned om=it.get_group(0),on=it.get_group(1);
            if(it.get_group_range(0)>=8u) swizzle_mn<4>(om,on,it.get_group_range(0),it.get_group_range(1),om,on);
            const unsigned m=(om*3u+it.get_local_id(0))*rows,n=(on*2u+it.get_local_id(1))*32;
            if(m>=active_rows) return;
            dense_tile<Kind,4>(x,w,nullptr,nullptr,out,m,n,active_rows);
        } else {
            const unsigned m=it.get_global_id(0)*rows, n=it.get_global_id(1)*32;
            if(m>=active_rows) return;
            dense_tile<Kind,4>(x,w,skip,scale,out,m,n,active_rows);
        }
    });
}

template<int K,int Blocks>
ESIMD_INLINE void dense_n16_beat(F128 (&acc)[Blocks],const half* x,unsigned m,unsigned k,const H256& weight,unsigned active_rows) {
    #pragma unroll
    for (int i=0;i<Blocks;i+=2) {
        auto a = es::load_2d<half,16,16>(x+clamp_rows(m+8*i,active_rows-16)*K,K*2-1,15,K*2-1,k,0,cached);
        const H128 top = a.template select<128,1>(0);
        const H128 bottom = a.template select<128,1>(128);
        acc[i] = dot(acc[i],top,weight);
        acc[i+1] = dot(acc[i+1],bottom,weight);
    }
}

template<int Kind,int Rows> class DenseN16;
template<int Kind,int Rows=32>
void dense_n16(StageQueue& q,const half* x,const half* w,const half* skip,const half* scale,
               half* out,unsigned active_rows) {
    static_assert(Kind==1 || Kind==2);
    constexpr int K=Kind==1 ? 4096 : 1024;
    constexpr int N=1024;
    constexpr int Blocks=Rows/8;
    q.parallel_for<DenseN16<Kind,Rows>>(sycl::nd_range<2>{{aligned_items(active_rows,Rows,Rows==16?2:3),N/32},{Rows==16?2u:3u,Rows==16?4u:2u}},small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        constexpr unsigned lm=(Rows==16)?2u:3u;
        constexpr unsigned ln=(Rows==16)?4u:2u;
        unsigned om=it.get_group(0),on=it.get_group(1);
        if(it.get_group_range(0)>=8u) swizzle_mn<4>(om,on,it.get_group_range(0),it.get_group_range(1),om,on);
        const unsigned m=(om*lm+it.get_local_id(0))*Rows,n=(on*ln+it.get_local_id(1))*32;
        if(m>=active_rows) return;
        DenseTile<Blocks> tile;
        #pragma unroll
        for(unsigned i=0;i<Blocks;++i){ tile.left[i]=0; tile.right[i]=0; }
        accumulate<K,N>(tile,x,w,m,n,active_rows);
        auto scale32=es::block_load<half,32>(scale+n,cached_scale);
        const F128 gl=scale32.template select<16,1>(0).read().replicate_w<8,16>(0);
        const F128 gr=scale32.template select<16,1>(16).read().replicate_w<8,16>(0);
        #pragma unroll
        for (int i=0;i<Blocks;i+=2) {
            if(m+8*i>=active_rows) continue;
            const unsigned rsrc=clamp_rows(m+8*i,active_rows-16);
            {
                H256 rl=load_skip<N>(skip,rsrc,n);
                const F128 top=rl.select<128,1>(0).read();
                const F128 bot=rl.select<128,1>(128).read();
                store_c<N>(out,m+8*i,n,quant_e4m3(H128(ee::fma(gl,top,tile.left[i]))));
                if(m+8*i+8<active_rows)
                    store_c<N>(out,m+8*i+8,n,quant_e4m3(H128(ee::fma(gl,bot,tile.left[i+1]))));
            }
            {
                H256 rr=load_skip<N>(skip,rsrc,n+16);
                const F128 top=rr.select<128,1>(0).read();
                const F128 bot=rr.select<128,1>(128).read();
                store_c<N>(out,m+8*i,n+16,quant_e4m3(H128(ee::fma(gr,top,tile.right[i]))));
                if(m+8*i+8<active_rows)
                    store_c<N>(out,m+8*i+8,n+16,quant_e4m3(H128(ee::fma(gr,bot,tile.right[i+1]))));
            }
        }
    });
}
