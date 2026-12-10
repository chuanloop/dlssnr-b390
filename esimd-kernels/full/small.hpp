#pragma once

#include "small_core.hpp"
#include "small_transition.hpp"
#include "endpoint_fused.hpp"

namespace small {

enum class Source { Image, Up, Tail, Front };
enum class Output { Image, Down, Front };

struct Transition {
    unsigned coarse_pitch;
    int width,height;
};

template<int C,Source From,Output To,int Mode=0> class ResidentBody;

template<int C,Source From=Source::Image,Output To=Output::Image,int Mode=0>
void body(StageQueue& q,const Bindings& b,const PixelIO* io=nullptr,int wy_base=0,int in_ty_base=0,int out_ty_base=0,
          unsigned wy_count=0) {
    const auto& pc=b.pc;
    const unsigned gx=b.grid[0],gy=wy_count ? wy_count : b.grid[1];
    const half* input=b.slot[2];
    half* out=b.slot[3];
    const auto* raw=b.slot[0];
    const auto* aux=reinterpret_cast<const float*>(b.slot[1]);
    const auto* ff_skip=raw+(C==32 ? pc[8]+8 : pc[17]);
    const auto* attn_skip=raw+pc[C==32 ? 9 : 18];
    const auto* scale=aux+pc[C==32 ? 10 : 20];
    const auto* bias=aux+pc[C==32 ? 11 : 19];
    const auto* expand=b.w[1];
    // C32 has no Middle matrix. Its FFN shares a call signature with C64,
    // and the SYCL integration header retains this pointer in the capture ABI.
    const auto* middle=C==64 ? b.w[2] : expand;
    const auto* contract=b.w[3];
    const auto* qkv=b.w[4];
    const auto* project_w=b.w[5];
    const auto* transition_w=b.w[6];
    const auto* endpoint_w=b.w[0];
    const WindowGrid geom{pc[0],pc[C==32 ? 14 : 1],pc[C==32 ? 1 : 2],pc[C==32 ? 15 : 3]};
    const half *skip=nullptr,*skip_gain=nullptr;
    half* transition_out=nullptr;
    Transition trans{};
    if constexpr (From==Source::Up) {
        input=b.slot[5]+pc[16];
        skip=b.slot[6]+pc[18];
        skip_gain=b.slot[2]+pc[22];
        trans.coarse_pitch=pc[19];
    } else if constexpr (From==Source::Tail) {
        skip=b.slot[5];
        // The frozen tail stores the 32 skip and 32 coarse gains consecutively.
        skip_gain=raw+pc[16];
        trans.coarse_pitch=pc[28]/4;
    }
    if constexpr (To==Output::Down) {
        transition_out=C==32 ? b.slot[6] : b.slot[9]+pc[26];
        trans.width=pc[C==32 ? 17 : 21];
        trans.height=pc[C==32 ? 18 : 22];
    } else if constexpr (To==Output::Front) {
        transition_out=b.slot[5];
        trans.width=pc[0]/2;
    }

    constexpr unsigned threads=C==32 ? 4 : 8;
    q.parallel_for<ResidentBody<C,From,To,Mode>>(
      sycl::nd_range<3>{{gy,gx,threads},{1,1,threads}},small_grf,
      [=](sycl::nd_item<3> item) SYCL_ESIMD_KERNEL {
        es::slm_init<(C==32 ? (Mode>=3 ? panel : plane) : 2*plane)*sizeof(half)>();
        constexpr int act_kind=(Mode==0 || Mode==6) ? 0 : (Mode==5 ? 2 : 1);
        const unsigned wx=item.get_group(1),wy=item.get_group(0)+unsigned(wy_base),id=item.get_local_linear_id();
        const unsigned part=id%(C/32),token=C==32 ? id*16 : id/2*16;
        const Window win{2*int(wx)+geom.shift_x,2*int(wy)+geom.shift_y};
        const Window corner=win.corner(token);
        const int tile=corner.tile(geom);

        if constexpr (C==32) {
            if constexpr (From==Source::Tail)
                if(endpoint_tensor::empty_tail_window(win.x,win.y,io->w,io->h)) return;
            HalfPair y[2];
            {
                HalfPair x[2];
                if constexpr (From==Source::Front){
                    endpoint_tensor::front_input(io,corner.x,corner.y,endpoint_w,x);
                }else if constexpr (From==Source::Up){
                    const unsigned row=id/2*8,col=id%2*16;
                    const unsigned coarse_row=(wy*trans.coarse_pitch+wx)*16+row;
                    store_kv(0,row,col,up_project32(input,transition_w,coarse_row,col));
                    es::barrier();
                    {
                        const auto g0=es::block_load<half,16>(skip_gain,raw_gain_hint);
                        const auto g1=es::block_load<half,16>(skip_gain+16,raw_gain_hint);
                        H128 sk0l(0),sk0r(0),sk1l(0),sk1r(0);
                        if(tile>=0){
                            load_c32_u8(skip,unsigned(tile)*16+(token&15u),sk0l,sk0r);
                            load_c32_u8(skip,unsigned(tile)*16+((token+8)&15u),sk1l,sk1r);
                        }
                        x[0]={up_blend(coarse_pair(token,0),sk0l,g0),
                              up_blend(coarse_pair(token,16),sk0r,g1)};
                        x[1]={up_blend(coarse_pair(token+8,0),sk1l,g0),
                              up_blend(coarse_pair(token+8,16),sk1r,g1)};
                        if(tile<0){ x[0]={H128(0),H128(0)}; x[1]={H128(0),H128(0)}; }
                    }
                    es::barrier();
                }else{
                    #pragma unroll
                    for(unsigned i=0;i<2;++i){
                        const unsigned t=token+8*i;
                        if constexpr (From==Source::Tail) x[i]=gather_tail(input,skip,skip_gain,trans.coarse_pitch,corner,tile,t);
                        else {
                            const int in_tile=tile<0 ? -1 : tile-in_ty_base*geom.tiles_x;
                            if(in_tile<0) x[i]={H128(half(0)),H128(half(0))};
                            else load_c32_u8(input,unsigned(in_tile)*16+(t&15u),x[i].left,x[i].right);
                        }
                    }
                }
                ffn32<From==Source::Front || From==Source::Tail,act_kind>(x,expand,contract,ff_skip,y);
            }
            HalfPair value[2];
            {
                if constexpr (Mode==3) {
                    v32_only(y,qkv,token);
                    es::barrier();
                    attend16_fixp_vomerge(token,reinterpret_cast<const half*>(bias),0,y,attn_skip,value);
                } else if constexpr (Mode>=4) {
                    HalfPair ctx[2];
                    v32_only(y,qkv,token);
                    es::barrier();
                    attend16_fixp(token,reinterpret_cast<const half*>(bias),0,ctx);
                    project32(y,ctx,project_w,attn_skip,value);
                } else if constexpr (Mode==2) {
                    HalfPair query[2];
                    qkv32(y,qkv,half(scale[0]),token,query);
                    es::barrier();
                    attend16_vomerge(token,query,bias,0,panel,y,attn_skip,value);
                } else {
                    HalfPair query[2],ctx[2];
                    qkv32(y,qkv,half(scale[0]),token,query);
                    es::barrier();
                    attend16(token,query,bias,0,panel,ctx);
                    project32(y,ctx,project_w,attn_skip,value);
                }
            }
            if constexpr (From==Source::Tail){
                if(endpoint_tensor::live_tail_tile(corner.x,corner.y,io->w,io->h))
                    endpoint_tensor::tail_output(io,corner.x,corner.y,endpoint_w,value);
            }else if(tile>=0){
                const unsigned out_tile=unsigned(tile-out_ty_base*geom.tiles_x);
                #pragma unroll
                for(unsigned i=0;i<2;++i){
                    store_c32_u8(out,out_tile*16+8*i,value[i].left,value[i].right);
                    if constexpr (To==Output::Front) front_pool(transition_out,trans.width,corner,token+8*i,value[i]);
                }
            }
            if constexpr (To==Output::Down){
                es::barrier();
                #pragma unroll
                for(unsigned i=0;i<2;++i){
                    const unsigned m=(id/2*2+i)*4+id%2*2;
                    es::slm_block_store<half,32>(2*kv_tile(0,m,0),quant_e4m3(pool_pair(value[i].left)));
                    es::slm_block_store<half,32>(2*kv_tile(0,m,16),quant_e4m3(pool_pair(value[i].right)));
                }
                es::barrier();
                const unsigned n=id*16;
                const auto w0=load_weight_fp16<64>(transition_w,n,0),w1=load_weight_fp16<64>(transition_w,n,16);
                #pragma unroll
                for(unsigned m=0;m<16;m+=8){
                    const int x0=2*win.x,y0=2*win.y+int(m/4);
                    if(x0>=0 && x0+3<trans.width && y0>=0 && y0+1<trans.height){
                        auto acc=dot(dot(F128(0),load_kv(0,m,0),w0),load_kv(0,m,16),w1);
                        store_c_u8<64>(transition_out,pixel(x0,y0,trans.width/4),n,H128(acc));
                    }
                }
            }
        }else{
            HalfPair y[2],query[2],ctx[2],value[2];
            feed_forward64<act_kind>(input,tile,expand,middle,contract,ff_skip,token,part,y);
            #pragma unroll
            for(unsigned i=0;i<2;++i) store_pair(plane+part*panel,token+8*i,y[i]);
            es::barrier();
            const unsigned kv=part*panel;
            publish_qkv64(qkv,half(scale[part]),token,part,query,y);
            es::barrier();
            attend16(token,query,bias+part*4096,kv,plane+kv,ctx);
            es::barrier(); // K readers finish before context overwrites plane zero.
            #pragma unroll
            for(unsigned i=0;i<2;++i) store_pair(part*panel,token+8*i,ctx[i]);
            es::barrier();
            project64(y,project_w,attn_skip,token,part,value);
            if(tile>=0){
                #pragma unroll
                for(unsigned i=0;i<2;++i){
                    const unsigned row=unsigned(tile)*16+i*8;
                    store_c_u8_pair<64>(out,row,part*32,value[i].left,value[i].right);
                }
            }
            if constexpr(To==Output::Down)
                downsample64(transition_out,transition_w,win,trans.width,trans.height,id,token,part,value);
        }
    },To==Output::Front || From==Source::Tail);
}

inline void front(StageQueue& q,const Bindings& b,const PixelIO* io) {
    if(b.swin_mode==6) body<32,Source::Front,Output::Front,6>(q,b,io);
    else body<32,Source::Front,Output::Front>(q,b,io);
}

inline void tail(StageQueue& q,const Bindings& b,const PixelIO* io) {
    if(b.swin_mode==3) body<32,Source::Tail,Output::Image,3>(q,b,io);
    else body<32,Source::Tail>(q,b,io);
}

} // namespace small

