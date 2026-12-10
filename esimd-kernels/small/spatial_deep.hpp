#pragma once

namespace spatial_deep {

struct Geometry {
    int tx, ty, dx, dy;
    unsigned sx, sy;
    bool one_window;

    ESIMD_INLINE int image_row(unsigned wx, unsigned wy, unsigned token) const {
        const int x = 2*int(one_window?sx:wx)+dx+int((token/16)%2);
        const int y = 2*int(one_window?sy:wy)+dy+int(token/32);
        return x<0 || y<0 || x>=tx || y>=ty ? -1 : (y*tx+x)*16+int(token%16);
    }
};

inline Geometry geometry(const Bindings& b) {
    return {b.pc[0],b.pc[1],b.pc[2],b.pc[3],unsigned(b.pc[8]),
            unsigned(b.pc[9]),b.pc[6]!=0};
}

inline sycl::nd_range<3> spatial_range(const Bindings& b,unsigned tiles,unsigned threads,unsigned wy_count=0) {
    return {{wy_count?wy_count:b.grid[1],b.grid[0],tiles*threads},{1,1,threads}};
}

inline unsigned spatial_strip_rows(unsigned gx,unsigned gy,unsigned C) {
    const char* env=std::getenv("NR_V08_SPATIAL_STRIP_MB");
    const bool has_env=(env&&*env);
    const size_t budget_mb=has_env?size_t(std::atoi(env)):2u;
    if(budget_mb==0||gy<=2) return gy;
    const size_t elem_bytes=(C<256u)?sizeof(uint8_t):sizeof(half);
    const size_t row_bytes=size_t(gx)*64u*C*2u*elem_bytes;
    const size_t full_bytes=row_bytes*gy;
    if(!has_env && (C<256u || full_bytes<=6u*1024u*1024u)) return gy;
    if(full_bytes<=budget_mb*1024u*1024u) return gy;
    return unsigned(std::max<size_t>(2u,(budget_mb*1024u*1024u)/row_bytes));
}

ESIMD_INLINE unsigned window_id(sycl::nd_item<3> it) {
    return it.get_group(0)*it.get_group_range(1)+it.get_group(1);
}

ESIMD_INLINE int image_row(Geometry g,sycl::nd_item<3> it,unsigned m,unsigned wy_base=0) {
    return g.image_row(it.get_group(1),it.get_group(0)+wy_base,m);
}

template<int C>
ESIMD_INLINE H256 load_window16(const half* src,unsigned w,unsigned m,unsigned n) {
    if constexpr (C<256) return load_a16_u8<C>(src,w*64+m,n);
    else return es::load_2d<half,16,16>(src+(w*64+m)*C,C*2-1,31,C*2-1,n,0,cached);
}

template<int C>
ESIMD_INLINE void local_store(unsigned row,unsigned col,H128 value) {
    es::slm_block_store<unsigned,64>((col*32+row*16)*2,value.bit_cast_view<unsigned>().read());
}

ESIMD_INLINE H256 local_rows16(unsigned row,unsigned k) {
    auto block=es::slm_block_load<uint64_t,64>((k*32+row*16)*2);
    return block.bit_cast_view<half>().read();
}

ESIMD_INLINE void local_sync() {
    es::fence<es::fence_mask::local_barrier>();
    es::barrier();
}

template<int N,unsigned Width=32>
ESIMD_INLINE void prefetch_columns(const half* w,unsigned n,unsigned k) {
    prefetch_weight_fp16<N>(w,n,k);
    if constexpr(Width==32) prefetch_weight_fp16<N>(w,n+16,k);
}

template<int C,bool ZeroInvalid=false>
ESIMD_INLINE void stage_input(const half* x,int row,unsigned local_row,unsigned col) {
    #pragma unroll
    for (unsigned k=col;k<C;k+=C/2) {
        if (row>=0) {
            H256 a=load_window16<C>(x,0,row,k);
            local_store<C>(local_row,k,a.select<128,1>(0));
            local_store<C>(local_row+8,k,a.select<128,1>(128));
        } else if constexpr (ZeroInvalid) {
            local_store<C>(local_row,k,H128(0));
            local_store<C>(local_row+8,k,H128(0));
        }
    }
}

template<int C,bool ReLU=false>
ESIMD_INLINE DenseTile<4> grouped_middle(unsigned n,const half* w0,const half* w1) {
    DenseTile<4> result;
    #pragma unroll
    for (unsigned i=0;i<4;++i) {
        result.left[i]=0;
        result.right[i]=0;
    }
    const unsigned first=(n/32)*128;
    for (unsigned hidden=0;hidden<128;hidden+=16) {
        F128 expanded[4]={0,0,0,0};
        #pragma unroll 1
        for(unsigned k=0;k<C;k+=16){
            const auto weights=load_weight_fp16<4*C>(w0,first+hidden,k);
            auto rows0=local_rows16(0,k),rows1=local_rows16(16,k);
            prefetch_columns<4*C,16>(w0,first+hidden,(k+32)&(C-1));
            expanded[0]=dot(expanded[0],rows0.select<128,1>(0),weights);
            expanded[1]=dot(expanded[1],rows0.select<128,1>(128),weights);
            expanded[2]=dot(expanded[2],rows1.select<128,1>(0),weights);
            expanded[3]=dot(expanded[3],rows1.select<128,1>(128),weights);
        }
        H128 top[2],bottom[2];
        #pragma unroll
        for(unsigned i=0;i<2;++i) top[i]=quant_e4m3(small::swin_act<ReLU>(H128(expanded[i])));
        const auto w=weight_pair_fp16<C>(w1,n,hidden);
        #pragma unroll
        for(unsigned i=0;i<2;++i) result.left[i]=dot(result.left[i],top[i],w.left);
        #pragma unroll
        for(unsigned i=0;i<2;++i) bottom[i]=quant_e4m3(small::swin_act<ReLU>(H128(expanded[i+2])));
        #pragma unroll
        for(unsigned i=0;i<2;++i) result.left[i+2]=dot(result.left[i+2],bottom[i],w.left);
        #pragma unroll
        for(unsigned i=0;i<2;++i) result.right[i]=dot(result.right[i],top[i],w.right);
        #pragma unroll
        for(unsigned i=0;i<2;++i) result.right[i+2]=dot(result.right[i+2],bottom[i],w.right);
    }
    return result;
}

template<int C,bool ReLU=false>
ESIMD_INLINE DenseTile<2> grouped_middle16(unsigned row,unsigned n,const half* w0,const half* w1) {
    DenseTile<2> result{{F128(0),F128(0)},{F128(0),F128(0)}};
    const unsigned first=n/32*128;
    for(unsigned hidden=0;hidden<128;hidden+=32){
        DenseTile<2> sum{{F128(0),F128(0)},{F128(0),F128(0)}};
        #pragma unroll 2
        for(unsigned k=0;k<C;k+=16){
            prefetch_columns<4*C>(w0,first+hidden,(k+32)&(C-1));
            auto rows=local_rows16(row,k);
            const auto w=weight_pair_fp16<4*C>(w0,first+hidden,k);
            #pragma unroll
            for(unsigned i=0;i<2;++i){
                H128 a=rows.select<128,1>(128*i);
                sum.left[i]=dot(sum.left[i],a,w.left);
                sum.right[i]=dot(sum.right[i],a,w.right);
            }
        }

        H128 l[2],r[2];
        #pragma unroll
        for(unsigned i=0;i<2;++i){l[i]=quant_e4m3(small::swin_act<ReLU>(H128(sum.left[i])));r[i]=quant_e4m3(small::swin_act<ReLU>(H128(sum.right[i])));}
        const auto lo=weight_pair_fp16<C>(w1,n,hidden);
        #pragma unroll
        for(unsigned i=0;i<2;++i){
            result.left[i]=dot(result.left[i],l[i],lo.left);
            result.right[i]=dot(result.right[i],l[i],lo.right);
        }
        const auto hi=weight_pair_fp16<C>(w1,n,hidden+16);
        #pragma unroll
        for(unsigned i=0;i<2;++i){
            result.left[i]=dot(result.left[i],r[i],hi.left);
            result.right[i]=dot(result.right[i],r[i],hi.right);
        }
    }
    return result;
}

template<int C,int Blocks>
ESIMD_INLINE void store_middle_slm(unsigned row,unsigned n,DenseTile<Blocks>& value) {
    #pragma unroll
    for (unsigned i=0;i<Blocks;++i) {
        local_store<C>(row+8*i,n,quant_e4m3(H128(value.left[i])));
        local_store<C>(row+8*i,n+16,quant_e4m3(H128(value.right[i])));
    }
}

template<int C,int Blocks=2>
ESIMD_INLINE DenseTile<Blocks> local_contract(const half* x,const half* w,const half* scale,
    int first_row,unsigned local_row,unsigned n,int second_row=-1) {
    DenseTile<Blocks> result;
    const H128 left_gain=es::block_load<half,16>(scale+n,raw_gain_hint).replicate_w<8,16>(0);
    const H128 right_gain=es::block_load<half,16>(scale+n+16,raw_gain_hint).replicate_w<8,16>(0);
    H256 l0=load_window16<C>(x,0,first_row,n),r0=load_window16<C>(x,0,first_row,n+16);
    H256 l1,r1;
    if constexpr(Blocks==4){
        l1=load_window16<C>(x,0,second_row,n);
        r1=load_window16<C>(x,0,second_row,n+16);
    }
    #pragma unroll
    for(unsigned i=0;i<2;++i){
        result.left[i]=H128(l0.select<128,1>(128*i)*left_gain);
        result.right[i]=H128(r0.select<128,1>(128*i)*right_gain);
        if constexpr(Blocks==4){
            result.left[i+2]=H128(l1.select<128,1>(128*i)*left_gain);
            result.right[i+2]=H128(r1.select<128,1>(128*i)*right_gain);
        }
    }
    #pragma unroll 2
    for (unsigned k=0;k<C;k+=16) {
        prefetch_columns<C>(w,n,(k+32)&(C-1));
        const auto weights=weight_pair_fp16<C>(w,n,k);
        #pragma unroll
        for(unsigned pair=0;pair<Blocks/2;++pair){
            auto rows=local_rows16(local_row+pair*16,k);
            H128 a=rows.select<128,1>(0),b=rows.select<128,1>(128);
            result.left[2*pair]=dot(result.left[2*pair],a,weights.left);
            result.left[2*pair+1]=dot(result.left[2*pair+1],b,weights.left);
            result.right[2*pair]=dot(result.right[2*pair],a,weights.right);
            result.right[2*pair+1]=dot(result.right[2*pair+1],b,weights.right);
        }
    }
    return result;
}

template<int C,bool Tiled8>
ESIMD_INLINE void store_middle(half* dst,unsigned row,unsigned n,H128 value) {
    if constexpr (Tiled8) {
        auto u=pack_e4m3_u8(value);
        auto w=u.bit_cast_view<uint32_t>().read();
        es::block_store<uint32_t,32>(reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(dst)+size_t(row)*C+size_t(n)*8u),w,stream_store64);
    } else if constexpr (C<256)
        store_c_u8<C>(dst,row,n,value);
    else
        store_c<C>(dst,row,n,value);
}

