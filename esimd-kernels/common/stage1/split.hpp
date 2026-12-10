#pragma once

template<int Rows> class SplitL0;
template<int Rows>
void split_l0(StageQueue& q, const half* x, const half* w0, const half* w1,
              const half* w2, half* f) {
    static_assert(Rows == 8);
    constexpr int Blocks = Rows / 8;
    q.parallel_for<SplitL0<Rows>>(sycl::nd_range<1>{(split_rows / Rows) * 8, 8}, small_grf,
      [=](sycl::nd_item<1> it) SYCL_ESIMD_KERNEL {
        const unsigned tile = it.get_global_linear_id();
        const unsigned m = tile / 8 * Rows, n = tile % 8 * 64;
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
                    es::prefetch<uint64_t,64>(
                        reinterpret_cast<const uint64_t*>(w0 + ((k + 32) & 511) * 512 + (n + 16*j) * 16),
                        cached);
                H128 a[Blocks];
                a[0] = load_a<512>(x,m,k);
                #pragma unroll
                for (int j = 0; j < 4; ++j) {
                    const auto weight = load_weight<512>(w0,n+16*j,k);
                    #pragma unroll
                    for (int i = 0; i < Blocks; ++i)
                        projected[i][j] = dot(projected[i][j],a[i],weight);
                }
            }
            #pragma unroll
            for (int i = 0; i < Blocks; ++i)
                #pragma unroll
                for (int j = 0; j < 4; ++j) input[i][j] = projected[i][j];
        }
        F128 result[Blocks][4];
        #pragma unroll
        for (int i = 0; i < Blocks; ++i)
            #pragma unroll
            for (int j = 0; j < 4; ++j) result[i][j] = 0;
        for (unsigned k = 0; k < 256; k += 16) {
            F128 expand[Blocks];
            #pragma unroll
            for (int i = 0; i < Blocks; ++i) expand[i] = 0;
            #pragma unroll
            for (int j = 0; j < 4; ++j) {
                const auto weight = load_weight<2048>(w1,4*n+k,16*j);
                #pragma unroll
                for (int i = 0; i < Blocks; ++i)
                    expand[i] = dot(expand[i],input[i][j],weight);
            }
            H128 hidden[Blocks];
            #pragma unroll
            for (int i = 0; i < Blocks; ++i) hidden[i] = cubic(H128(expand[i]));
            #pragma unroll
            for (int j = 0; j < 4; ++j) {
                const auto weight = load_weight<512>(w2,n+16*j,k);
                #pragma unroll
                for (int i = 0; i < Blocks; ++i)
                    result[i][j] = dot(result[i][j],hidden[i],weight);
            }
        }
        #pragma unroll
        for (int i = 0; i < Blocks; ++i)
            #pragma unroll
            for (int j = 0; j < 4; ++j)
                store_c<512>(f,m+8*i,n+16*j,H128(result[i][j]));
    });
}

ESIMD_INLINE unsigned window_tile(unsigned win, unsigned slot) {
    return (2 * (win / 6) + slot / 2) * 11 + 2 * (win % 6) + slot % 2;
}

ESIMD_INLINE bool window_valid(unsigned win, unsigned slot) {
    return 2 * (win % 6) + slot % 2 < 11;
}

constexpr unsigned split_window_count = 18;
constexpr unsigned split_window_rows = 64;

ESIMD_INLINE simd<half,64> split_probability_pairs(H128 p) {
    auto rows = p.bit_cast_view<half,8,16>();
    return rows.select<8,1,8,1>(0,0).read() + rows.select<8,1,8,1>(0,8).read();
}

ESIMD_INLINE H128 split_probability_gain(simd<half,64> part) {
    // The frozen balanced even/odd tree rounds each half add.
    const simd<half,8> even=(part.select<8,8>(0)+part.select<8,8>(2))
                           +(part.select<8,8>(4)+part.select<8,8>(6));
    const simd<half,8> odd=(part.select<8,8>(1)+part.select<8,8>(3))
                          +(part.select<8,8>(5)+part.select<8,8>(7));
    simd<half,8> inv=es::inv(es::max(simd<float,8>(even+odd),simd<float,8>(6.103515625e-05f)));
    simd<unsigned,128> lane(0,1);
    return inv.iselect<128>(simd<Word,128>(lane/16));
}

class SplitL2Legacy;
void split_l2_legacy(StageQueue& q, const half* y, const half* w, const float* aux, half* t) {
    constexpr unsigned wg = 12;
    q.parallel_for<SplitL2Legacy>(sycl::nd_range<1>{split_window_count * 16 * wg, wg}, small_grf,
      [=](sycl::nd_item<1> it) SYCL_ESIMD_KERNEL {
        es::slm_init<12288>();
        const unsigned id = it.get_local_linear_id(), g = it.get_group_linear_id();
        const unsigned win = g / 16, head = g % 16, m = id % 8 * 8;
        constexpr unsigned q_s = 0, k_s = 64 * 32, v_s = 2 * 64 * 32;
        const unsigned kind = id % 3, slot = id / 3;
        const unsigned tile = window_tile(win,slot) * 16;
        DenseTile<2> projected;
        #pragma unroll
        for (int i = 0; i < 2; ++i) { projected.left[i] = 0; projected.right[i] = 0; }
        if (window_valid(win,slot)) accumulate<512,1536>(projected,y,w,tile,head*96+kind*32);
        #pragma unroll
        for (unsigned i = 0; i < 2; ++i) {
            H128 left = projected.left[i], right = projected.right[i];
            norm32<false>(left,right,kind,half(aux[65536+head]));
            const unsigned offset = slot * 16 + i * 8;
            if (kind == 0) {
                store_kv(q_s,offset,0,left); store_kv(q_s,offset,16,right);
            } else {
                store_kv(kind==1?k_s:v_s,offset,0,left);
                store_kv(kind==1?k_s:v_s,offset,16,right);
            }
        }
        es::fence<es::fence_mask::local_barrier>();
        es::barrier();
        if (id >= 8 || !window_valid(win,m/16)) return;
        const auto qa0 = load_kv(q_s,m,0), qa1 = load_kv(q_s,m,16);
        H128 probabilities[4];
        simd<half,64> part(half(0));
        #pragma unroll
        for (unsigned kb = 0; kb < 64; kb += 16) {
            const auto raw = dot(dot(F128(0),qa0,slm_b<true>(k_s,kb,0)),
                                       qa1,slm_b<true>(k_s,kb,16));
            const auto bias = es::load_2d<float,16,8>(aux+head*4096,255,63,255,kb,m,cached);
            const auto p = attention_exp<false>(H128(raw+bias));
            part = part + split_probability_pairs(p);
            probabilities[kb/16] = p;
        }
        const auto scale = split_probability_gain(part);
        #pragma unroll
        for (unsigned kb = 0; kb < 64; kb += 16) probabilities[kb/16] *= scale;
        F128 a(0), b(0);
        #pragma unroll
        for (unsigned kb = 0; kb < 64; kb += 16) {
            const H128 p = probabilities[kb/16];
            a = dot(a,p,slm_b<false>(v_s,kb,0));
            b = dot(b,p,slm_b<false>(v_s,kb,16));
        }
        const unsigned row = window_tile(win,m/16) * 16 + m % 16;
        store_c<512>(t,row,head*32,H128(a));
        store_c<512>(t,row,head*32+16,H128(b));
    });
}
