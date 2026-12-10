#pragma once

template<bool L2Bypass> class VitQkv;
template<bool L2Bypass = false>
void vit_qkv(StageQueue& q, const half* y, const half* w, const float* scale, half* qkv,unsigned vit_rows) {
    static_assert(!L2Bypass);
    q.parallel_for<VitQkv<L2Bypass>>(sycl::nd_range<2>{{aligned_items(vit_rows,32,2),96},{2,4}},small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        unsigned om=it.get_group(0),on=it.get_group(1);
        if(it.get_group_range(0)>=12u) swizzle_mn<4>(om,on,it.get_group_range(0),it.get_group_range(1),om,on);
        const unsigned m=(om*2u+it.get_local_id(0))*32,n=(on*4u+it.get_local_id(1))*32;
        if(m>=vit_rows) return;
        DenseTile<4> tile;
        #pragma unroll
        for (int i = 0; i < 4; ++i) { tile.left[i] = 0; tile.right[i] = 0; }
        accumulate<1024,3072>(tile,y,w,m,n,vit_rows);
        #pragma unroll
        for (unsigned i = 0; i < 4; ++i) {
            if(m+8*i>=vit_rows) continue;
            H128 left = tile.left[i], right = tile.right[i];
            norm32<true>(left,right,n/1024,half(scale[n%1024/32]));
            left = quant_e4m3(left);
            right = quant_e4m3(right);
            store_c<3072>(qkv,m+8*i,n,left);
            store_c<3072>(qkv,m+8*i,n+16,right);
        }
    });
}

template<int Rows> class VitAttn;
template<int Rows>
void vit_attn(StageQueue& q, const half* qkv, half* ctx,unsigned vit_rows,unsigned vit_padded_rows) {
    static_assert(Rows == 16 || Rows == 8);
    constexpr int Blocks = Rows / 8;
    q.parallel_for<VitAttn<Rows>>(sycl::nd_range<2>{{aligned_items(vit_rows,Rows,Rows==8?4:2),32},{Rows==8?4u:2u,2}},small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        const unsigned m = it.get_global_id(0) * Rows, n = it.get_global_id(1) * 32;
        if(m>=vit_rows) return;
        const unsigned valid_steps=vit_rows/16,total_steps=vit_padded_rows/16;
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
        const auto padding_probability=attention_exp<true>(H128(half(0)));
        auto keys=load_attn_keys<3072>(qkv+1024+n);
        auto values=load_attn_values<3072>(qkv+2048+n);

        #pragma unroll 1
        for (unsigned step = 0; step < total_steps; ++step) {
            H128 prob[Blocks];
            if (step < valid_steps) {
                const auto k=keys,v=values;
                F128 score[Blocks];
                #pragma unroll
                for (int i = 0; i < Blocks; ++i)
                    score[i] = dot(dot(F128(0),q0[i],k.left),q1[i],k.right);
                if(step+1<valid_steps) keys=load_attn_keys<3072>(qkv+(step+1)*16*3072+1024+n);
                #pragma unroll
                for (int i = 0; i < Blocks; ++i)
                    prob[i] = attention_exp<true>(H128(score[i]));
                #pragma unroll
                for (int i = 0; i < Blocks; ++i) {
                    const H128 pq = quant_e4m3(prob[i]);
                    c0[i] = dot(c0[i],pq,v.left);
                    c1[i] = dot(c1[i],pq,v.right);
                }
                if(step+1<valid_steps) values=load_attn_values<3072>(qkv+(step+1)*16*3072+2048+n);
            } else {
                #pragma unroll
                for (int i = 0; i < Blocks; ++i)
                    prob[i] = padding_probability;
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
        const half pad = half(float(vit_padded_rows-vit_rows)*float(half(padding_probability[0])));
        #pragma unroll
        for (int i = 0; i < Blocks; ++i) {
            simd<float,8> delta = den[i]-pad;
            simd<half,8> inv = es::inv(es::max(delta,simd<float,8>(6.198883056640625e-05f)));
            const H128 gain = broadcast_rows(inv);
            store_c<1024>(ctx,m+8*i,n,quant_e4m3(H128(H128(c0[i])*gain)));
            store_c<1024>(ctx,m+8*i,n+16,quant_e4m3(H128(H128(c1[i])*gain)));
        }
    });
}