template<int C,bool Tiled,int Rows>
ESIMD_INLINE void zero_rows(half* dst,unsigned row,unsigned n) {
    if constexpr (Tiled) {
        const simd<uint32_t,32> z(0);
        #pragma unroll
        for(unsigned i=0;i<Rows;i+=8){
            auto* p=reinterpret_cast<uint8_t*>(dst)+size_t(row+i)*C+size_t(n)*8u;
            es::block_store<uint32_t,32>(reinterpret_cast<uint32_t*>(p),z,stream_store64);
            es::block_store<uint32_t,32>(reinterpret_cast<uint32_t*>(p+128),z,stream_store64);
        }
    } else if constexpr (C<256) {
        #pragma unroll
        for(unsigned i=0;i<Rows;i+=8)
            store_zero_u8_pair<C>(dst,row+i,n);
    } else {
        #pragma unroll
        for(unsigned i=0;i<Rows;i+=8){
            store_c<C>(dst,row+i,n,H128(0));
            store_c<C>(dst,row+i,n+16,H128(0));
        }
    }
}

template<int C,bool Tiled,int Blocks>
ESIMD_INLINE void store_rows(half* dst,unsigned row,unsigned n,const DenseTile<Blocks>& acc) {
    if constexpr (!Tiled && C<256) {
        #pragma unroll
        for(unsigned i=0;i<Blocks;++i)
            store_c_u8_pair<C>(dst,row+i*8,n,H128(acc.left[i]),H128(acc.right[i]));
    } else if constexpr (!Tiled) {
        #pragma unroll
        for(unsigned i=0;i<Blocks;++i){
            store_c<C>(dst,row+i*8,n,quant_e4m3(H128(acc.left[i])));
            store_c<C>(dst,row+i*8,n+16,quant_e4m3(H128(acc.right[i])));
        }
    } else {
        #pragma unroll
        for(unsigned i=0;i<Blocks;++i){
            store_middle<C,true>(dst,row+i*8,n,H128(acc.left[i]));
            store_middle<C,true>(dst,row+i*8,n+16,H128(acc.right[i]));
        }
    }
}

