#pragma once

template<bool L2Bypass> class VitQkv;
template<bool L2Bypass = false>
void vit_qkv(StageQueue& q, const half* y, const half* w, const float* scale, half* qkv) {
    static_assert(!L2Bypass);
    q.parallel_for<VitQkv<L2Bypass>>(sycl::nd_range<2>{{vit_rows/32,96},{3,2}},small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        const unsigned m = it.get_global_id(0) * 32, n = it.get_global_id(1) * 32;
        DenseTile<4> tile;
        #pragma unroll
        for (int i = 0; i < 4; ++i) { tile.left[i] = 0; tile.right[i] = 0; }
        accumulate<1024,3072>(tile,y,w,m,n);
        #pragma unroll
        for (unsigned i = 0; i < 4; ++i) {
            H128 left = tile.left[i], right = tile.right[i];
            norm32<true>(left,right,n/1024,half(scale[n%1024/32]));
            store_c<3072>(qkv,m+8*i,n,left);
            store_c<3072>(qkv,m+8*i,n+16,right);
        }
    });
}

template<int Rows> class VitAttn;
template<int Rows>
void vit_attn(StageQueue& q, const half* qkv, half* ctx) {
    static_assert(Rows == 16);
    constexpr int Blocks = Rows / 8;
    q.parallel_for<VitAttn<Rows>>(sycl::nd_range<2>{{vit_rows/Rows,32},{2,2}},small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        const unsigned m = it.get_global_id(0) * Rows, n = it.get_global_id(1) * 32;
        H128 q0[Blocks], q1[Blocks];
        F128 c0[Blocks], c1[Blocks];
        simd<half,8> den[Blocks];
        simd<half,64> part[Blocks];
        #pragma unroll
        for (int i = 0; i < Blocks; ++i) {
            q0[i] = load_a<3072>(qkv,m+8*i,n);
            q1[i] = load_a<3072>(qkv,m+8*i,n+16);
            c0[i] = 0;
            c1[i] = 0;
            den[i] = half(0);
            part[i] = half(0);
        }
        #pragma unroll 1
        for (unsigned step = 0; step < 20; ++step) {
            H128 prob[Blocks];
            if (step < 18) {
                const auto* keys = qkv + step*16*3072 + 1024 + n;
                const auto k = load_attn_keys<3072>(keys);
                F128 score[Blocks];
                #pragma unroll
                for (int i = 0; i < Blocks; ++i)
                    score[i] = dot(dot(F128(0),q0[i],k.left),q1[i],k.right);
                #pragma unroll
                for (int i = 0; i < Blocks; ++i)
                    prob[i] = attention_exp<true>(H128(score[i]));
                const auto* values = qkv + step*16*3072 + 2048 + n;
                const auto v = load_attn_values<3072>(values);
                #pragma unroll
                for (int i = 0; i < Blocks; ++i) {
                    c0[i] = dot(c0[i],prob[i],v.left);
                    c1[i] = dot(c1[i],prob[i],v.right);
                }
            } else {
                #pragma unroll
                for (int i = 0; i < Blocks; ++i)
                    prob[i] = attention_exp<true>(H128(half(0)));
            }
            #pragma unroll
            for (int i = 0; i < Blocks; ++i) {
                auto rows = prob[i].template bit_cast_view<half,8,16>();
                const auto pairs = rows.template select<8,1,8,1>(0,0).read()
                                 + rows.template select<8,1,8,1>(0,8).read();
                part[i] = step%4 == 0 ? pairs : part[i]+pairs;
                if (step%4 == 3) {
                    auto even = part[i].template select<8,8>(0)+part[i].template select<8,8>(2);
                    auto odd = part[i].template select<8,8>(1)+part[i].template select<8,8>(3);
                    even += part[i].template select<8,8>(4);
                    odd += part[i].template select<8,8>(5);
                    even += part[i].template select<8,8>(6);
                    odd += part[i].template select<8,8>(7);
                    den[i] += even+odd;
                }
            }
        }
        const auto zero = attention_exp<true>(simd<half,8>(half(0)));
        const half pad = half(32.f*float(half(zero[0])));
        simd<Word,128> lanes(0,1);
        #pragma unroll
        for (int i = 0; i < Blocks; ++i) {
            simd<float,8> delta = den[i]-pad;
            simd<half,8> inv = es::inv(es::max(delta,simd<float,8>(6.198883056640625e-05f)));
            const H128 gain = inv.iselect<128>(simd<Word,128>(lanes/16));
            store_c<1024>(ctx,m+8*i,n,H128(H128(c0[i])*gain));
            store_c<1024>(ctx,m+8*i,n+16,H128(H128(c1[i])*gain));
        }
    });
}
