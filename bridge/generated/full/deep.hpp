#pragma once
#include "bindings.hpp"
#include <type_traits>


ESIMD_INLINE unsigned deep_split_row(unsigned x,unsigned y,unsigned split_w) {
    return ((y/4)*(split_w/4)+x/4)*16+(y%4)*4+x%4;
}

ESIMD_INLINE int deep_shifted_tile(unsigned wx,unsigned wy,unsigned slot,unsigned split_w,unsigned split_h,int sx,int sy) {
    const int tx = 2*int(wx)+sx+int(slot%2);
    const int ty = 2*int(wy)+sy+int(slot/2);
    if (tx<0 || tx>=int(split_w/4) || ty<0 || ty>=int(split_h/4))
        return -1;
    return ty*int(split_w/4)+tx;
}

class DeepSplitShift;
class DeepSplitUnshift;

ESIMD_INLINE void deep_split_norm(H128& left,H128& right,unsigned kind,half scale) {
    if (kind==2) return;
    H128 aa=left*left,bb=right*right;
    // Both square products and their sum round separately in frozen K6.
    simd<Word,128> ab=aa.bit_cast_view<Word>().read() & Word(0x7fff);
    simd<Word,128> bb_bits=bb.bit_cast_view<Word>().read() & Word(0x7fff);
    H128 square=ab.bit_cast_view<half>().read()+bb_bits.bit_cast_view<half>().read();
    auto rows=square.bit_cast_view<half,8,16>();
    auto s8=rows.select<8,1,8,1>(0,0).read()+rows.select<8,1,8,1>(0,8).read();
    auto pair8=s8.bit_cast_view<half,8,8>();
    auto s4=pair8.select<8,1,4,1>(0,0).read()+pair8.select<8,1,4,1>(0,4).read();
    auto pair4=s4.bit_cast_view<half,8,4>();
    auto s2=pair4.select<8,1,2,1>(0,0).read()+pair4.select<8,1,2,1>(0,2).read();
    const simd<half,8> sums=s2.select<8,2>(0)+s2.select<8,2>(1);
    simd<half,8> inv=es::rsqrt(es::max(simd<float,8>(sums),simd<float,8>(6.198883056640625e-05f)));
    const H128 gain=broadcast_rows(inv);
    left*=gain;
    right*=gain;
    const H128 head_scale(kind==0?scale:half(1));
    left*=head_scale;
    right*=head_scale;
}