template<int C,bool TiledMid,bool ReLU=false> class GroupedMiddle;
template<int C,bool TiledMid,bool ReLU=false>
void c3_middle(StageQueue& q,const Bindings& b) {
    constexpr int rows=32;
    const auto g=geometry(b);
    const auto* x=b.slot[2];
    const auto* w0=b.w[0];
    const auto* w1=b.w[1];
    auto* dst=b.slot[5];
    q.parallel_for<GroupedMiddle<C,TiledMid,ReLU>>(spatial_range(b,64/rows,C/32),small_grf,
      [=](sycl::nd_item<3> it) SYCL_ESIMD_KERNEL {
        es::slm_init<rows*C*2>();
        const unsigned m=it.get_group(2)*rows,n=it.get_local_id(2)*32;
        const int first=image_row(g,it,m),second=image_row(g,it,m+16);
        const unsigned dst_row=window_id(it)*64+m;
        // Attention and Contract read window-major padding as ordinary input.
        if(first<0 && second<0){
            zero_rows<C,TiledMid,32>(dst,dst_row,n);
            return;
        }
        if(first<0 || second<0){
            const unsigned offset=first<0?16:0;
            const int row=first<0?second:first;
            stage_input<C>(x,row,0,n/2);
            local_sync();
            auto mid=grouped_middle16<C,ReLU>(0,n,w0,w1);
            store_rows<C,TiledMid>(dst,dst_row+offset,n,mid);
            zero_rows<C,TiledMid,16>(dst,dst_row+16-offset,n);
            return;
        }
        stage_input<C>(x,first,0,n/2);
        stage_input<C>(x,second,16,n/2);
        local_sync();
        auto mid=grouped_middle<C,ReLU>(n,w0,w1);
        store_rows<C,TiledMid>(dst,dst_row,n,mid);
    });
}