inline bool record_small(StageQueue& q,unsigned ordinal,const Bindings& b,
                         int wy_base=0,int in_ty_base=0,int out_ty_base=0,unsigned wy_count=0) {
    const auto& pc=b.pc;
    if (ordinal==183) {
        const small::WindowGrid geom{pc[0],pc[1],pc[2],pc[3]};
        small::upsample64(q,geom,b.grid[0],b.grid[1],unsigned(pc[26])/4,b.slot[11]+pc[16],
            b.w[6],b.slot[9]+pc[18],b.slot[8]+pc[22],b.slot[10]);
    } else if (ordinal==188) {
        if (b.swin_mode==3) small::body<32,small::Source::Up,small::Output::Image,3>(q,b,nullptr,wy_base,in_ty_base,out_ty_base,wy_count);
        else small::body<32,small::Source::Up>(q,b,nullptr,wy_base,in_ty_base,out_ty_base,wy_count);
    } else if (ordinal==4) {
        if (b.swin_mode==4) small::body<32,small::Source::Image,small::Output::Down,4>(q,b,nullptr,wy_base,in_ty_base,out_ty_base,wy_count);
        else if (b.swin_mode==1) small::body<32,small::Source::Image,small::Output::Down,1>(q,b,nullptr,wy_base,in_ty_base,out_ty_base,wy_count);
        else small::body<32,small::Source::Image,small::Output::Down>(q,b,nullptr,wy_base,in_ty_base,out_ty_base,wy_count);
    } else if (ordinal==8) {
        if (b.swin_mode==1) small::body<64,small::Source::Image,small::Output::Down,1>(q,b);
        else small::body<64,small::Source::Image,small::Output::Down>(q,b);
    } else if ((ordinal>=1 && ordinal<=3) || (ordinal>=189 && ordinal<=191)) {
        if (b.swin_mode==4) small::body<32,small::Source::Image,small::Output::Image,4>(q,b,nullptr,wy_base,in_ty_base,out_ty_base,wy_count);
        else if (b.swin_mode==3) small::body<32,small::Source::Image,small::Output::Image,3>(q,b,nullptr,wy_base,in_ty_base,out_ty_base,wy_count);
        else if (b.swin_mode==2) small::body<32,small::Source::Image,small::Output::Image,2>(q,b,nullptr,wy_base,in_ty_base,out_ty_base,wy_count);
        else if (b.swin_mode==1) small::body<32,small::Source::Image,small::Output::Image,1>(q,b,nullptr,wy_base,in_ty_base,out_ty_base,wy_count);
        else small::body<32>(q,b,nullptr,wy_base,in_ty_base,out_ty_base,wy_count);
    } else if ((ordinal>=5 && ordinal<=7) || (ordinal>=184 && ordinal<=187)) {
        if (b.swin_mode==1) small::body<64,small::Source::Image,small::Output::Image,1>(q,b);
        else small::body<64>(q,b);
    } else {
        return false;
    }
    return true;
}