template<bool Shift>
inline void deep_split_l2(StageQueue& q,const half* y,const half* w,const float* aux,half* t,
                          unsigned window_x,unsigned window_y,int shift_x,int shift_y,unsigned split_w,unsigned split_h,
                          uint32_t const_mask=0) {
    constexpr unsigned wg=12;
    using Kernel=std::conditional_t<Shift,DeepSplitShift,DeepSplitUnshift>;
    const unsigned windows=window_x*window_y;
    const RowDivisor window_cols(window_x);
    q.parallel_for<Kernel>(sycl::nd_range<1>{windows*16*wg,wg},small_grf,
      [=](sycl::nd_item<1> it) SYCL_ESIMD_KERNEL {
        es::slm_init<12288>();
        const unsigned id=it.get_local_linear_id(),g=it.get_group_linear_id();
        const unsigned win=g/16,head=g%16,m=id%8*8;
        const unsigned wy=window_cols.quotient(win),wx=win-wy*window_x;
        const int sx=Shift ? shift_x : 0,sy=Shift ? shift_y : 0;
        constexpr unsigned q_s=0,k_s=64*32,v_s=2*64*32;
        const unsigned slot=(id*11)>>5,kind=id-3*slot;
        const int input_tile=deep_shifted_tile(wx,wy,slot,split_w,split_h,sx,sy);
        if (((const_mask >> head) & 1u) != 0u) {
            if (kind == 2) {
                DenseTile<2> projected;
                #pragma unroll
                for (int i=0;i<2;++i) { projected.left[i]=0; projected.right[i]=0; }
                if (input_tile>=0)
                    accumulate<512,1536,false>(projected,y,w,unsigned(input_tile)*16,head*96+64);
                H128 l0=quant_e4m3(H128(projected.left[0])),r0=quant_e4m3(H128(projected.right[0])),l1=quant_e4m3(H128(projected.left[1])),r1=quant_e4m3(H128(projected.right[1]));
                simd<float,16> sl(0.f),sr(0.f);
                #pragma unroll
                for (unsigned r=0;r<8;++r) {
                    sl+=simd<float,16>(l0.select<16,1>(r*16).read())+simd<float,16>(l1.select<16,1>(r*16).read());
                    sr+=simd<float,16>(r0.select<16,1>(r*16).read())+simd<float,16>(r1.select<16,1>(r*16).read());
                }
                es::slm_block_store<float,16>(slot*128,sl);
                es::slm_block_store<float,16>(slot*128+64,sr);
            }
            es::fence<es::fence_mask::local_barrier>();
            es::barrier();
            if (id>=8) return;
            const int tile=deep_shifted_tile(wx,wy,m/16,split_w,split_h,sx,sy);
            if (tile<0) return;
            simd<float,16> sl(0.f),sr(0.f);
            #pragma unroll
            for (unsigned s=0;s<4;++s) {
                sl+=es::slm_block_load<float,16>(s*128);
                sr+=es::slm_block_load<float,16>(s*128+64);
            }
            const simd<half,16> ml=quant_e4m3(simd<half,16>(sl*0.015625f)),mr=quant_e4m3(simd<half,16>(sr*0.015625f));
            const H128 out_l=ml.replicate_w<8,16>(0),out_r=mr.replicate_w<8,16>(0);
            const unsigned row=unsigned(tile)*16+m%16;
            store_c<512>(t,row,head*32,out_l);
            store_c<512>(t,row,head*32+16,out_r);
            return;
        }
        DenseTile<2> projected;
        #pragma unroll
        for (int i=0;i<2;++i) { projected.left[i]=0; projected.right[i]=0; }
        if (input_tile>=0)
            accumulate<512,1536,false>(projected,y,w,unsigned(input_tile)*16,head*96+kind*32);

        H128 l0=projected.left[0],r0=projected.right[0],l1=projected.left[1],r1=projected.right[1];
        const half gain=half(aux[65536+head]);
        deep_split_norm(l0,r0,kind,gain);
        deep_split_norm(l1,r1,kind,gain);
        l0=quant_e4m3(l0); r0=quant_e4m3(r0);
        l1=quant_e4m3(l1); r1=quant_e4m3(r1);
        if(kind==0){
            store_kv(q_s,slot*16,0,l0); store_kv(q_s,slot*16,16,r0);
            store_kv(q_s,slot*16+8,0,l1); store_kv(q_s,slot*16+8,16,r1);
        }else if(kind==1){
            window_attention::store_key_panel(k_s,slot*16,0,l0,l1);
            window_attention::store_key_panel(k_s,slot*16,16,r0,r1);
        }else{
            store_kv(v_s,slot*16,0,window_attention::pack_value_rows(l0));
            store_kv(v_s,slot*16,16,window_attention::pack_value_rows(r0));
            store_kv(v_s,slot*16+8,0,window_attention::pack_value_rows(l1));
            store_kv(v_s,slot*16+8,16,window_attention::pack_value_rows(r1));
        }
        es::fence<es::fence_mask::local_barrier>();
        es::barrier();
        if(id>=8) return;
        const int tile=deep_shifted_tile(wx,wy,m/16,split_w,split_h,sx,sy);
        if(tile<0) return;
        const auto ctx=window_attention::attend_local(m,load_kv(q_s,m,0),load_kv(q_s,m,16),aux+head*4096,k_s,v_s);
        const unsigned row=unsigned(tile)*16+m%16;
        store_c<512>(t,row,head*32,ctx.left);
        store_c<512>(t,row,head*32+16,ctx.right);
    });
}

constexpr auto deep_store_hint=es::properties{es::alignment<32>,
    es::cache_hint_L1<es::cache_hint::uncached>,es::cache_hint_L2<es::cache_hint::write_back>};