template<int C,bool TiledY,bool ReLU=false> class GroupedFfn;
template<int C,bool TiledY,bool ReLU=false>
void ffn(StageQueue& q,const Bindings& b,half* y,unsigned wy_base=0,unsigned wy_count=0) {
    static_assert(!TiledY);
    constexpr int rows=32;
    const auto g=geometry(b);
    const auto* x=b.slot[2];
    const auto* scale=b.slot[0]+b.pc[17];
    const auto* w0=b.w[0];
    const auto* w1=b.w[1];
    const auto* w2=b.w[2];
    q.parallel_for<GroupedFfn<C,TiledY,ReLU>>(spatial_range(b,64/rows,C/32,wy_count),small_grf,
      [=](sycl::nd_item<3> it) SYCL_ESIMD_KERNEL {
        es::slm_init<rows*C*2>();
        const unsigned m=it.get_group(2)*rows,n=it.get_local_id(2)*32;
        const int first=image_row(g,it,m,wy_base),second=image_row(g,it,m+16,wy_base);
        const unsigned dst_row=window_id(it)*64+m;
        // Attention and Contract read window-major padding as ordinary input.
        if(first<0 && second<0){
            zero_rows<C,false,32>(y,dst_row,n);
            return;
        }
        if(first<0 || second<0){
            const unsigned offset=first<0?16:0;
            const int row=first<0?second:first;
            stage_input<C>(x,row,0,n/2);
            local_sync();
            auto mid=grouped_middle16<C,ReLU>(0,n,w0,w1);
            local_sync();
            store_middle_slm<C>(0,n,mid);
            local_sync();
            auto result=local_contract<C,2>(x,w2,scale,row,0,n);
            store_rows<C,false>(y,dst_row+offset,n,result);
            zero_rows<C,false,16>(y,dst_row+16-offset,n);
            return;
        }
        stage_input<C>(x,first,0,n/2);
        stage_input<C>(x,second,16,n/2);
        local_sync();
        auto mid=grouped_middle<C,ReLU>(n,w0,w1);
        local_sync();
        store_middle_slm<C>(0,n,mid);
        local_sync();
        auto result=local_contract<C,4>(x,w2,scale,first,0,n,second);
        store_rows<C,false>(y,dst_row,n,result);
    });
}

