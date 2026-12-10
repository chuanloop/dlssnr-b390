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
    if (ordinal>=24 && ordinal<=66) return true;
    return deep_ordinal(ordinal) && deep_split_phase(ordinal)%2==1;
}
uint8_t vit_quant_kind_for(unsigned ordinal,int mode) {
    if (mode==0 || ordinal<26u || ordinal>65u) return 0u;
    const unsigned ph=(ordinal-26u)%5u;
    if (ph==3u) return 0u;
    if (mode==2) return (ph==0u || ph==1u) ? 1u : 0u;
    if (mode==4) return 2u;
    if (mode==5) return (ph==0u || ph==1u) ? 1u : 2u;
    return 1u;
}
struct C32StripePorts {
    std::vector<unsigned> live_ins;
    std::vector<unsigned> exits;
};

C32StripePorts c32_stripe_ports(const Graph& g,unsigned entry) {
    const auto& input=g.passes.at(entry).desc;
    const auto& output=g.passes.at(entry+1).desc;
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
    Runner(const Graph& graph,DeviceOrCpu& dev,bool need_images,unsigned first=0,unsigned last=94,
           const std::string& stripe_option="0"):g(graph),mem(g.resources.size()),frames(g.passes.size()){
        if(need_images)endpoints.reserve(dev);
        std::map<int,half*> pools;
        for(auto [pool,bytes]:g.pools)pools[pool]=dev.reserve(bytes);
        // Across ordinals the two C128 window planes and the pool means
        // have disjoint lifetimes. Within an ordinal Y and T cannot alias.
        const auto pool_bytes=[&](unsigned ordinal, unsigned channels,unsigned width_index=21,unsigned height_index=22) {
            const auto& pc=g.passes.at(ordinal).pc;
            return size_t(pc[width_index])*pc[height_index]*channels*sizeof(half);
        };
        size_t scratch_bytes=std::max({pool_bytes(2,32,17,18),pool_bytes(6,64),pool_bytes(10,128),pool_bytes(16,256)});
        for(unsigned i=0;i<g.passes.size();++i){
            if(i==7 || i==88){
                const auto& grid=g.passes[i].grid;
                scratch_bytes=std::max(scratch_bytes,size_t(grid[0])*grid[1]*64*128*2*sizeof(half));
            }
        }
        const size_t queried_l3=dev.gpu && stripe_option=="auto" ? dev.gpu->l3_cache_bytes() : 0;
        l3_bytes=queried_l3 ? queried_l3 : fallback_l3;
        size_t words_a=0,words_b=0;
        for(unsigned entry:{1u,92u}) {
            if(first>entry || last<entry+1) continue;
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
            vit_s4_mode=(s4_env && *s4_env) ? std::atoi(s4_env) : 0;
            if (vit_s4_mode<0 || vit_s4_mode>5) vit_s4_mode=0;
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
            Words recovered;if(!dev.gpu)recovered=raw;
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
        int8_t* q_buf=q_mpad ? reinterpret_cast<int8_t*>(dev.reserve(size_t(q_mpad)*4096u)) : nullptr;
        float* q_scale=q_mpad ? reinterpret_cast<float*>(dev.reserve(32u*size_t(q_mpad)*sizeof(float))) : nullptr;
        int8_t* q_buf1=(q_mpad && vit_s4_mode==4) ? reinterpret_cast<int8_t*>(dev.reserve(size_t(q_mpad)*4096u)) : nullptr;
        float* q_scale1=(q_mpad && vit_s4_mode==4) ? reinterpret_cast<float*>(dev.reserve(32u*size_t(q_mpad)*sizeof(float))) : nullptr;
        for(unsigned i=0;i<frames.size();++i){
            auto& b=frames[i];const auto& p=g.passes[i];
            b.grid=p.grid;b.pc=p.pc;b.scratch=scratch;b.barrier=barrier;
            b.q_buf=q_buf;b.q_scale=q_scale;b.q_buf1=q_buf1;b.q_scale1=q_scale1;b.q_mpad=q_mpad;b.vit_s4_mode=vit_s4_mode;
            if(b.w_scale) ++s4_extra_launches;
            for(auto [slot,desc]:p.desc)b.slot.at(slot)=mem.at(desc.resource)+desc.offset/2;
            if(deep_ordinal(i))deep_bind(b,i);
        }
        if(vit_s4_mode && dev.gpu)
            std::fprintf(stderr,"[nrvk-l0] vit_s4 mode=%d views=%zu s4_bytes=%zu scale_bytes=%zu q_mpad=%u extra_launches=%u\n",
                         vit_s4_mode,s4_views,s4_bytes,s4_scale_bytes,q_mpad,s4_extra_launches);
        if(unique!=152 || u8_views!=42 || u8_bytes!=103809024 || cold.size()!=70 || (!dev.gpu && verified_files.size()!=70)) throw std::runtime_error("Unexpected Small material inventory");
        std::cout<<"WEIGHT_STORAGE u8_views="<<u8_views<<" u8_bytes="<<u8_bytes<<" fp16_views="<<fp16_views
                 <<" fp16_bytes="<<2*(words-u8_bytes)<<" total_bytes="<<u8_bytes+2*(words-u8_bytes)<<"\n";
        std::cout<<"MATERIALS files="<<cold.size()<<" verified_file_roundtrips="<<verified_files.size()<<" unique_matrix_views="<<unique<<" fp16_words_roundtrip="<<words<<" scratch_bytes="<<scratch_bytes<<"\n";
    }
    void record(StageQueue& q,unsigned i,bool fuse) {
        auto& b=frames.at(i); b.fused=fuse;
        if(i==0){
            endpoint_front(q,b,endpoints.parameters);
        } else if(i==94){
            endpoint_tail(q,b,endpoints.parameters);
        } else if(!record_deep(q,i,b)&&!record_spatial(q,i,b))throw std::runtime_error("No native body for ordinal "+std::to_string(i));
        barrier();
    }
    // Return the last ordinal whose output is materialized at this point.
    unsigned record_step(StageQueue& q,unsigned i,bool fuse,bool striping) {
        auto it=stripes.find(i);
        if(!striping || it==stripes.end()){
            record(q,i,fuse);
            return i;
        }
        for(const auto& stripe:it->second.stripes){
            for(unsigned pass=0;pass<2;++pass){
                auto b=frames.at(i+pass);
                if(pass) b.slot[2]=stripe_b;
                else b.slot[3]=stripe_b;
                const int in_base=pass ? stripe[0].tile_base : 0;
                const int out_base=pass ? 0 : stripe[0].tile_base;
                if(!record_small(q,i+pass,b,stripe[pass].first,in_base,out_base,stripe[pass].count))
                    throw std::runtime_error("Missing C32 stripe kernel");
                barrier();
            }
        }
        if(i==1){c32_downsample(q,frames.at(2));barrier();}
        return i+1;
    }
    bool stripe_intermediate(unsigned ordinal) const {
        for(const auto& [first,plan]:stripes)
            if(ordinal>=first && ordinal==first) return true;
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
        for(unsigned stage=0;stage<2;++stage){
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
                        const size_t capacity=plan.words_b;
                        if(stage==0 && (tile<slice.tile_base*int(tx) ||
                           (size_t(tile-slice.tile_base*tx)+1)*16*32>capacity))
                            throw std::runtime_error("C32 stripe store outside scratch arena");
                        if(stage==1) ++exits.at(tile);
                    }
                }
            previous.swap(produced);
        }
    }
    if(std::any_of(exits.begin(),exits.end(),[](unsigned n){return n!=1;}))
        throw std::runtime_error("C32 stripe exits must cover the frame exactly once");
}