class DeepSplitDown;
inline void deep_split_down(StageQueue& q,const half* ctx,const half* w,const half* skip,
                            const half* scale,half* out,half* pool,unsigned split_w,unsigned split_h,unsigned vit_w,unsigned vit_h) {
    const unsigned split_tiles=split_w*split_h/16;
    const RowDivisor tile_cols(split_w/4);
    q.parallel_for<DeepSplitDown>(sycl::nd_range<2>{{aligned_items(split_tiles,1,2),512/32},{2,2}},small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        const unsigned tile=it.get_global_id(0),m=tile*16,n=it.get_global_id(1)*32;
        if(tile>=split_tiles) return;
        DenseTile<2> acc;
        const auto scale_l=es::block_load<half,16>(scale+n).replicate_w<8,16>(0);
        const auto scale_r=es::block_load<half,16>(scale+n+16).replicate_w<8,16>(0);
        #pragma unroll
        for (unsigned i=0;i<2;++i) {
            acc.left[i]=H128(load_a<512>(skip,m+8*i,n)*scale_l);
            acc.right[i]=H128(load_a<512>(skip,m+8*i,n+16)*scale_r);
        }
        accumulate<512,512>(acc,ctx,w,m,n);
        const unsigned ty=tile_cols.quotient(tile),tx=tile-ty*tile_cols.width;
        #pragma unroll
        for (unsigned i=0;i<2;++i) {
            #pragma unroll
            for (unsigned col=0;col<2;++col) {
                H128 value=col==0?acc.left[i]:acc.right[i];
                store_c<512>(out,m+8*i,n+16*col,quant_e4m3(value));
                half* pool_row=pool+((ty*2+i)*vit_w+tx*2)*512+n+16*col;
                // Match the frozen half rounding: reduce each horizontal
                // pair before adding the two lines and multiplying by 1/4.
                #pragma unroll
                for (unsigned px=0;px<2;++px) {
                    const simd<half,16> top=value.select<16,1>(px*32).read()
                                           +value.select<16,1>(px*32+16).read();
                    const simd<half,16> bottom=value.select<16,1>(px*32+64).read()
                                              +value.select<16,1>(px*32+80).read();
                    const simd<half,16> sum=top+bottom;
                    es::block_store<half,16>(pool_row+px*512,quant_e4m3(simd<half,16>(sum*half(0.25f))),deep_store_hint);
                }
                const simd<half,16> zero(half(0));
                const unsigned cols=tx==split_w/4-1 ? vit_w-tx*2 : 2;
                for(unsigned pad=2;pad<cols;++pad)
                    es::block_store<half,16>(pool_row+pad*512,zero,deep_store_hint);
                if(ty==split_h/4-1 && i==1)
                    for(unsigned py=split_h/2;py<vit_h;++py)
                        for(unsigned px=0;px<cols;++px)
                            es::block_store<half,16>(pool+((py*vit_w)+tx*2+px)*512+n+16*col,zero,deep_store_hint);

            }
        }
    });
}

class DeepVitHead;
inline void deep_vit_head(StageQueue& q,const half* pool,const half* w,half* out,unsigned vit_rows) {
    q.parallel_for<DeepVitHead>(sycl::nd_range<2>{{aligned_items(vit_rows,32,3),1024/32},{3,2}},small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        const unsigned m=it.get_global_id(0)*32,n=it.get_global_id(1)*32;
        if(m>=vit_rows) return;
        DenseTile<4> acc;
        #pragma unroll
        for (unsigned i=0;i<4;++i) { acc.left[i]=0; acc.right[i]=0; }
        accumulate<512,1024>(acc,pool,w,m,n,vit_rows);
        #pragma unroll
        for (unsigned i=0;i<4;++i) {
            if(m+8*i>=vit_rows) continue;
            store_c<1024>(out,m+8*i,n,quant_e4m3(H128(acc.left[i])));
            store_c<1024>(out,m+8*i,n+16,quant_e4m3(H128(acc.right[i])));
        }
    });
}