template<int C,bool TiledOut,bool TiledMid> class Contract;
template<int C,bool TiledOut,bool TiledMid=false>
void contract(StageQueue& q,const Bindings& b,const half* x,const half* mid,
              const half* w,const half* scale,half* dst) {
    static_assert(!TiledOut);
    const auto g=geometry(b);
    q.parallel_for<Contract<C,TiledOut,TiledMid>>(spatial_range(b,C/64,4),small_grf,
      [=](sycl::nd_item<3> it) SYCL_ESIMD_KERNEL {
        const unsigned id=it.get_local_id(2),m=(id%2)*32,n=it.get_group(2)*64+id/2*32;
        const unsigned win=window_id(it);
        const H128 gl=es::block_load<half,16>(scale+n,raw_gain_hint).replicate_w<8,16>(0);
        const H128 gr=es::block_load<half,16>(scale+n+16,raw_gain_hint).replicate_w<8,16>(0);
        DenseTile<4> acc;
        #pragma unroll
        for (unsigned i=0;i<4;++i) {
            const int row=image_row(g,it,m+8*i);
            acc.left[i]=0;
            acc.right[i]=0;
            if (row>=0) {
                if constexpr (C<256) {
                    acc.left[i]=H128(load_a_u8<C>(x,row,n)*gl);
                    acc.right[i]=H128(load_a_u8<C>(x,row,n+16)*gr);
                } else {
                    acc.left[i]=H128(load_a<C>(x,row,n)*gl);
                    acc.right[i]=H128(load_a<C>(x,row,n+16)*gr);
                }
            }
        }
        #pragma unroll 2
        for (unsigned k=0;k<C;k+=16) {
            prefetch_columns<C>(w,n,(k+32)&(C-1));
            const auto weight=weight_pair_fp16<C>(w,n,k);
            #pragma unroll
            for (unsigned i=0;i<4;i+=2) {
                H128 a,b;
                if constexpr (TiledMid) {
                    const unsigned row=win*64+m+8*i;
                    const auto* pm=reinterpret_cast<const uint8_t*>(mid);
                    auto r0=es::block_load<uint32_t,32>(reinterpret_cast<const uint32_t*>(pm+size_t(row)*C+size_t(k)*8u),cached_align64);
                    auto r1=es::block_load<uint32_t,32>(reinterpret_cast<const uint32_t*>(pm+size_t(row+8)*C+size_t(k)*8u),cached_align64);
                    a=unpack_e4m3_u8(r0.bit_cast_view<uint8_t>().read());
                    b=unpack_e4m3_u8(r1.bit_cast_view<uint8_t>().read());
                } else {
                    H256 pair=load_window16<C>(mid,win,m+8*i,k);
                    a=pair.select<128,1>(0);
                    b=pair.select<128,1>(128);
                }
                acc.left[i]=dot(acc.left[i],a,weight.left);
                acc.right[i]=dot(acc.right[i],a,weight.right);
                acc.left[i+1]=dot(acc.left[i+1],b,weight.left);
                acc.right[i+1]=dot(acc.right[i+1],b,weight.right);
            }
        }
        #pragma unroll
        for (unsigned i=0;i<4;++i) {
            if constexpr (C<256)
                store_c_u8_pair<C>(dst,win*64+m+8*i,n,H128(acc.left[i]),H128(acc.right[i]));
            else {
                store_c<C>(dst,win*64+m+8*i,n,quant_e4m3(H128(acc.left[i])));
                store_c<C>(dst,win*64+m+8*i,n+16,quant_e4m3(H128(acc.right[i])));
            }
        }
    });
}