void check_runtime_geometry(const Graph& g,unsigned expected_k) {
    const auto& head=g.passes.at(25).pc;
    const unsigned sw=head[0],sh=head[1],vw=head[28],vh=head[29],rows=vw*vh;
    if(sw%4 || sh%4 || vw%4 || vh%4 || sw/2>vw || sh/2>vh)
        throw std::runtime_error("Unsupported Split16/ViT geometry");
    for(unsigned o=26;o<=65;++o){
        const auto& p=g.passes[o].pc;
        if(unsigned(p[0])!=rows || p[1]<p[0] || p[1]%64)
            throw std::runtime_error("ViT token/softmax padding mismatch");
    }
    const RowDivisor divisor(vw);
    std::vector<unsigned> blended(sw*sh/8);
    for(unsigned i=0;i<rows;i+=2){
        const unsigned y=divisor.quotient(i),x=i-y*vw;
        if(y!=i/vw || x!=i%vw) throw std::runtime_error("ViT raster division mismatch");
        if(2*x<sw && 2*y<sh) ++blended.at(deep_split_row(2*x,2*y,sw)/8);
    }
    if(std::any_of(blended.begin(),blended.end(),[](unsigned n){return n!=1;}))
        throw std::runtime_error("DeepVitBlend does not uniquely cover Split16 half-tiles");
    for(unsigned o:{19u,23u,69u,73u}){
        const auto& p=g.passes[o].pc;
        std::vector<unsigned> covered(sw*sh/16);
        for(unsigned wy=0;wy<unsigned(p[5]);++wy)
            for(unsigned wx=0;wx<unsigned(p[4]);++wx)
                for(unsigned slot=0;slot<4;++slot) {
                    const int tile=deep_shifted_tile(wx,wy,slot,sw,sh,p[6],p[7]);
                    if(tile>=0) ++covered.at(tile);
                }
        if(std::any_of(covered.begin(),covered.end(),[](unsigned n){return n!=1;}))
            throw std::runtime_error("Split16 shifted windows do not cover each live tile once");
    }
    // Active pooling owns a disjoint 2x2 square per Split16 tile, and the
    // last tile row/column owns every padded token exactly once.
    std::vector<unsigned> pooled(rows);
    for(unsigned y=0;y<sh/4;++y)
        for(unsigned x=0;x<sw/4;++x) {
            const unsigned end_x=x+1==sw/4 ? vw : 2*x+2;
            const unsigned end_y=y+1==sh/4 ? vh : 2*y+2;
            for(unsigned py=2*y;py<end_y;++py)
                for(unsigned px=2*x;px<end_x;++px) ++pooled.at(py*vw+px);
        }
    if(std::any_of(pooled.begin(),pooled.end(),[](unsigned n){return n!=1;}))
        throw std::runtime_error("DeepSplitDown does not cover the padded ViT raster");
    DeviceOrCpu dev{nullptr};
    Runner runner(g,dev,true,0,94,"auto");
    unsigned walkers=0;
    StageQueue q([&](const KernelLaunch& k){
        for(unsigned a=0;a<3;++a)
            if(!k.local[a] || !k.groups[a]) throw std::runtime_error("Empty native geometry walker");
        ++walkers;
    });
    for(unsigned i=0;i<95;++i) runner.record(q,i,true);
    const unsigned unstriped=walkers;
    walkers=0;
    for(unsigned i=0;i<95;++i) i=runner.record_step(q,i,true,true);
    if(runner.stripe_count(1)!=expected_k || runner.stripe_count(92)!=expected_k ||
       walkers!=unstriped+4*(expected_k-1))
        throw std::runtime_error("Unexpected automatic stripe plan");
    for(const auto& [entry,plan]:runner.stripes) {
        check_stripe_coverage(g,entry,plan);
        const auto ports=c32_stripe_ports(g,entry);
        for(unsigned input:ports.live_ins)
            for(unsigned output:ports.exits)
                if(runner.mem.at(input)==runner.mem.at(output))
                    throw std::runtime_error("C32 stripe output aliases a live full-frame input");
    }
    std::cout<<"MULTIRES "<<g.passes[94].pc[20]<<"x"<<g.passes[94].pc[21]
             <<" encoder_k="<<runner.stripe_count(1)<<" decoder_k="<<runner.stripe_count(92)
             <<" vit_rows="<<rows<<" split="<<sw<<"x"<<sh<<" padding="<<g.passes[29].pc[1]-int(rows)
             <<" default_launches="<<unstriped<<" stripe_launches="<<walkers<<" PASS\n";
}