class DeepVitBlend;
inline void deep_vit_blend(StageQueue& q,const half* x,const half* w,const half* skip,
                           const half* scale,half* out,unsigned vit_w,unsigned vit_h,unsigned split_w,unsigned split_h) {
    const unsigned vit_rows=vit_w*vit_h;
    const RowDivisor vit_cols(vit_w);
    q.parallel_for<DeepVitBlend>(sycl::nd_range<2>{{aligned_items(vit_rows,16,2),512/32},{2,2}},small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        const unsigned m=it.get_global_id(0)*16,n=it.get_global_id(1)*32;
        if(m>=vit_rows) return;
        DenseTile<2> acc;
        #pragma unroll
        for(int i=0;i<2;++i){ acc.left[i]=0; acc.right[i]=0; }
        accumulate<1024,512>(acc,x,w,m,n,vit_rows);
        const auto gain_l=es::block_load<half,16>(scale+n).replicate_w<8,16>(0);
        const auto gain_r=es::block_load<half,16>(scale+n+16).replicate_w<8,16>(0);
        #pragma unroll
        for(unsigned blk=0;blk<2;++blk){
            const unsigned row_base=m+8*blk;
            if(row_base>=vit_rows) continue;
            #pragma unroll
            for(unsigned col=0;col<2;++col){
                H128 main=col==0?H128(acc.left[blk]):H128(acc.right[blk]);
                const auto& gain=col==0?gain_l:gain_r;
                const unsigned cn=n+16*col;
                #pragma unroll
                for(unsigned i=0;i<8;i+=2){
                    const unsigned y=vit_cols.quotient(row_base+i),x2=2*(row_base+i-y*vit_w),y2=2*y;
                    if(x2>=split_w || y2>=split_h) continue;
                    const unsigned dst=deep_split_row(x2,y2,split_w);
                    const auto l=main.select<16,1>(16*i).read().replicate_w<2,16>(0);
                    const auto r=main.select<16,1>(16*(i+1)).read().replicate_w<2,16>(0);
                    H128 blend;
                    blend.select<32,1>(0)=l; blend.select<32,1>(32)=r;
                    blend.select<32,1>(64)=l; blend.select<32,1>(96)=r;
                    store_c<512>(out,dst,cn,quant_e4m3(H128(blend+rounded_half(H128(load_a<512>(skip,dst,cn)*gain)))));
                }
            }
        }
    });
}

inline bool deep_ordinal(unsigned ordinal) {
    return ordinal>=41 && ordinal<=146;
}

inline unsigned deep_split_phase(unsigned ordinal) {
    return (ordinal-(ordinal<=72?41:115))%4;
}

inline void deep_bind(Bindings& b,unsigned ordinal) {
    const auto& p=b.pc;
    if (ordinal==73) {
        b.x=b.slot[7];
        b.out=b.slot[8];
    } else if (ordinal==114) {
        b.x=b.slot[2]+p[16];
        b.skip=b.slot[6]+p[18];
        b.out=b.slot[3]+p[17];
        b.scale=b.slot[0]+p[7];
    } else if ((ordinal>=41 && ordinal<=72) || (ordinal>=115 && ordinal<=146)) {
        switch (deep_split_phase(ordinal)) {
        case 0: b.x=b.slot[2]; b.out=b.slot[3]; break;
        case 1:
            b.x=b.slot[3]; b.skip=b.slot[2]; b.out=b.slot[4]; b.scale=b.slot[0]+p[12]; break;
        case 2:
            b.x=b.slot[4]; b.out=b.slot[5]; b.aux=reinterpret_cast<const float*>(b.slot[1]); break;
        case 3:
            b.x=b.slot[5]; b.skip=b.slot[4]; b.out=b.slot[6]; b.scale=b.slot[0]+p[15];
            if (ordinal==72) b.scratch=b.slot[7];
            break;
        }
    } else if (ordinal>=74 && ordinal<=113) {
        switch ((ordinal-74)%5) {
        case 0: b.x=b.slot[2]+p[20]; b.out=b.slot[4]+p[22]; break;
        case 1:
            b.x=b.slot[4]+p[22]; b.skip=b.slot[2]+p[20]; b.out=b.slot[5]+p[23];
            b.scale=b.slot[0]+p[8]; break;
        case 2:
            b.x=b.slot[5]+p[23]; b.out=b.slot[6]+p[24];
            b.aux=reinterpret_cast<const float*>(b.slot[1])+p[10]; break;
        case 3: b.x=b.slot[6]+p[24]; b.out=b.slot[7]+p[25]; break;
        case 4:
            b.x=b.slot[7]+p[25]; b.skip=b.slot[5]+p[23]; b.out=b.slot[3]+p[21];
            b.scale=b.slot[0]+p[9]; break;
        }
    }
}

