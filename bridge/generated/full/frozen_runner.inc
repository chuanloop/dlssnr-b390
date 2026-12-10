#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ze_api.h>
#include <sycl/sycl.hpp>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <iostream>
#include "materials.hpp"
#include "graph.hpp"
#include "c32_stripes.hpp"
#include "recorded_stage2.hpp"
#include "native.hpp"
#include "window_attention.hpp"
#include "split_round1.hpp"
#include "vit.hpp"
#include "vit_s4.hpp"
#include "bindings.hpp"
#include "image_boundary.hpp"
#include "deep.hpp"
#include "small.hpp"
#include "spatial.hpp"
#include "endpoint_tensor.hpp"
#include "refit_delta.hpp"
#include "image_test.hpp"
#include "endpoint_gold.hpp"

namespace {
thread_local NativeList* current_list=nullptr;
void barrier(){if(current_list)current_list->barrier();}
struct DeviceOrCpu {
    NativeList* gpu;
    std::vector<std::unique_ptr<unsigned char[]>> host;
    half* reserve(size_t bytes,bool is_weight=false){
        if(gpu)return reinterpret_cast<half*>(gpu->alloc<unsigned char>(bytes,false,!is_weight));
        // Reserve addressable objects for the real recording closures; offline
        // only forms pointers and never executes a walker.
        auto& buf=host.emplace_back(new unsigned char[bytes]);return reinterpret_cast<half*>(buf.get());
    }
    template<class T> half* upload(const std::vector<T>& w){
        auto* dst=reserve(w.size()*sizeof(T),true);
        if(gpu)gpu->copy(dst,w.data(),w.size()*sizeof(T));
        return dst;
    }
};
#include "endpoint_memory.hpp"
// The two Split intervals restart phase numbering at ordinals 41 and 115.
bool matrix_packed_u8(unsigned ordinal) {
    if (ordinal>=72 && ordinal<=114) return true;
    return deep_ordinal(ordinal) && (deep_split_phase(ordinal)%2==1);
}
uint8_t vit_quant_kind_for(unsigned ordinal,int mode) {
    if (mode==0 || ordinal<74u || ordinal>113u) return 0u;
    const unsigned ph=(ordinal-74u)%5u;
    if (ph==3u) return 0u;
    if (mode==2) return (ph==0u || ph==1u) ? 1u : 0u;
    if (mode==4) return 2u;
    if (mode==5) return (ph==0u || ph==1u) ? 1u : 2u;
    if (mode==7) return (ordinal<89u) ? 2u : 1u;
    return 1u;
}
uint8_t refit_swin_mode_for(unsigned ord,int level) {
    if (level<=0) return 0u;
    if (ord==0u) return (level>=2) ? 6u : 0u;
    if (level>=2 && (ord==1u || ord==3u || ord==4u)) return 4u;
    if (ord==188u || ord==189u || ord==192u) return 3u;
    if (ord==190u || ord==191u) return 2u;
    if ((ord>=1u && ord<=14u) ||
        (ord>=17u && ord<=38u && (ord-17u)%3u==0u) ||
        ord==148u ||
        (ord>=152u && ord<=170u && (ord-152u)%3u==0u) ||
        ord==174u ||
        (ord>=178u && ord<=182u) ||
        (ord>=184u && ord<=187u))
        return 1u;
    return 0u;
}
struct C32StripePorts {
    std::vector<unsigned> live_ins;
    std::vector<unsigned> exits;
};

C32StripePorts c32_stripe_ports(const Graph& g,unsigned entry) {
    const auto& input=g.passes.at(entry).desc;
    const auto& output=g.passes.at(entry+3).desc;
    if(entry==1)
        return {{input.at(2).resource},{output.at(3).resource,output.at(6).resource}};
    return {{input.at(5).resource,input.at(6).resource},{output.at(3).resource}};
}
struct Runner{
    EndpointMemory endpoints;
    const Graph& g;
    std::vector<half*> mem;
    std::vector<Bindings> frames;
    std::map<unsigned,C32Stripes> stripes;
    half *stripe_a{},*stripe_b{};
    size_t l3_bytes=0;
    unsigned s4_extra_launches=0;
    int vit_s4_mode=0;
    int refit_level=0;
    bool refit_active=false;
    int refit_sink_mode=0;
    Runner(const Graph& graph,DeviceOrCpu& dev,bool need_images,unsigned first=0,unsigned last=192,
           const std::string& stripe_option="0",const fs::path& refit_delta_path={},
           int refit_lvl=0,int sink_mode=0):g(graph),mem(g.resources.size()),frames(g.passes.size()),refit_level(refit_lvl),refit_sink_mode(sink_mode){
        if(need_images)endpoints.reserve(dev);
        std::map<int,half*> pools;
        for(auto [pool,bytes]:g.pools)pools[pool]=dev.reserve(bytes);
        // Across ordinals the two C128 window planes and the pool means
        // have disjoint lifetimes. Within an ordinal Y and T cannot alias.
        const auto pool_bytes=[&](unsigned ordinal, unsigned channels) {
            const auto& pc=g.passes.at(ordinal).pc;
            return size_t(pc[21])*pc[22]*channels*sizeof(half);
        };
        size_t scratch_bytes=std::max(pool_bytes(16,128),pool_bytes(40,256));
        for(unsigned i=0;i<g.passes.size();++i){
            if((i>=9 && i<=13) || (i>=178 && i<=182)){
                const auto& grid=g.passes[i].grid;
                scratch_bytes=std::max(scratch_bytes,size_t(grid[0])*grid[1]*64*128*2*sizeof(uint8_t));
            }
            if((i>=17 && i<=35 && (i-17)%3==0) || (i>=152 && i<=170 && (i-152)%3==0)){
                const auto& grid=g.passes[i].grid;
                const unsigned rows=spatial_deep::spatial_strip_rows(grid[0],grid[1],256);
                if(rows<grid[1])
                    scratch_bytes=std::max(scratch_bytes,size_t(grid[0])*rows*64u*256u*2u*sizeof(half));
            }
        }
        const size_t queried_l3=dev.gpu && stripe_option=="auto" ? dev.gpu->l3_cache_bytes() : 0;
        l3_bytes=queried_l3 ? queried_l3 : fallback_l3;
        size_t words_a=0,words_b=0;
        for(unsigned entry:{1u,188u}) {
            if(first>entry || last<entry+3) continue;
            auto plan=plan_c32_stripes(g.passes,entry,l3_bytes,stripe_option);
            if(plan.stripes.empty()) continue;
            words_a=std::max(words_a,plan.words_a);
            words_b=std::max(words_b,plan.words_b);
            stripes.emplace(entry,std::move(plan));
        }
        scratch_bytes=std::max(scratch_bytes,(words_a+words_b)*sizeof(half));
        half* scratch=dev.reserve(scratch_bytes);
        stripe_a=scratch;
        stripe_b=scratch+words_a;
        using Key=std::tuple<std::string,size_t,int,int,std::string,bool>;
        std::map<Key,const half*> packed;
        std::map<Key,std::pair<const half*,const float*>> packed_s4,packed_s8;
        std::map<std::string,half*> cold;
        if (dev.gpu) {
            const char* s4_env=std::getenv("NR_V08_VIT_S4");
            if (s4_env && *s4_env) {
                vit_s4_mode=std::atoi(s4_env);
            } else if (refit_level>=3) {
                // v5.0.1: L3 uses fused INT4 ViT (halves ViT weight bandwidth!)
                vit_s4_mode=6;
            } else if (refit_level>=1) {
                // v4.0.1 49dB Alignment: L1/L2 uses lossless original weights + INT8 ViT (48.09 dB @ 1440p vs RTX 5090!)
                vit_s4_mode=4;
            }
            if (vit_s4_mode<0 || vit_s4_mode>7) vit_s4_mode=0;
        }
        refit::DeltaArchive refit_delta;
        const int delta_level=(refit_level>=3)?3:((refit_level==2)?1:0);
        if (dev.gpu && delta_level>0 && !refit_delta_path.empty()) {
            if (refit_delta.load(refit_delta_path,delta_level,refit_sink_mode==1)) {
                refit_active=true;
            } else {
                std::fprintf(stderr,"[nrvk-l0] refit delta missing (%s), falling back to lossless\n",
                             refit_delta_path.string().c_str());
            }
        }
        // Keep descriptor offsets for auxiliary data. Only upload material spans outside
        // the matrices: the walkers access every matrix through its packed binding.
        std::map<std::string,std::set<std::pair<size_t,size_t>>> matrix_spans;
        for(const auto& pass:g.passes) for(const auto& v:pass.matrices){
            const auto& bind=pass.desc.at(v.slot);
            const size_t begin=bind.offset/2+v.offset;
            matrix_spans[g.resources.at(bind.resource).file].emplace(begin,begin+size_t(v.k)*v.n);
        }
        size_t unique=0,words=0,u8_bytes=0,u8_views=0,fp16_views=0,s4_views=0,s4_bytes=0,s4_scale_bytes=0;std::set<std::string> verified_files;
        const char* ch_env=std::getenv("NR_V08_CONST_HEADS");
        const bool use_const_heads=dev.gpu && !(ch_env && std::strcmp(ch_env,"0")==0);
        unsigned const_heads_skipped=0, const_heads_total=0;
        for(size_t id=0;id<g.resources.size();++id){
            const auto& res=g.resources[id];
            if(res.pool>=0){mem[id]=pools.at(res.pool);continue;}
            std::vector<std::pair<int,MatrixView>> views;
            bool bound=false;
            for(unsigned i=0;i<frames.size();++i){
                const auto& p=g.passes[i];
                for(const auto& [s,b]:p.desc) bound|=b.resource==id;
                for(const auto& v:p.matrices) if(p.desc.at(v.slot).resource==id)views.emplace_back(i,v);
            }
            if(!bound) continue;
            if(res.file=="-"||res.bytes%2)throw std::runtime_error("Missing mutable pool or halfword alignment: "+res.name);
            auto raw=read_exact<Word>(res.file,res.bytes/2);
            if(refit_active) refit_delta.patch_resource(res.name,raw,views,g);
            Words recovered=raw;
            auto found=cold.find(res.file);
            if(found==cold.end()){
                auto* dst=dev.reserve(res.bytes);
                size_t pos=0;
                for(auto [begin,end]:matrix_spans[res.file]){
                    if(end>raw.size())throw std::runtime_error("Matrix outside frozen material");
                    if(dev.gpu && pos<begin)dev.gpu->copy(dst+pos,raw.data()+pos,2*(begin-pos));
                    pos=std::max(pos,end);
                }
                if(dev.gpu && pos<raw.size())dev.gpu->copy(dst+pos,raw.data()+pos,2*(raw.size()-pos));
                found=cold.emplace(res.file,dst).first;
            }
            mem[id]=found->second;
            if(use_const_heads){
                for(unsigned ord=0;ord<frames.size();++ord){
                    if(((ord>=41&&ord<=72)||(ord>=115&&ord<=146)) && deep_split_phase(ord)==2){
                        const auto it_aux=g.passes[ord].desc.find(1);
                        if(it_aux!=g.passes[ord].desc.end() && it_aux->second.resource==id){
                            const size_t word_off=it_aux->second.offset/2;
                            if(word_off*2+(65536+16)*sizeof(float)<=raw.size()*2){
                                const float* aux=reinterpret_cast<const float*>(raw.data()+word_off);
                                uint32_t mask=0;
                                for(unsigned h=0;h<16;++h){
                                    const float s=aux[65536+h],bound=1.2f*std::fabs(s)+0.05f;
                                    float mx=-1e30f;
                                    for(unsigned k=0;k<4096;++k){ const float v=aux[h*4096+k]; if(v>mx)mx=v; }
                                    if(mx+bound<=-6.25f){ mask|=(1u<<h); ++const_heads_skipped; }
                                    ++const_heads_total;
                                }
                                frames[ord].const_head_mask=mask;
                            }
                        }
                    }
                }
            }
            for(auto [ord,v]:views){
                const auto byte_offset=g.passes[ord].desc.at(v.slot).offset;
                const bool compressed=matrix_packed_u8(ord);
                const Key key={res.file,byte_offset/2+v.offset,v.k,v.n,v.layout,compressed};
                const uint8_t qkind=(dev.gpu && v.dest>=0) ? vit_quant_kind_for(unsigned(ord),vit_s4_mode) : 0u;
                auto it=packed.find(key);
                if(it==packed.end() || (v.dest>=0 && qkind==0u && !it->second)){
                    const half* ptr=nullptr;
                    if(qkind==0u){
                        if(!compressed){
                            auto data=pack_view(raw,v,byte_offset/2,dev.gpu?nullptr:&recovered);
                            if(v.dest>=0)ptr=dev.upload(data);
                        }else{
                            auto data=pack_view<uint8_t>(raw,v,byte_offset/2,dev.gpu?nullptr:&recovered);
                            if(v.dest>=0)ptr=dev.upload(data);
                        }
                    }
                    if(it==packed.end()){
                        it=packed.emplace(key,ptr).first;
                        ++unique;words+=size_t(v.k)*v.n;
                        if(!compressed)++fp16_views;else{++u8_views;u8_bytes+=size_t(v.k)*v.n;}
                    }else if(qkind==0u) it->second=ptr;
                }
                if(qkind==1u){
                    auto it4=packed_s4.find(key);
                    if(it4==packed_s4.end()){
                        auto s4=pack_view_s4(raw,v,byte_offset/2,vit_s4_mode!=3);
                        const half* wptr=dev.upload(s4.data);
                        const float* sptr=reinterpret_cast<const float*>(dev.upload(s4.scales));
                        s4_bytes+=s4.data.size()*4;
                        s4_scale_bytes+=s4.scales.size()*4;
                        ++s4_views;
                        it4=packed_s4.emplace(key,std::make_pair(wptr,sptr)).first;
                    }
                    frames[ord].w.at(v.dest)=it4->second.first;
                    frames[ord].w_scale=it4->second.second;
                    frames[ord].vit_quant_kind=1u;
                }else if(qkind==2u){
                    auto it8=packed_s8.find(key);
                    if(it8==packed_s8.end()){
                        auto s8=pack_view_s8(raw,v,byte_offset/2);
                        const half* wptr=dev.upload(s8.data);
                        const float* sptr=reinterpret_cast<const float*>(dev.upload(s8.scales));
                        s4_bytes+=s8.data.size()*4;
                        s4_scale_bytes+=s8.scales.size()*4;
                        ++s4_views;
                        it8=packed_s8.emplace(key,std::make_pair(wptr,sptr)).first;
                    }
                    frames[ord].w.at(v.dest)=it8->second.first;
                    frames[ord].w_scale=it8->second.second;
                    frames[ord].vit_quant_kind=2u;
                }else if(v.dest>=0)frames[ord].w.at(v.dest)=it->second;
            }
            if(!dev.gpu){if(recovered!=raw)throw std::runtime_error("Entire material roundtrip failed: "+res.name);verified_files.insert(res.file);}
        }
        // Pool lifetimes were colored per ordinal. With stripes, every exit
        // write happens while the entry's full-frame inputs still have readers.
        for(const auto& [entry,plan]:stripes) {
            const auto ports=c32_stripe_ports(g,entry);
            for(unsigned rid:ports.exits) {
                if(std::any_of(ports.live_ins.begin(),ports.live_ins.end(),
                               [&](unsigned input){return mem.at(input)==mem.at(rid);})) {
                    mem.at(rid)=dev.reserve(g.resources.at(rid).bytes);
                    std::cout<<"STRIPE_LIVE_IN_PROTECTION entry="<<entry
                             <<" exit="<<g.resources.at(rid).name
                             <<" bytes="<<g.resources.at(rid).bytes<<"\n";
                }
            }
        }
        unsigned max_vit_rows=0;
        for(unsigned i=0;i<frames.size();++i)
            if(vit_quant_kind_for(i,vit_s4_mode)!=0u)
                max_vit_rows=std::max(max_vit_rows,unsigned(g.passes[i].pc[0]));
        const unsigned q_mpad=max_vit_rows ? std::max(32u,((max_vit_rows+31u)/32u)*32u) : 0u;
        const bool need_q1=(vit_s4_mode==4 || vit_s4_mode==6 || vit_s4_mode==7);
        int8_t* q_buf=q_mpad ? reinterpret_cast<int8_t*>(dev.reserve(size_t(q_mpad)*4096u)) : nullptr;
        float* q_scale=q_mpad ? reinterpret_cast<float*>(dev.reserve(32u*size_t(q_mpad)*sizeof(float))) : nullptr;
        int8_t* q_buf1=(q_mpad && need_q1) ? reinterpret_cast<int8_t*>(dev.reserve(size_t(q_mpad)*4096u)) : nullptr;
        float* q_scale1=(q_mpad && need_q1) ? reinterpret_cast<float*>(dev.reserve(32u*size_t(q_mpad)*sizeof(float))) : nullptr;
        for(unsigned i=0;i<frames.size();++i){
            auto& b=frames[i];const auto& p=g.passes[i];
            b.grid=p.grid;b.pc=p.pc;b.scratch=scratch;b.barrier=barrier;
            b.q_buf=q_buf;b.q_scale=q_scale;b.q_buf1=q_buf1;b.q_scale1=q_scale1;b.q_mpad=q_mpad;b.vit_s4_mode=vit_s4_mode;
            b.swin_mode=refit_active ? refit_swin_mode_for(i,delta_level) : 0u;
            if(b.w_scale && !need_q1) ++s4_extra_launches;
            for(auto [slot,desc]:p.desc)b.slot.at(slot)=mem.at(desc.resource)+desc.offset/2;
            if(deep_ordinal(i))deep_bind(b,i);
        }
        if(need_q1 && q_mpad) s4_extra_launches=(vit_s4_mode==7) ? 10u : 9u;
        if(refit_active && dev.gpu)
            std::fprintf(stderr,"[nrvk-l0] refit_delta loaded level=%d sink=%d entries=%zu matrices=%u scales=%u aux=%u fixp=%u\n",
                         refit_level,refit_sink_mode,refit_delta.entries.size(),refit_delta.applied_matrices,
                         refit_delta.applied_scales,refit_delta.applied_aux,refit_delta.applied_fixp);
        if(vit_s4_mode && dev.gpu)
            std::fprintf(stderr,"[nrvk-l0] vit_s4 mode=%d views=%zu s4_bytes=%zu scale_bytes=%zu q_mpad=%u extra_launches=%u\n",
                         vit_s4_mode,s4_views,s4_bytes,s4_scale_bytes,q_mpad,s4_extra_launches);
        if(unique!=360 || u8_views!=66 || fp16_views!=294 || u8_bytes!=110100480 || words!=143832064)
            throw std::runtime_error("Unexpected encoded matrix inventory");
        std::cout<<"WEIGHT_STORAGE u8_views="<<u8_views<<" u8_bytes="<<u8_bytes<<" fp16_views="<<fp16_views
                 <<" fp16_bytes="<<2*(words-u8_bytes)<<" total_bytes="<<u8_bytes+2*(words-u8_bytes)<<"\n";
        std::cout<<"MATERIALS files="<<cold.size()<<" verified_file_roundtrips="<<verified_files.size()<<" unique_matrix_views="<<unique<<" fp16_words_roundtrip="<<words<<" scratch_bytes="<<scratch_bytes<<"\n";
    }
    void record(StageQueue& q,unsigned i,bool fuse) {
        auto& b=frames.at(i); b.fused=fuse && (i<=8 || i>=183);
        if(i==0){
            endpoint_front(q,b,endpoints.parameters);
        } else if(i==192){
            endpoint_tail(q,b,endpoints.parameters);
        } else if(!record_deep(q,i,b)&&!record_spatial(q,i,b))throw std::runtime_error("No native body for ordinal "+std::to_string(i));
        barrier();
    }
    // Return the last ordinal whose output is materialized at this point.
    unsigned record_step(StageQueue& q,unsigned i,bool fuse,bool striping) {
        if(striping && ((i>=9 && i<=13) || (i>=178 && i<=182))){
            auto& b=frames.at(i); b.fused=fuse && (i<=8 || i>=183);
            if(!record_spatial(q,i,b,true)) throw std::runtime_error("Missing C128 spatial kernel");
            barrier();
            return i;
        }
        if(striping && ((i>=17 && i<=35 && (i-17)%3==0) || (i>=152 && i<=170 && (i-152)%3==0))){
            const auto& f0=frames.at(i);
            const unsigned gy=f0.grid[1],gx=f0.grid[0];
            const unsigned rows=spatial_deep::spatial_strip_rows(gx,gy,256);
            if(rows<gy){
                const auto& f1=frames.at(i+1);
                const auto& f2=frames.at(i+2);
                auto* y=f0.scratch;
                auto* t=y+size_t(gx)*rows*64u*256u;
                for(unsigned wy=0;wy<gy;wy+=rows){
                    const unsigned cnt=std::min(rows,gy-wy);
                    dispatch_ffn<256>(q,f0,y,wy,cnt);
                    barrier();
                    spatial_deep::attention<256,false,false>(q,f1,y,t,cnt);
                    barrier();
                    spatial_deep::output<256,false,false>(q,f2,y,t,f2.w[4],f2.slot[0]+f2.pc[18],f2.slot[3],wy,cnt);
                    barrier();
                }
                return i+2;
            }
        }
        auto it=stripes.find(i);
        if(!striping || it==stripes.end()){
            record(q,i,fuse);
            return i;
        }
        for(const auto& stripe:it->second.stripes){
            for(unsigned pass=0;pass<4;++pass){
                auto b=frames.at(i+pass);
                if(pass>0) b.slot[2]=(pass==2 ? stripe_a : stripe_b);
                if(pass<3) b.slot[3]=(pass==1 ? stripe_a : stripe_b);
                const int in_base=pass ? stripe[pass-1].tile_base : 0;
                const int out_base=pass==3 ? 0 : stripe[pass].tile_base;
                if(!record_small(q,i+pass,b,stripe[pass].first,in_base,out_base,stripe[pass].count))
                    throw std::runtime_error("Missing C32 stripe kernel");
                barrier();
            }
        }
        return i+3;
    }
    bool stripe_intermediate(unsigned ordinal) const {
        for(const auto& [first,plan]:stripes)
            if(ordinal>=first && ordinal<first+3) return true;
        return false;
    }
    unsigned stripe_count(unsigned entry) const {
        const auto it=stripes.find(entry);
        return it==stripes.end() ? 0u : unsigned(it->second.stripes.size());
    }

};
void check_stripe_coverage(const Graph& g,unsigned first,const C32Stripes& plan) {
    const unsigned tx=g.passes[first].pc[0],ty=g.passes[first].pc[14];
    std::vector<unsigned> exits(tx*ty);
    for(const auto& stripe:plan.stripes){
        std::set<unsigned> previous;
        for(unsigned stage=0;stage<4;++stage){
            const auto& p=g.passes[first+stage];
            const auto& slice=stripe[stage];
            small::WindowGrid geom{p.pc[0],p.pc[14],p.pc[1],p.pc[15]};
            std::set<unsigned> produced;
            for(unsigned wy=slice.first;wy<slice.first+slice.count;++wy)
                for(unsigned wx=0;wx<p.grid[0];++wx){
                    const small::Window win{2*int(wx)+geom.shift_x,2*int(wy)+geom.shift_y};
                    for(unsigned token=0;token<64;token+=16){
                        const int tile=win.corner(token).tile(geom);
                        if(tile<0) continue;
                        if(!produced.insert(unsigned(tile)).second || (stage && !previous.count(tile)))
                            throw std::runtime_error("C32 stripe tile coverage or producer ordering");
                        const size_t capacity=stage==1 ? plan.words_a : plan.words_b;
                        if(stage<3 && (tile<slice.tile_base*int(tx) ||
                           (size_t(tile-slice.tile_base*tx)+1)*16*32>capacity))
                            throw std::runtime_error("C32 stripe store outside scratch arena");
                        if(stage==3) ++exits.at(tile);
                    }
                }
            previous.swap(produced);
        }
    }
    if(std::any_of(exits.begin(),exits.end(),[](unsigned n){return n!=1;}))
        throw std::runtime_error("C32 stripe exits must cover the frame exactly once");
}

}