template<int C,bool TiledY,bool TiledT> class Output;
template<int C,bool TiledY,bool TiledT>
void output(StageQueue& q,const Bindings& b,const half* y,const half* t,
            const half* w,const half* scale,half* dst,unsigned wy_base=0,unsigned wy_count=0) {
    static_assert(!TiledY && !TiledT);
    const auto g=geometry(b);
    q.parallel_for<Output<C,TiledY,TiledT>>(spatial_range(b,C/64,4,wy_count),small_grf,
      [=](sycl::nd_item<3> it) SYCL_ESIMD_KERNEL {
        const unsigned id=it.get_local_id(2),m=(id%2)*32,n=it.get_group(2)*64+id/2*32,win=window_id(it);
        const int r0=image_row(g,it,m,wy_base), r1=image_row(g,it,m+16,wy_base);
        if (r0<0 && r1<0) return;
        const H128 gl=es::block_load<half,16>(scale+n,raw_gain_hint).replicate_w<8,16>(0);
        const H128 gr=es::block_load<half,16>(scale+n+16,raw_gain_hint).replicate_w<8,16>(0);
        DenseTile<4> acc;
        #pragma unroll
        for (unsigned i=0;i<4;i+=2) {
            H256 l=load_window16<C>(y,win,m+8*i,n);
            H256 r=load_window16<C>(y,win,m+8*i,n+16);
            acc.left[i]=H128(l.select<128,1>(0).read()*gl);
            acc.right[i]=H128(r.select<128,1>(0).read()*gr);
            acc.left[i+1]=H128(l.select<128,1>(128).read()*gl);
            acc.right[i+1]=H128(r.select<128,1>(128).read()*gr);
        }
        #pragma unroll 2
        for (unsigned k=0;k<C;k+=16) {
            prefetch_columns<C>(w,n,(k+32)&(C-1));
            const auto weight=weight_pair_fp16<C>(w,n,k);
            #pragma unroll
            for (unsigned i=0;i<4;i+=2) {
                H256 pair=load_window16<C>(t,win,m+8*i,k);
                const H128 a=pair.select<128,1>(0),b=pair.select<128,1>(128);
                acc.left[i]=dot(acc.left[i],a,weight.left);
                acc.right[i]=dot(acc.right[i],a,weight.right);
                acc.left[i+1]=dot(acc.left[i+1],b,weight.left);
                acc.right[i+1]=dot(acc.right[i+1],b,weight.right);
            }
        }
        #pragma unroll
        for (unsigned i=0;i<4;++i) {
            const int row=i<2?r0:r1;
            if (row>=0) {
                if constexpr (C<256)
                    store_c_u8_pair<C>(dst,row+(i%2)*8,n,H128(acc.left[i]),H128(acc.right[i]));
                else {
                    store_c<C>(dst,row+(i%2)*8,n,quant_e4m3(H128(acc.left[i])));
                    store_c<C>(dst,row+(i%2)*8,n+16,quant_e4m3(H128(acc.right[i])));
                }
            }
        }
    });
}
template<int C>
ESIMD_INLINE void normalize_qk(H128& left,H128& right,unsigned kind,half scale) {
    // Frozen spatial shaders contract the first square with the FP16 sum.
    H128 square=ee::fma(left,left,H128(right*right));
    auto rows=square.bit_cast_view<half,8,16>();
    auto s8=rows.select<8,1,8,1>(0,0).read()+rows.select<8,1,8,1>(0,8).read();
    auto pair8=s8.bit_cast_view<half,8,8>();
    auto s4=pair8.select<8,1,4,1>(0,0).read()+pair8.select<8,1,4,1>(0,4).read();
    auto pair4=s4.bit_cast_view<half,8,4>();
    auto s2=pair4.select<8,1,2,1>(0,0).read()+pair4.select<8,1,2,1>(0,2).read();
    const simd<half,8> sums=s2.select<8,2>(0)+s2.select<8,2>(1);
    simd<half,8> inv=es::rsqrt(es::max(simd<float,8>(sums),simd<float,8>(6.198883056640625e-05f)));
    if constexpr (C==128) {
        if (kind==0) inv*=simd<half,8>(scale);
    }
    const H128 gain=broadcast_rows(inv);
    left*=gain;
    right*=gain;
    if constexpr (C==256) {
        if (kind==0) {
            left*=H128(scale);
            right*=H128(scale);
        }
    }
}


using namespace window_attention;