inline bool record_deep(StageQueue& q,unsigned ordinal,const Bindings& b) {
    if (!deep_ordinal(ordinal)) return false;
    const auto& pc=b.pc;
    const unsigned rows=pc[0]*pc[1];
    if (ordinal==72) {
        deep_split_down(q,b.x,b.w[0],b.skip,b.scale,b.out,b.scratch,pc[0],pc[1],pc[28],pc[29]);
    } else if (ordinal==73) {
        deep_vit_head(q,b.x,b.w[0],b.out,pc[28]*pc[29]);
    } else if (ordinal==114) {
        deep_vit_blend(q,b.x,b.w[0],b.skip,b.scale,b.out,pc[0],pc[1],pc[20],pc[21]);
    } else if (ordinal<=72 || ordinal>=115) {
        switch (deep_split_phase(ordinal)) {
        case 0: split_l0<16>(q,b.x,b.w[0],b.w[1],b.w[2],b.out,rows); break;
        case 1: dense<3>(q,b.x,b.w[0],b.skip,b.scale,b.out,rows); break;
        case 2:
            if (b.pc[6]==0 && b.pc[7]==0)
                deep_split_l2<false>(q,b.x,b.w[0],b.aux,b.out,pc[4],pc[5],0,0,pc[0],pc[1],b.const_head_mask);
            else deep_split_l2<true>(q,b.x,b.w[0],b.aux,b.out,pc[4],pc[5],pc[6],pc[7],pc[0],pc[1],b.const_head_mask);
            break;
        case 3: dense<4>(q,b.x,b.w[0],b.skip,b.scale,b.out,rows); break;
        }
    } else {
        const unsigned m=pc[0];
        const unsigned mpad=b.q_mpad;
        const bool rot=(b.vit_quant_kind==1u)&&(b.vit_s4_mode!=3);
        const bool fused_s4=(b.vit_s4_mode==6 || b.vit_s4_mode==7);
        const bool fused_s8=(b.vit_s4_mode==4 || b.vit_s4_mode==7);
        switch ((ordinal-74)%5) {
        case 0:
            if (b.vit_quant_kind==1u) {
                if (fused_s4) {
                    if (ordinal==74u || (b.vit_s4_mode==7 && ordinal==89u)) {
                        vit_quant_s8<1024,true>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                        if (b.barrier) b.barrier();
                    }
                    vit_dense_s4<0,true,true>(q,b.q_buf,b.q_scale,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,nullptr,nullptr,b.out,m,mpad,b.q_buf1,b.q_scale1);
                } else {
                    if (rot) vit_quant_s8<1024,true>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                    else     vit_quant_s8<1024,false>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                    if (b.barrier) b.barrier();
                    vit_dense_s4<0>(q,b.q_buf,b.q_scale,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,nullptr,nullptr,b.out,m,mpad);
                }
            } else if (b.vit_quant_kind==2u) {
                if (fused_s8) {
                    if (ordinal==74u) {
                        vit_quant_s8<1024,false>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                        if (b.barrier) b.barrier();
                    }
                    vit_dense_s8<0,true>(q,b.q_buf,b.q_scale,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,nullptr,nullptr,b.out,b.q_buf1,b.q_scale1,m,mpad);
                } else {
                    vit_quant_s8<1024,false>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                    if (b.barrier) b.barrier();
                    vit_dense_s8<0,false>(q,b.q_buf,b.q_scale,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,nullptr,nullptr,b.out,nullptr,nullptr,m,mpad);
                }
            } else dense<0>(q,b.x,b.w[0],nullptr,nullptr,b.out,m);
            break;
        case 1:
            if (b.vit_quant_kind==1u) {
                if (fused_s4) {
                    vit_dense_s4<1,true,true>(q,b.q_buf1,b.q_scale1,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,b.skip,b.scale,b.out,m,mpad,b.q_buf,b.q_scale);
                } else {
                    if (rot) vit_quant_s8<4096,true>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                    else     vit_quant_s8<4096,false>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                    if (b.barrier) b.barrier();
                    vit_dense_s4<1>(q,b.q_buf,b.q_scale,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,b.skip,b.scale,b.out,m,mpad);
                }
            } else if (b.vit_quant_kind==2u) {
                if (fused_s8) {
                    vit_dense_s8<1,true>(q,b.q_buf1,b.q_scale1,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,b.skip,b.scale,b.out,b.q_buf,b.q_scale,m,mpad);
                } else {
                    vit_quant_s8<4096,false>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                    if (b.barrier) b.barrier();
                    vit_dense_s8<1,false>(q,b.q_buf,b.q_scale,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,b.skip,b.scale,b.out,nullptr,nullptr,m,mpad);
                }
            } else if(b.dense_rows==16) dense_n16<1,16>(q,b.x,b.w[0],b.skip,b.scale,b.out,m);
              else dense_n16<1,32>(q,b.x,b.w[0],b.skip,b.scale,b.out,m);
            break;
        case 2:
            if (b.vit_quant_kind==1u) {
                if (fused_s4) {
                    vit_qkv_s4(q,b.q_buf,b.q_scale,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,b.aux,b.out,m,mpad);
                } else {
                    if (rot) vit_quant_s8<1024,true>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                    else     vit_quant_s8<1024,false>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                    if (b.barrier) b.barrier();
                    vit_qkv_s4(q,b.q_buf,b.q_scale,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,b.aux,b.out,m,mpad);
                }
            } else if (b.vit_quant_kind==2u) {
                if (fused_s8) {
                    vit_qkv_s8(q,b.q_buf,b.q_scale,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,b.aux,b.out,m,mpad);
                } else {
                    vit_quant_s8<1024,false>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                    if (b.barrier) b.barrier();
                    vit_qkv_s8(q,b.q_buf,b.q_scale,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,b.aux,b.out,m,mpad);
                }
            } else vit_qkv<false>(q,b.x,b.w[0],b.aux,b.out,m);
            break;
        case 3: if(b.attention_rows==8) vit_attn<8>(q,b.x,b.out,m,pc[1]); else vit_attn<16>(q,b.x,b.out,m,pc[1]); break;
        case 4:
            if (b.vit_quant_kind==1u) {
                if (fused_s4 && ordinal<113u) {
                    vit_quant_s8<1024,true>(q,b.x,b.q_buf1,b.q_scale1,m,mpad);
                    if (b.barrier) b.barrier();
                    vit_dense_s4<2,true,true>(q,b.q_buf1,b.q_scale1,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,b.skip,b.scale,b.out,m,mpad,b.q_buf,b.q_scale);
                } else {
                    if (rot) vit_quant_s8<1024,true>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                    else     vit_quant_s8<1024,false>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                    if (b.barrier) b.barrier();
                    vit_dense_s4<2>(q,b.q_buf,b.q_scale,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,b.skip,b.scale,b.out,m,mpad);
                }
            } else if (b.vit_quant_kind==2u) {
                if (fused_s8 && ordinal<113u && !(b.vit_s4_mode==7 && ordinal==88u)) {
                    vit_quant_s8<1024,false>(q,b.x,b.q_buf1,b.q_scale1,m,mpad);
                    if (b.barrier) b.barrier();
                    vit_dense_s8<2,true>(q,b.q_buf1,b.q_scale1,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,b.skip,b.scale,b.out,b.q_buf,b.q_scale,m,mpad);
                } else {
                    vit_quant_s8<1024,false>(q,b.x,b.q_buf,b.q_scale,m,mpad);
                    if (b.barrier) b.barrier();
                    vit_dense_s8<2,false>(q,b.q_buf,b.q_scale,reinterpret_cast<const uint32_t*>(b.w[0]),b.w_scale,b.skip,b.scale,b.out,nullptr,nullptr,m,mpad);
                }
            } else if(b.dense_rows==16) dense_n16<2,16>(q,b.x,b.w[0],b.skip,b.scale,b.out,m);
              else dense_n16<2,32>(q,b.x,b.w[0],b.skip,b.scale,b.out,m);
            break;
        }
    }
    return true;
}