struct Snapshot{int ordinal,rid;size_t bytes;std::string path;};
struct Compare {size_t diff=0,over=0;unsigned worst=0;
    void word(Word a,Word b){
        auto key=[](Word x){return (x&32768)?32768-int(x&32767):32768+int(x);};
        unsigned e=((a&0x7c00)==0x7c00||(b&0x7c00)==0x7c00)?65535:unsigned(std::abs(key(a)-key(b)));
        diff+=a!=b; over+=e>1; worst=std::max(worst,e);
    }
};
std::vector<Snapshot> snapshots(const fs::path& file){
    std::ifstream in(file);std::vector<Snapshot> all;Snapshot x;
    while(in>>x.ordinal>>x.rid>>x.bytes){in.get();std::getline(in,x.path);all.push_back(x);}
    if(!in.eof())throw std::runtime_error("Invalid native fixture table");
    return all;
}
void check_scope(const Graph& g,const Snapshot& s){
    if(s.rid<0||size_t(s.rid)>=g.resources.size()||g.resources[s.rid].file!="-"||s.bytes==0||s.bytes%2||s.bytes>g.resources[s.rid].bytes)
        throw std::runtime_error("Invalid live activation range");
}
Words snapshot_words(const Graph&,const Snapshot& snapshot) {
    return read_exact<Word>(fs::u8path(snapshot.path),snapshot.bytes/2);
}
double quantile(const std::vector<double>& a,unsigned q){return q==50?(a[(a.size()-1)/2]+a[a.size()/2])*0.5:a[(a.size()*q+99)/100-1];}
void statistics(const char* label,std::vector<double>& v){std::sort(v.begin(),v.end()); std::cout<<label<<" count="<<v.size()<<" median_us="<<quantile(v,50)<<" p95_us="<<quantile(v,95)<<" p99_us="<<quantile(v,99)<<" p99_over_median="<<quantile(v,99)/quantile(v,50)<<"\n";}
}
int main(int argc,char** argv) try {
    const auto dir=fs::absolute(fs::u8path(argv[0])).parent_path();
    if(argc==4 && std::string(argv[1])=="cpu-geometry"){
        check_runtime_geometry(Graph(fs::u8path(argv[2])),unsigned(std::stoul(argv[3])));
        return 0;
    }
    const char* route_env=std::getenv("NR_STAGE2_ROUTE_DIR");
    const auto plan_dir=route_env && argc==9 && std::string(argv[1])=="gpu" ? fs::u8path(route_env) : dir;
    Graph g(plan_dir);
    if(argc==2 && std::string(argv[1])=="cpu"){
        DeviceOrCpu dev{nullptr};Runner runner(g,dev,true);std::map<std::string,std::string> abi;unsigned calls=0;std::map<std::string,unsigned> per_pass;std::map<std::string,std::array<unsigned,3>> workgroups;
        unsigned ordinal=0;
        StageQueue q([&](const KernelLaunch& k){
            const std::string symbol=k.name;
            const unsigned threads=k.local[0]*k.local[1]*k.local[2]*k.groups[0]*k.groups[1]*k.groups[2];
            std::cout<<"GEOMETRY "<<ordinal<<' '<<symbol<<' '<<threads<<' '<<k.local[0]*k.local[1]*k.local[2]<<"\n";
            if(k.indirect_device!=(ordinal==0 || ordinal==94))
                throw std::runtime_error("PixelIO indirect access binding differs at "+symbol);
            if(k.indirect_device){
                const auto& grid=g.passes[ordinal].grid;
                const std::array<unsigned,3> expected={1,grid[0],grid[1]};
                if(k.groups!=expected || k.local!=std::array<unsigned,3>{4,1,1})
                    throw std::runtime_error("One resident workgroup per endpoint window required: "+symbol);
            }
            if(workgroups.emplace(k.name,k.local).first->second!=k.local)throw std::runtime_error("Variable local geometry for a cached Level Zero kernel");
            if(std::any_of(k.groups.begin(),k.groups.end(),[](unsigned n){return !n;})) throw std::runtime_error("Zero-sized dispatch");
            std::string args;for(unsigned j=0;j<k.arg_count;++j){
                auto& arg=k.args[j];if(arg.pointer && !*reinterpret_cast<void* const*>(arg.data))throw std::runtime_error("Null argument "+std::to_string(j)+" at ordinal "+std::to_string(ordinal)+" kernel "+k.name);
                args+=" "+std::string(arg.pointer?"p":"v")+std::to_string(arg.size);
            }
            if(abi.emplace(k.name,args).first->second!=args)throw std::runtime_error("Unstable host ABI");
            ++calls;++per_pass[k.name];
        });
        for(bool fuse:{false,true}){
            calls=0;
            for(ordinal=0;ordinal<=94;++ordinal){per_pass.clear();auto before=calls;runner.record(q,ordinal,fuse);if(before==calls)throw std::runtime_error("No walker for ordinal "+std::to_string(ordinal));std::cout<<"PASS_LAUNCH "<<ordinal<<" "<<int(fuse)<<" "<<calls-before<<" ";bool sep=false;for(auto& [kernel,n]:per_pass){if(sep)std::cout<<',';std::cout<<kernel<<'='<<n;sep=true;}std::cout<<'\n';}
            std::cout<<"PLAN tensor=93/93 endpoints=2/2 fused="<<fuse<<" native_launches="<<calls<<"\n";
        }
        for(auto& [name,dims]:workgroups)std::cout<<"WORKGROUP "<<name<<' '<<dims[0]<<' '<<dims[1]<<' '<<dims[2]<<'\n';
        for(auto& [name,args]:abi)std::cout<<"ABI "<<name<<args<<"\n";
        return 0;
    }
    if(argc!=9||std::string(argv[1])!="gpu")throw std::runtime_error("Expected cpu or gpu FIRST LAST FUSED BATCH ITERS INPUTS GOLD");
    const int first=std::stoi(argv[2]),last=std::stoi(argv[3]),fused=std::stoi(argv[4]),batch=std::stoi(argv[5]),n=std::stoi(argv[6]);
    if(first<0||last>94||last<first||(batch!=1&&batch!=64)||n<1||n>10000||(fused!=0&&fused!=1))throw std::runtime_error("Invalid run configuration");
    const auto option=[](const char* key,int base){
        const char* v=std::getenv(key);
        if(!v || std::string(v)==std::to_string(base)) return base;

        throw std::runtime_error(std::string("Invalid tile option ")+key);
    };
    const int dense_rows=option("NR_STAGE2_DENSE_ROWS",32);
    const int attention_rows=option("NR_STAGE2_ATTN_ROWS",16);
    std::cout<<"VIT_TILES dense_rows="<<dense_rows<<" attention_rows="<<attention_rows<<"\n";
    std::cout<<"VIT_DENSE_TILE m="<<dense_rows<<" n="<<16<<"\n";
    NativeList gpu;
    fs::path img=dir/"native/ptl.zebin";
    if(!fs::is_regular_file(img)) img=dir/"native/.spv";
    if(!fs::is_regular_file(img)) img=dir/"native/bmg.zebin";
    gpu.open(read_exact<uint8_t>(img,fs::file_size(img)));
    current_list=&gpu;
    const char* stripe_env=std::getenv("NR_STAGE2_C32_STRIPES");
    std::string stripe_option="0";
    if(stripe_env) stripe_option=stripe_env;
    else {
        std::ifstream selected(dir/"stripe-default.txt");
        if(selected && !(selected>>stripe_option)) throw std::runtime_error("Missing selected stripe default");
    }
    DeviceOrCpu dev{&gpu};
    Runner runner(g,dev,first==0||last==94,first,last,stripe_option);
    std::cout<<"C32_STRIPES encoder="<<runner.stripe_count(1)<<" decoder="<<runner.stripe_count(92)
             <<" l3_bytes="<<runner.l3_bytes<<"\n";
    if(first==0||last==94)runner.endpoints.upload(dev,fs::u8path(argv[7]).parent_path()/"image.tsv",g.passes[94],g);StageQueue q([&](const KernelLaunch& k){gpu.launch(k);});
    for(auto& b:runner.frames){b.dense_rows=dense_rows; b.attention_rows=attention_rows;}
    const auto inputs=snapshots(argv[7]),gold=snapshots(argv[8]);
    // Preserve live-ins across repeated frames: a pooled allocation can be
    // reassigned after its last read during an earlier frame.
    std::map<int,half*> saved;
    for(const auto& t:inputs){check_scope(g,t);if(saved.count(t.rid))throw std::runtime_error("Duplicate input");
        auto value=snapshot_words(g,t);
        saved[t.rid]=dev.reserve(g.resources[t.rid].bytes);gpu.copy(saved[t.rid],value.data(),t.bytes);
    }
    // Give interval inputs dedicated storage for the replay. Rebind ALL
    // descriptors of those resource IDs, retaining downstream writes to that ID.
    for(int i=first;i<=last;++i){
        auto& b=runner.frames[i];for(auto [slot,desc]:g.passes[i].desc){
            if(saved.count(desc.resource))b.slot[slot]=saved.at(desc.resource)+desc.offset/2;
        }
        if(deep_ordinal(i))deep_bind(b,i);
    }
    bool ok=true;size_t checked=0;
    const auto verify=[&](bool striping,bool intermediates_only) {
        for(unsigned i=first;i<=unsigned(last);++i){
            i=runner.record_step(q,i,fused,striping);
            for(const auto& t:gold)if(t.ordinal==int(i)){
                const bool intermediate=runner.stripe_intermediate(i);
                if(intermediate!=intermediates_only) continue;
                check_scope(g,t);auto expected=snapshot_words(g,t);Words actual(expected.size());
                auto* ptr=saved.count(t.rid)?saved.at(t.rid):runner.mem.at(t.rid);
                gpu.copy(actual.data(),ptr,t.bytes);Compare diff;
                for(size_t j=0;j<actual.size();++j)diff.word(actual[j],expected[j]);
                std::cout<<"ULP ord="<<i<<" resource="<<g.resources[t.rid].name<<" words="<<actual.size()<<" max="<<diff.worst<<" over_1="<<diff.over<<" bit_diff="<<diff.diff<<"\n";
                ok&=diff.diff==0 && diff.worst==0;++checked;
            }
        }
        gpu.execute();
    };
    const bool intermediate_fallback=std::any_of(gold.begin(),gold.end(),
        [&](const auto& t){return runner.stripe_intermediate(t.ordinal);});
    std::cout<<"C32_UNSTRIPED_CHECK "<<intermediate_fallback<<"\n";
    if(intermediate_fallback) verify(false,true);
    verify(true,false);
    if(last==94){
        size_t n=size_t(runner.endpoints.width)*runner.endpoints.height*4;auto ref=read_exact<float>(runner.endpoints.gold,n);std::vector<float> actual(n);
        runner.endpoints.read_rgba(gpu,actual);
        Compare cmp;double max_abs=0;size_t raw_diff=0;
        for(size_t j=0;j<n;++j){
            raw_diff+=memcmp(&actual[j],&ref[j],sizeof(float))!=0;
            if(std::isfinite(actual[j])&&std::isfinite(ref[j]))max_abs=std::max(max_abs,double(std::abs(actual[j]-ref[j])));
            cmp.word(pixels::half_rne(actual[j]),pixels::half_rne(ref[j]));
        }
        std::cout<<"PIXELS rgba32 words="<<n<<" float_bit_diff="<<raw_diff<<" max_abs="<<max_abs<<" max_half_ulp="<<cmp.worst<<" over_1="<<cmp.over<<"\n";ok&=raw_diff==0 && cmp.worst==0;
    }
    if(!ok||checked!=gold.size())return 1;
    auto* stamps=gpu.alloc<uint64_t>(2*batch,true);
    auto frame=[&](uint64_t* t){if(t)gpu.timestamp(t);gpu.barrier();for(unsigned i=first;i<=unsigned(last);++i)i=runner.record_step(q,i,fused,true);if(t)gpu.timestamp(t+1);};
    for(int i=0;i<24;++i){frame(nullptr); if((i+1)%batch==0||i==23)gpu.execute();}
    std::vector<double> device,host;
    for(int i=0;i<n;i+=batch){auto start=std::chrono::steady_clock::now();int count=std::min(batch,n-i);
        for(int j=0;j<count;++j)frame(stamps+2*j);gpu.execute();
        if(batch==1)host.push_back(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count());
        for(int j=0;j<count;++j)device.push_back(gpu.microseconds(stamps[2*j],stamps[2*j+1]));
    }
    statistics("DEVICE",device);if(batch==1)statistics("HOST_FRAME",host);
    return 0;
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 2;}