template<int C,bool TiledY,bool TiledT> class HeadAttention;
template<int C,bool TiledY,bool TiledT>
void attention(StageQueue& q,const Bindings& b,const half* y,half* t,unsigned wy_count=0) {
    static_assert(!TiledY && !TiledT);
    const auto* aux=reinterpret_cast<const float*>(b.slot[1]);
    const auto* scale=aux+b.pc[20];
    const auto* bias=aux+b.pc[19];
    const auto* w=b.w[3];
    q.parallel_for<HeadAttention<C,TiledY,TiledT>>(spatial_range(b,C/32,12,wy_count),small_grf,
      [=](sycl::nd_item<3> it) SYCL_ESIMD_KERNEL {
        es::slm_init<(C==128?16384:12288)>();
        constexpr unsigned plane=64*32;
        const unsigned id=it.get_local_id(2),head=it.get_group(2),win=window_id(it);
        const unsigned slot=(id*11)>>5; // Exact floor(id/3) for the 12 workgroup lanes.
        const unsigned kind=id-3*slot,row=slot*16,n=head*96+kind*32;
        if constexpr (C<256) {
            constexpr unsigned k_tiles=C/16;
            constexpr unsigned total_tiles=4*k_tiles;
            #pragma unroll
            for(unsigned ti=id;ti<total_tiles;ti+=12u){
                const unsigned s=ti/k_tiles,k16=ti%k_tiles;
                H256 pair=load_window16<C>(y,win,s*16u,k16*16u);
                es::slm_block_store<uint64_t,64>(ti*512u,pair.bit_cast_view<uint64_t>().read());
            }
            local_sync();
        }
        DenseTile<2> projected{{F128(0),F128(0)},{F128(0),F128(0)}};
        #pragma unroll 2
        for (unsigned k=0;k<C;k+=16) {
            prefetch_columns<C*3>(w,n,(k+32)&(C-1));
            const auto weights=weight_pair_fp16<C*3>(w,n,k);
            H256 pair;
            if constexpr (C<256) {
                auto blk=es::slm_block_load<uint64_t,64>((slot*unsigned(C/16)+k/16u)*512u);
                pair=blk.bit_cast_view<half>().read();
            } else {
                pair=load_window16<C>(y,win,row,k);
            }
            const H128 a=pair.select<128,1>(0),b=pair.select<128,1>(128);
            projected.left[0]=dot(projected.left[0],a,weights.left);
            projected.right[0]=dot(projected.right[0],a,weights.right);
            projected.left[1]=dot(projected.left[1],b,weights.left);
            projected.right[1]=dot(projected.right[1],b,weights.right);
        }
        H128 top_left=projected.left[0],top_right=projected.right[0];
        H128 bottom_left=projected.left[1],bottom_right=projected.right[1];
        if (kind!=2) {
            const half gain=half(scale[head]);
            if constexpr(C==64){
                small::normalize<64>(top_left,top_right,kind,gain);
                small::normalize<64>(bottom_left,bottom_right,kind,gain);
            }else{
                normalize_qk<C>(top_left,top_right,kind,gain);
                normalize_qk<C>(bottom_left,bottom_right,kind,gain);
            }
        }
        top_left=quant_e4m3(top_left); top_right=quant_e4m3(top_right);
        bottom_left=quant_e4m3(bottom_left); bottom_right=quant_e4m3(bottom_right);
        if constexpr (C<256) local_sync();
        if (kind==0) {
            store_kv(0,row,0,top_left);
            store_kv(0,row,16,top_right);
            store_kv(0,row+8,0,bottom_left);
            store_kv(0,row+8,16,bottom_right);
        } else if (kind==1) {
            store_key_panel(plane,row,0,top_left,bottom_left);
            store_key_panel(plane,row,16,top_right,bottom_right);
        } else {
            store_kv(2*plane,row,0,pack_value_rows(top_left));
            store_kv(2*plane,row,16,pack_value_rows(top_right));
            store_kv(2*plane,row+8,0,pack_value_rows(bottom_left));
            store_kv(2*plane,row+8,16,pack_value_rows(bottom_right));
        }
        local_sync();
        if (id<8) {
            const unsigned m=id*8;
            auto out=attend_local(m,load_kv(0,m,0),load_kv(0,m,16),bias+head*4096,plane,2*plane);
            if constexpr (C<256)
                store_c_u8_pair<C>(t,win*64+m,head*32,out.left,out.right);
            else {
                store_c<C>(t,win*64+m,head*32,out.left);
                store_c<C>(t,win*64+m,head*32+16,out.right);
            }
        }
    });
}

} // namespace spatial_deep
