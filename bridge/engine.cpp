#include "engine_api.hpp"
#include "frozen_runner.inc"
#include "port_network_bridge_backend_model_identity.inc"
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "port_network_bridge_backend_plan.inc"
#include "nr_geometry.h"
#include "nr_network_shape.inc"
#include "port_network_bridge_backend_frozen.inc"

struct NRVK_Backend {
    NRGeometry geometry;
    Plan plan;
    std::string manifest_dir,image_tail16_spv;
    bool direct_images=false;
};
#include "route_transforms.inc"

namespace {
#if defined(NR_SMALL)
constexpr unsigned last_ordinal=94, expected_launches=107, split_ordinal=45;
constexpr unsigned vit_start_ordinal=25, vit_end_ordinal=65, vit_blend_ordinal=66;
constexpr unsigned deep_start_ordinal=17, deep_end_ordinal=74, deep_blend_ordinal=75;
#else
constexpr unsigned last_ordinal=192, expected_launches=217, split_ordinal=98;
constexpr unsigned vit_start_ordinal=73, vit_end_ordinal=113, vit_blend_ordinal=114;
constexpr unsigned deep_start_ordinal=41, deep_end_ordinal=146, deep_blend_ordinal=147;
#endif

Graph make_graph(const fs::path& manifest, unsigned width, unsigned height) {
    const NRSize size{width,height};
    NRVK_Backend state{};
    state.geometry=nr_geometry(size,size,size);
    const auto directory=manifest.string();
    route_production_plan(&state,read_plan((manifest/"port_network_runtime.txt").string()),directory.c_str());
    if(!state.direct_images||state.plan.passes.size()!=last_ordinal+1)
        throw std::runtime_error("Unexpected production route");
    Graph g;
    for(const auto& b:state.plan.buffers)
        g.resources.push_back({b.name,b.path,b.bytes,-1});
    for(const auto& p:state.plan.passes) {
        auto& route=g.passes.emplace_back();
        route.name=p.name;
        route.grid={p.gx,p.gy,p.gz};
        if(p.push.size()>route.pc.size())throw std::runtime_error("Oversize push descriptor");
        std::copy(p.push.begin(),p.push.end(),route.pc.begin());
        for(const auto& b:p.bindings){
            const auto& resource=g.resources.at(b.resource);
            if(b.offset+b.bytes>resource.bytes || !route.desc.emplace(b.binding,Descriptor{b.resource,b.offset,b.bytes}).second)
                throw std::runtime_error("Invalid production binding");
        }
    }
    std::ifstream slots(manifest/"engine_pools.tsv");
    unsigned id; int pool; size_t reference_bytes;
    while(slots>>id>>pool>>reference_bytes){
        auto& resource=g.resources.at(id);
        resource.pool=pool;
        g.pools[pool]=std::max(g.pools[pool],resource.bytes);
    }
    if(!slots.eof()||g.pools.empty())throw std::runtime_error("Missing resource pools");
    std::ifstream weights(manifest/"engine_matrices.tsv");
    unsigned ordinal; MatrixView view;
    while(weights>>ordinal>>view.dest>>view.slot>>view.offset>>view.k>>view.n>>view.layout)
        g.passes.at(ordinal).matrices.push_back(view);
    if(!weights.eof()||g.passes.front().matrices.empty())throw std::runtime_error("Missing frozen matrix map");
    return g;
}

}

class Engine {
    struct Frame {
        ze_command_list_handle_t list=nullptr;
        ze_command_list_handle_t list_p2=nullptr;
        ze_command_list_handle_t list_a=nullptr;
        ze_command_list_handle_t list_b=nullptr;
        ze_command_list_handle_t list_vit_save=nullptr;
        ze_command_list_handle_t list_vit_skip=nullptr;
        ze_command_list_handle_t list_deep_save=nullptr;
        ze_command_list_handle_t list_deep_skip=nullptr;
        ze_command_list_handle_t list_vit_pipe2[2]{};
        ze_command_list_handle_t list_vit_pipe4[4]{};
        ze_command_list_handle_t list_vit_bypass=nullptr;
        ze_command_list_handle_t wait_list=nullptr;
        ze_command_list_handle_t signal_list=nullptr;
        PixelIO* staging=nullptr;
        PixelIO* device_params=nullptr;
        PixelIO* staging_p2=nullptr;
        PixelIO* device_params_p2=nullptr;
        uint64_t* time=nullptr;
        uint64_t* stage_ts=nullptr;
    };
    struct ProfileSpan {
        const char* name;
        unsigned start_ordinal, end_ordinal;
    };
    static constexpr unsigned max_slots=4;
    fs::path manifest;
    Graph graph;
    NativeList gpu;
    std::unique_ptr<Runner> runner;
    std::array<Frame,max_slots> frames{};
    ze_external_semaphore_ext_handle_t sem_prep=nullptr,sem_done=nullptr;
    unsigned w=0,h=0,pw=0,ph=0,recorded_launches=0,history_index=0;
    half* history[2]{};
    half* history_p2[2]{};
    void* pass1_buf=nullptr;
    size_t pass1_bytes=0;
    void* vit_cache=nullptr;
    void* vit_pipe_buf=nullptr;
    void* vit_zero_buf=nullptr;
    void* vit_out_ptr=nullptr;
    size_t vit_cache_bytes=0;
    size_t vit_tensor_bytes=0;
    void* deep_cache=nullptr;
    void* deep_out_ptr=nullptr;
    size_t deep_cache_bytes=0;
    float history_gain=0;
    std::string stripe_option="0";
    std::string profile_name="level-zero-xe";
    std::string build_name="intel-nr-dx12-v0.8.1-xe";
    bool profile_stages=false;
    std::vector<ProfileSpan> spans;

    static bool is_spirv_bytes(const std::vector<uint8_t>& bytes) {
        if(bytes.size()<4)return false;
        uint32_t magic=0;
        std::memcpy(&magic,bytes.data(),4);
        return magic==0x07230203u;
    }

    void load_adaptive_module() {
        const auto root=manifest.parent_path();
        const unsigned family=gpu.device_id()&0xff00u;
        const bool is_ptl=(family==0xb000u);
        const bool is_bmg=(family==0xe200u);
        profile_name=is_ptl ? "level-zero-ptl" : (is_bmg ? "level-zero-bmg" : "level-zero-xe");
        build_name=is_ptl ? "intel-nr-b390-v1.0.1" : (is_bmg ? "intel-nr-bmg-v1.0.1" : "intel-nr-xe-v1.0.1");

        if(const auto* override_path=std::getenv("NR_V08_KERNEL_IMAGE"); override_path && *override_path){
            const fs::path p=fs::u8path(override_path);
            auto bytes=read_exact<uint8_t>(p,fs::file_size(p));
            const auto fmt=is_spirv_bytes(bytes) ? ZE_MODULE_FORMAT_IL_SPIRV : ZE_MODULE_FORMAT_NATIVE;
            gpu.load_module(bytes,fmt);
            std::fprintf(stderr,"[nrvk-l0] module_override path=%s format=%s\n",
                         p.string().c_str(),fmt==ZE_MODULE_FORMAT_IL_SPIRV?"SPIRV":"NATIVE");
            return;
        }

        const bool force_spirv=(std::getenv("NR_V08_FORCE_SPIRV") && std::strcmp(std::getenv("NR_V08_FORCE_SPIRV"),"1")==0);
        struct Candidate { fs::path path; ze_module_format_t format; };
        std::vector<Candidate> candidates;
        if(!force_spirv){
            if(is_ptl) candidates.push_back({root/"ptl.zebin",ZE_MODULE_FORMAT_NATIVE});
            if(is_bmg) candidates.push_back({root/"bmg.zebin",ZE_MODULE_FORMAT_NATIVE});
        }
        candidates.push_back({root/"kernels.spv",ZE_MODULE_FORMAT_IL_SPIRV});
        candidates.push_back({root/".spv",ZE_MODULE_FORMAT_IL_SPIRV});
        if(force_spirv){
            if(is_ptl) candidates.push_back({root/"ptl.zebin",ZE_MODULE_FORMAT_NATIVE});
            if(is_bmg) candidates.push_back({root/"bmg.zebin",ZE_MODULE_FORMAT_NATIVE});
        }

        std::string last_error="No compatible kernel image (ptl.zebin / bmg.zebin / kernels.spv) found";
        for(const auto& c:candidates){
            if(!fs::is_regular_file(c.path)||!fs::file_size(c.path)) continue;
            try {
                auto bytes=read_exact<uint8_t>(c.path,fs::file_size(c.path));
                const auto fmt=is_spirv_bytes(bytes) ? ZE_MODULE_FORMAT_IL_SPIRV : c.format;
                gpu.load_module(bytes,fmt);
                std::fprintf(stderr,"[nrvk-l0] module_loaded path=%s format=%s device_id=0x%04x profile=%s\n",
                             c.path.filename().string().c_str(),
                             fmt==ZE_MODULE_FORMAT_IL_SPIRV?"SPIRV":"NATIVE",
                             gpu.device_id(),profile_name.c_str());
                return;
            } catch(const std::exception& e){
                last_error=std::string(c.path.filename().string())+": "+e.what();
                std::fprintf(stderr,"[nrvk-l0] module_fallback candidate=%s error=%s\n",
                             c.path.filename().string().c_str(),e.what());
            }
        }
        throw std::runtime_error(last_error);
    }

    void record(Frame& f) {
        const char* io_env=std::getenv("NR_V08_IN_ORDER");
        const bool is_ptl=((gpu.device_id()&0xff00u)==0xb000u);
        const bool in_order=(io_env && *io_env) ? (std::strcmp(io_env,"1")==0)
                                                 : is_ptl;
        const ze_command_list_flags_t cl_flags=in_order
            ? (ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY | ZE_COMMAND_LIST_FLAG_IN_ORDER)
            : ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY;
        const ze_command_list_desc_t desc{ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC,nullptr,gpu.engine_ordinal,cl_flags};
        gpu.check(gpu.zeCommandListCreate(gpu.context,gpu.device,&desc,&f.list),"Create replay list");
        f.staging=gpu.alloc<PixelIO>(1,true);
        f.device_params=gpu.alloc<PixelIO>(1);
        f.time=gpu.alloc<uint64_t>(4,true);
        if(profile_stages && !spans.empty())
            f.stage_ts=gpu.alloc<uint64_t>(spans.size()*2,true);
        struct Restore {
            NativeList& gpu;
            ze_command_list_handle_t list;
            bool skip_barriers;
            ~Restore(){gpu.list=list;gpu.skip_barriers=skip_barriers;current_list=nullptr;}
        } restore{gpu,gpu.list,gpu.skip_barriers};
        gpu.list=f.list;
        gpu.skip_barriers=in_order;
        current_list=&gpu;
        runner->endpoints.parameters=f.device_params;
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list,f.device_params,f.staging,sizeof(PixelIO),nullptr,0,nullptr),
                  "Append PixelIO update");
        gpu.barrier();
        gpu.timestamp(f.time);
        unsigned launches=0;
        const bool striping=(stripe_option!="0");
        StageQueue q([&](const KernelLaunch& k){gpu.launch(k);++launches;});
        if(profile_stages && !spans.empty()){
            size_t span_idx=0;
            for(unsigned i=0;i<=last_ordinal;++i){
                while(span_idx<spans.size() && i>spans[span_idx].end_ordinal) ++span_idx;
                if(span_idx<spans.size() && i==spans[span_idx].start_ordinal)
                    gpu.timestamp(f.stage_ts+2*span_idx);
                const unsigned next_i=runner->record_step(q,i,true,striping);
                if(span_idx<spans.size() && next_i>=spans[span_idx].end_ordinal){
                    gpu.timestamp(f.stage_ts+2*span_idx+1);
                    ++span_idx;
                }
                i=next_i;
            }
        }else{
            for(unsigned i=0;i<=last_ordinal;++i) i=runner->record_step(q,i,true,striping);
        }
        if(!striping && launches!=expected_launches+runner->s4_extra_launches)throw std::runtime_error("Frozen launch count differs");
        recorded_launches=launches;
        gpu.timestamp(f.time+1);
        gpu.check(gpu.zeCommandListClose(f.list),"Close replay list");
        if(gpu.supports_external_semaphores()){
            const ze_command_list_desc_t sd{ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC,nullptr,gpu.engine_ordinal,ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY};
            gpu.check(gpu.zeCommandListCreate(gpu.context,gpu.device,&sd,&f.wait_list),"Create sem wait list");
            gpu.check(gpu.zeCommandListClose(f.wait_list),"Close initial wait list");
            gpu.check(gpu.zeCommandListCreate(gpu.context,gpu.device,&sd,&f.signal_list),"Create sem sig list");
            gpu.check(gpu.zeCommandListClose(f.signal_list),"Close initial sig list");
        }
    }

    void record_p2(Frame& f) {
        if(f.list_p2) return;
        if(!history_p2[0]){
            const size_t history_elems=size_t(pw)*ph*4;
            history_p2[0]=gpu.alloc<half>(history_elems);
            history_p2[1]=gpu.alloc<half>(history_elems);
        }
        const size_t need_p1=size_t((std::max)(pw,(w+3u)&~3u))*size_t((std::max)(ph,(h+3u)&~3u))*4u*sizeof(float);
        if(!pass1_buf || pass1_bytes<need_p1){
            pass1_buf=gpu.alloc<float>(need_p1/sizeof(float));
            pass1_bytes=need_p1;
        }
        const char* io_env=std::getenv("NR_V08_IN_ORDER");
        const bool is_ptl=((gpu.device_id()&0xff00u)==0xb000u);
        const bool in_order=(io_env && *io_env) ? (std::strcmp(io_env,"1")==0) : is_ptl;
        const ze_command_list_flags_t cl_flags=in_order
            ? (ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY | ZE_COMMAND_LIST_FLAG_IN_ORDER)
            : ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY;
        const ze_command_list_desc_t desc{ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC,nullptr,gpu.engine_ordinal,cl_flags};
        gpu.check(gpu.zeCommandListCreate(gpu.context,gpu.device,&desc,&f.list_p2),"Create 2-pass list");
        f.staging_p2=gpu.alloc<PixelIO>(1,true);
        f.device_params_p2=gpu.alloc<PixelIO>(1);
        struct Restore {
            NativeList& gpu;
            ze_command_list_handle_t list;
            bool skip_barriers;
            ~Restore(){gpu.list=list;gpu.skip_barriers=skip_barriers;current_list=nullptr;}
        } restore{gpu,gpu.list,gpu.skip_barriers};
        gpu.list=f.list_p2;
        gpu.skip_barriers=in_order;
        current_list=&gpu;
        runner->endpoints.parameters=f.device_params_p2;
        gpu.check(gpu.zeCommandListAppendBarrier(f.list_p2,nullptr,0,nullptr),"Pass2 entry barrier");
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list_p2,f.device_params_p2,f.staging_p2,sizeof(PixelIO),nullptr,0,nullptr),
                  "Append PixelIO update (pass2)");
        gpu.barrier();
        gpu.timestamp(f.time+2);
        const bool striping=(stripe_option!="0");
        StageQueue q([&](const KernelLaunch& k){gpu.launch(k);});
        for(unsigned i=0;i<=last_ordinal;++i) i=runner->record_step(q,i,true,striping);
        gpu.timestamp(f.time+3);
        gpu.check(gpu.zeCommandListClose(f.list_p2),"Close 2-pass list");
    }

    void record_split(Frame& f) {
        if(f.list_a && f.list_b) return;
        const char* io_env=std::getenv("NR_V08_IN_ORDER");
        const bool is_ptl=((gpu.device_id()&0xff00u)==0xb000u);
        const bool in_order=(io_env && *io_env) ? (std::strcmp(io_env,"1")==0) : is_ptl;
        const ze_command_list_flags_t cl_flags=in_order
            ? (ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY | ZE_COMMAND_LIST_FLAG_IN_ORDER)
            : ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY;
        const ze_command_list_desc_t desc{ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC,nullptr,gpu.engine_ordinal,cl_flags};
        const bool striping=(stripe_option!="0");
        struct Restore {
            NativeList& gpu;
            ze_command_list_handle_t list;
            bool skip_barriers;
            ~Restore(){gpu.list=list;gpu.skip_barriers=skip_barriers;current_list=nullptr;}
        } restore{gpu,gpu.list,gpu.skip_barriers};
        gpu.skip_barriers=in_order;
        current_list=&gpu;
        runner->endpoints.parameters=f.device_params;

        // Part A: ordinals [0 .. split_ordinal]
        gpu.check(gpu.zeCommandListCreate(gpu.context,gpu.device,&desc,&f.list_a),"Create split A list");
        gpu.list=f.list_a;
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list_a,f.device_params,f.staging,sizeof(PixelIO),nullptr,0,nullptr),
                  "Append PixelIO update (split A)");
        gpu.barrier();
        gpu.timestamp(f.time);
        StageQueue qa([&](const KernelLaunch& k){gpu.launch(k);});
        for(unsigned i=0;i<=split_ordinal;++i) i=runner->record_step(qa,i,true,striping);
        gpu.timestamp(f.time+1);
        gpu.check(gpu.zeCommandListClose(f.list_a),"Close split A list");

        // Part B: ordinals [split_ordinal+1 .. last_ordinal]
        gpu.check(gpu.zeCommandListCreate(gpu.context,gpu.device,&desc,&f.list_b),"Create split B list");
        gpu.list=f.list_b;
        gpu.timestamp(f.time+2);
        StageQueue qb([&](const KernelLaunch& k){gpu.launch(k);});
        for(unsigned i=split_ordinal+1;i<=last_ordinal;++i) i=runner->record_step(qb,i,true,striping);
        gpu.timestamp(f.time+3);
        gpu.check(gpu.zeCommandListClose(f.list_b),"Close split B list");
    }

    void ensure_vit_cache() {
        if(vit_cache && vit_out_ptr && vit_cache_bytes && vit_tensor_bytes) return;
        const auto& blend_b=runner->frames.at(vit_blend_ordinal);
        const auto& blend_p=graph.passes.at(vit_blend_ordinal);
        vit_out_ptr=const_cast<half*>(blend_b.x);
        vit_tensor_bytes=size_t(runner->frames.at(vit_end_ordinal).pc[0])*1024u*sizeof(half);
        size_t bytes=vit_tensor_bytes;
        if(!bytes){
            for(const auto& [slot,desc]:blend_p.desc){
                if(blend_b.slot.at(slot)==blend_b.x){ bytes=desc.bytes; break; }
            }
        }
        vit_cache_bytes=bytes;
        vit_cache=gpu.alloc<unsigned char>(vit_cache_bytes,false,true);
        vit_pipe_buf=gpu.alloc<unsigned char>(vit_cache_bytes,false,true);
        vit_zero_buf=gpu.alloc<unsigned char>(vit_cache_bytes,false,true);
        { std::vector<unsigned char> zeros(vit_cache_bytes,0); gpu.copy(vit_zero_buf,zeros.data(),vit_cache_bytes); }
        std::fprintf(stderr,"[nrvk-l0] vit_reuse cache allocated bytes=%zu range=[%u..%u] blend=%u\n",
                     vit_cache_bytes,vit_start_ordinal,vit_end_ordinal,vit_blend_ordinal);
    }

    void record_vit_reuse(Frame& f) {
        if(f.list_vit_save && f.list_vit_skip) return;
        ensure_vit_cache();
        const char* io_env=std::getenv("NR_V08_IN_ORDER");
        const bool is_ptl=((gpu.device_id()&0xff00u)==0xb000u);
        const bool in_order=(io_env && *io_env) ? (std::strcmp(io_env,"1")==0) : is_ptl;
        const ze_command_list_flags_t cl_flags=in_order
            ? (ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY | ZE_COMMAND_LIST_FLAG_IN_ORDER)
            : ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY;
        const ze_command_list_desc_t desc{ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC,nullptr,gpu.engine_ordinal,cl_flags};
        const bool striping=(stripe_option!="0");
        struct Restore {
            NativeList& gpu;
            ze_command_list_handle_t list;
            bool skip_barriers;
            ~Restore(){gpu.list=list;gpu.skip_barriers=skip_barriers;current_list=nullptr;}
        } restore{gpu,gpu.list,gpu.skip_barriers};
        gpu.skip_barriers=in_order;
        current_list=&gpu;
        runner->endpoints.parameters=f.device_params;

        // Part 3: Full run + copy ViT output -> persistent vit_cache right before vit_blend
        gpu.check(gpu.zeCommandListCreate(gpu.context,gpu.device,&desc,&f.list_vit_save),"Create vit-save list");
        gpu.list=f.list_vit_save;
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list_vit_save,f.device_params,f.staging,sizeof(PixelIO),nullptr,0,nullptr),
                  "Append PixelIO update (vit-save)");
        gpu.barrier();
        gpu.timestamp(f.time);
        StageQueue qs([&](const KernelLaunch& k){gpu.launch(k);});
        for(unsigned i=0;i<=vit_end_ordinal;++i) i=runner->record_step(qs,i,true,striping);
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list_vit_save,vit_cache,vit_out_ptr,vit_cache_bytes,nullptr,0,nullptr),
                  "Append ViT cache save");
        gpu.barrier();
        for(unsigned i=vit_blend_ordinal;i<=last_ordinal;++i) i=runner->record_step(qs,i,true,striping);
        gpu.timestamp(f.time+1);
        gpu.check(gpu.zeCommandListClose(f.list_vit_save),"Close vit-save list");

        // Part 4: Skip ViT [vit_start..vit_end], copy vit_cache -> vit_out_ptr, then run vit_blend..last_ordinal
        gpu.check(gpu.zeCommandListCreate(gpu.context,gpu.device,&desc,&f.list_vit_skip),"Create vit-skip list");
        gpu.list=f.list_vit_skip;
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list_vit_skip,f.device_params,f.staging,sizeof(PixelIO),nullptr,0,nullptr),
                  "Append PixelIO update (vit-skip)");
        gpu.barrier();
        gpu.timestamp(f.time);
        StageQueue qk([&](const KernelLaunch& k){gpu.launch(k);});
        for(unsigned i=0;i<vit_start_ordinal;++i) i=runner->record_step(qk,i,true,striping);
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list_vit_skip,vit_out_ptr,vit_cache,vit_cache_bytes,nullptr,0,nullptr),
                  "Append ViT cache restore");
        gpu.barrier();
        for(unsigned i=vit_blend_ordinal;i<=last_ordinal;++i) i=runner->record_step(qk,i,true,striping);
        gpu.timestamp(f.time+1);
        gpu.check(gpu.zeCommandListClose(f.list_vit_skip),"Close vit-skip list");
    }

    void ensure_deep_cache() {
        if(deep_cache && deep_out_ptr && deep_cache_bytes) return;
        const auto& blend_b=runner->frames.at(deep_blend_ordinal);
        const auto& blend_p=graph.passes.at(deep_blend_ordinal);
        deep_out_ptr=blend_b.slot.at(11);
        deep_cache_bytes=blend_p.desc.at(11).bytes;
        deep_cache=gpu.alloc<unsigned char>(deep_cache_bytes,false,true);
        std::fprintf(stderr,"[nrvk-l0] deep_reuse cache allocated bytes=%zu range=[%u..%u] blend=%u\n",
                     deep_cache_bytes,deep_start_ordinal,deep_end_ordinal,deep_blend_ordinal);
    }

    void record_deep_reuse(Frame& f) {
        if(f.list_deep_save && f.list_deep_skip) return;
        ensure_deep_cache();
        const char* io_env=std::getenv("NR_V08_IN_ORDER");
        const bool is_ptl=((gpu.device_id()&0xff00u)==0xb000u);
        const bool in_order=(io_env && *io_env) ? (std::strcmp(io_env,"1")==0) : is_ptl;
        const ze_command_list_flags_t cl_flags=in_order
            ? (ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY | ZE_COMMAND_LIST_FLAG_IN_ORDER)
            : ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY;
        const ze_command_list_desc_t desc{ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC,nullptr,gpu.engine_ordinal,cl_flags};
        const bool striping=(stripe_option!="0");
        struct Restore {
            NativeList& gpu;
            ze_command_list_handle_t list;
            bool skip_barriers;
            ~Restore(){gpu.list=list;gpu.skip_barriers=skip_barriers;current_list=nullptr;}
        } restore{gpu,gpu.list,gpu.skip_barriers};
        gpu.skip_barriers=in_order;
        current_list=&gpu;
        runner->endpoints.parameters=f.device_params;

        // Part 5: Full run + copy DeepSplit+ViT output -> persistent deep_cache right before up_blend<256>
        gpu.check(gpu.zeCommandListCreate(gpu.context,gpu.device,&desc,&f.list_deep_save),"Create deep-save list");
        gpu.list=f.list_deep_save;
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list_deep_save,f.device_params,f.staging,sizeof(PixelIO),nullptr,0,nullptr),
                  "Append PixelIO update (deep-save)");
        gpu.barrier();
        gpu.timestamp(f.time);
        StageQueue qs([&](const KernelLaunch& k){gpu.launch(k);});
        for(unsigned i=0;i<=deep_end_ordinal;++i) i=runner->record_step(qs,i,true,striping);
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list_deep_save,deep_cache,deep_out_ptr,deep_cache_bytes,nullptr,0,nullptr),
                  "Append DeepSplit cache save");
        gpu.barrier();
        for(unsigned i=deep_blend_ordinal;i<=last_ordinal;++i) i=runner->record_step(qs,i,true,striping);
        gpu.timestamp(f.time+1);
        gpu.check(gpu.zeCommandListClose(f.list_deep_save),"Close deep-save list");

        // Part 6: Skip DeepSplit+ViT [deep_start..deep_end], restore deep_cache -> deep_out_ptr, then run up_blend<256>..last_ordinal
        gpu.check(gpu.zeCommandListCreate(gpu.context,gpu.device,&desc,&f.list_deep_skip),"Create deep-skip list");
        gpu.list=f.list_deep_skip;
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list_deep_skip,f.device_params,f.staging,sizeof(PixelIO),nullptr,0,nullptr),
                  "Append PixelIO update (deep-skip)");
        gpu.barrier();
        gpu.timestamp(f.time);
        StageQueue qk([&](const KernelLaunch& k){gpu.launch(k);});
        for(unsigned i=0;i<deep_start_ordinal;++i) i=runner->record_step(qk,i,true,striping);
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list_deep_skip,deep_out_ptr,deep_cache,deep_cache_bytes,nullptr,0,nullptr),
                  "Append DeepSplit cache restore");
        gpu.barrier();
        for(unsigned i=deep_blend_ordinal;i<=last_ordinal;++i) i=runner->record_step(qk,i,true,striping);
        gpu.timestamp(f.time+1);
        gpu.check(gpu.zeCommandListClose(f.list_deep_skip),"Close deep-skip list");
    }

    // v5.0 DLSS5-Lite: Staggered Pipelined ViT (2-stage: 4+4 layers, 4-stage: 2+2+2+2 layers)
    // Flat frame pacing + 50%~87.5% ViT memory bandwidth reduction with 100% intact 8-layer ViT semantics!
    void record_vit_pipe(Frame& f, int stages) {
        if(stages!=2 && stages!=4) return;
        ze_command_list_handle_t* lists=(stages==2)?f.list_vit_pipe2:f.list_vit_pipe4;
        if(lists[0]) return;
        ensure_vit_cache();
        if(!f.list_vit_save) record_vit_reuse(f);
        const char* io_env=std::getenv("NR_V08_IN_ORDER");
        const bool is_ptl=((gpu.device_id()&0xff00u)==0xb000u);
        const bool in_order=(io_env && *io_env) ? (std::strcmp(io_env,"1")==0) : is_ptl;
        const ze_command_list_flags_t cl_flags=in_order
            ? (ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY | ZE_COMMAND_LIST_FLAG_IN_ORDER)
            : ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY;
        const ze_command_list_desc_t desc{ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC,nullptr,gpu.engine_ordinal,cl_flags};
        const bool striping=(stripe_option!="0");
        struct Restore {
            NativeList& gpu;
            ze_command_list_handle_t list;
            bool skip_barriers;
            ~Restore(){gpu.list=list;gpu.skip_barriers=skip_barriers;current_list=nullptr;}
        } restore{gpu,gpu.list,gpu.skip_barriers};
        gpu.skip_barriers=in_order;
        current_list=&gpu;
        runner->endpoints.parameters=f.device_params;

        const unsigned vit_l0=vit_start_ordinal+1u;
        const unsigned layers_per_stage=8u/unsigned(stages);
        for(int s=0;s<stages;++s){
            const unsigned ord_begin=(s==0) ? vit_start_ordinal : (vit_l0+unsigned(s)*layers_per_stage*5u);
            const unsigned ord_end=vit_l0+unsigned(s+1)*layers_per_stage*5u-1u;
            gpu.check(gpu.zeCommandListCreate(gpu.context,gpu.device,&desc,&lists[s]),"Create vit-pipe list");
            gpu.list=lists[s];
            gpu.check(gpu.zeCommandListAppendMemoryCopy(lists[s],f.device_params,f.staging,sizeof(PixelIO),nullptr,0,nullptr),
                      "Append PixelIO update (vit-pipe)");
            gpu.barrier();
            gpu.timestamp(f.time);
            StageQueue qp([&](const KernelLaunch& k){gpu.launch(k);});
            // 1. Run Encoder up to deep_split_down (current frame skip features!)
            for(unsigned i=0;i<vit_start_ordinal;++i) i=runner->record_step(qp,i,true,striping);
            // 2. Restore intermediate FP16 ViT token tensor for s>0 (q_buf/q_scale stay intact in private device buffer!)
            if(s>0){
                void* stage_in=const_cast<half*>(runner->frames.at(ord_begin).x);
                gpu.check(gpu.zeCommandListAppendMemoryCopy(lists[s],stage_in,vit_pipe_buf,vit_cache_bytes,nullptr,0,nullptr),
                          "Append ViT pipe restore");
                gpu.barrier();
            }
            // 3. Execute ONLY this stage's ViT slice (2 or 4 layers)
            for(unsigned i=ord_begin;i<=ord_end;++i) i=runner->record_step(qp,i,true,striping);
            // 4. Save stage output: intermediate -> vit_pipe_buf (and restore completed vit_cache), OR final -> vit_cache!
            if(s<stages-1){
                const void* stage_out=runner->frames.at(ord_end).out;
                gpu.check(gpu.zeCommandListAppendMemoryCopy(lists[s],vit_pipe_buf,stage_out,vit_cache_bytes,nullptr,0,nullptr),
                          "Append ViT pipe save");
                gpu.barrier();
                gpu.check(gpu.zeCommandListAppendMemoryCopy(lists[s],vit_out_ptr,vit_cache,vit_cache_bytes,nullptr,0,nullptr),
                          "Append ViT cache restore for blend");
                gpu.barrier();
            }else{
                gpu.check(gpu.zeCommandListAppendMemoryCopy(lists[s],vit_cache,vit_out_ptr,vit_cache_bytes,nullptr,0,nullptr),
                          "Append ViT final cache save");
                gpu.barrier();
            }
            // 5. Run Decoder from deep_vit_blend..Tail
            for(unsigned i=vit_blend_ordinal;i<=last_ordinal;++i) i=runner->record_step(qp,i,true,striping);
            gpu.timestamp(f.time+1);
            gpu.check(gpu.zeCommandListClose(lists[s]),"Close vit-pipe list");
        }
    }

    // v5.0 Phase 1 Ablation: Zero-ViT bypass (sets vit_out_ptr = 0, skips all 8 ViT layers)
    void record_vit_bypass(Frame& f) {
        if(f.list_vit_bypass) return;
        ensure_vit_cache();
        const char* io_env=std::getenv("NR_V08_IN_ORDER");
        const bool is_ptl=((gpu.device_id()&0xff00u)==0xb000u);
        const bool in_order=(io_env && *io_env) ? (std::strcmp(io_env,"1")==0) : is_ptl;
        const ze_command_list_flags_t cl_flags=in_order
            ? (ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY | ZE_COMMAND_LIST_FLAG_IN_ORDER)
            : ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY;
        const ze_command_list_desc_t desc{ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC,nullptr,gpu.engine_ordinal,cl_flags};
        const bool striping=(stripe_option!="0");
        struct Restore {
            NativeList& gpu;
            ze_command_list_handle_t list;
            bool skip_barriers;
            ~Restore(){gpu.list=list;gpu.skip_barriers=skip_barriers;current_list=nullptr;}
        } restore{gpu,gpu.list,gpu.skip_barriers};
        gpu.skip_barriers=in_order;
        current_list=&gpu;
        runner->endpoints.parameters=f.device_params;

        gpu.check(gpu.zeCommandListCreate(gpu.context,gpu.device,&desc,&f.list_vit_bypass),"Create vit-bypass list");
        gpu.list=f.list_vit_bypass;
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list_vit_bypass,f.device_params,f.staging,sizeof(PixelIO),nullptr,0,nullptr),
                  "Append PixelIO update (vit-bypass)");
        gpu.barrier();
        gpu.timestamp(f.time);
        StageQueue qb([&](const KernelLaunch& k){gpu.launch(k);});
        for(unsigned i=0;i<vit_start_ordinal;++i) i=runner->record_step(qb,i,true,striping);
        gpu.check(gpu.zeCommandListAppendMemoryCopy(f.list_vit_bypass,vit_out_ptr,vit_zero_buf,vit_cache_bytes,nullptr,0,nullptr),
                  "Zero vit_out_ptr (vit-bypass)");
        gpu.barrier();
        for(unsigned i=vit_blend_ordinal;i<=last_ordinal;++i) i=runner->record_step(qb,i,true,striping);
        gpu.timestamp(f.time+1);
        gpu.check(gpu.zeCommandListClose(f.list_vit_bypass),"Close vit-bypass list");
    }

public:
    Engine(LUID luid,const char* path,int ordinal):manifest(fs::u8path(path)) {
        const char* prof=std::getenv("NR_V08_PROFILE");
        profile_stages=(prof && std::strcmp(prof,"1")==0);
        if(profile_stages){
#if defined(NR_SMALL)
            spans={
                {"Front",0,0}, {"C32_Enc",1,2}, {"C64_Enc",3,6}, {"C128_Enc",7,10},
                {"C256_Enc",11,16}, {"DeepSplit_Enc",17,24}, {"ViT",25,66},
                {"DeepSplit_Dec",67,74}, {"C256_Dec",75,82}, {"C128_Dec",83,88},
                {"C64_Dec",89,91}, {"C32_Dec",92,93}, {"Tail",94,94}
            };
#else
            spans={
                {"Front",0,0}, {"C32_Enc",1,4}, {"C64_Enc",5,8}, {"C128_Enc",9,16},
                {"C256_Enc",17,40}, {"DeepSplit_Enc",41,72}, {"ViT",73,114},
                {"DeepSplit_Dec",115,146}, {"C256_Dec",147,172}, {"C128_Dec",173,182},
                {"C64_Dec",183,187}, {"C32_Dec",188,191}, {"Tail",192,192}
            };
#endif
        }
        gpu.open_device(&luid,ordinal);
        load_adaptive_module();
    }

    ~Engine() {
        bool any_list=false;
        for(const auto& f:frames)any_list|=(f.list!=nullptr);
        if(any_list){
            if(gpu.imm_list && gpu.fnCmdListHostSync)
                gpu.fnCmdListHostSync(gpu.imm_list,UINT64_MAX);
            gpu.zeCommandQueueSynchronize(gpu.queue,UINT64_MAX);
        }
        for(auto& f:frames){
            if(f.wait_list)gpu.zeCommandListDestroy(f.wait_list);
            if(f.signal_list)gpu.zeCommandListDestroy(f.signal_list);
            if(f.list_a)gpu.zeCommandListDestroy(f.list_a);
            if(f.list_b)gpu.zeCommandListDestroy(f.list_b);
            if(f.list_vit_save)gpu.zeCommandListDestroy(f.list_vit_save);
            if(f.list_vit_skip)gpu.zeCommandListDestroy(f.list_vit_skip);
            if(f.list_deep_save)gpu.zeCommandListDestroy(f.list_deep_save);
            if(f.list_deep_skip)gpu.zeCommandListDestroy(f.list_deep_skip);
            for(int i=0;i<2;++i) if(f.list_vit_pipe2[i]) gpu.zeCommandListDestroy(f.list_vit_pipe2[i]);
            for(int i=0;i<4;++i) if(f.list_vit_pipe4[i]) gpu.zeCommandListDestroy(f.list_vit_pipe4[i]);
            if(f.list_vit_bypass)gpu.zeCommandListDestroy(f.list_vit_bypass);
            if(f.list_p2)gpu.zeCommandListDestroy(f.list_p2);
            if(f.list)gpu.zeCommandListDestroy(f.list);
        }
    }

    const char* profile() const { return profile_name.c_str(); }
    const char* build_id() const { return build_name.c_str(); }

    static int select_refit_level(const fs::path& manifest_dir) {
        if(const char* env=std::getenv("NR_V08_REFIT"); env && *env)
            return std::clamp(std::atoi(env),0,3);
        try {
            fs::path p=manifest_dir;
            if(!p.has_filename()&&p.has_parent_path())p=p.parent_path();
            for(int i=0;i<3&&p.has_parent_path();++i)p=p.parent_path();
            std::ifstream in(p/"OptiScaler.ini");
            std::string line;
            int fast_refit=-1;
            while(in&&std::getline(in,line)){
                std::string low;low.reserve(line.size());
                for(char ch:line)if(ch!=' '&&ch!='\t'&&ch!='\r')low.push_back((char)std::tolower((unsigned char)ch));
                if(low.rfind("inteloptlevel=",0)==0)
                    return std::clamp(std::atoi(low.c_str()+14),0,3);
                if(low.rfind("intelfastrefit=",0)==0)
                    fast_refit=std::clamp(std::atoi(low.c_str()+15),0,3);
            }
            if(fast_refit>=0)return fast_refit;
        } catch(...) {}
        return 0;
    }

    void configure(unsigned width,unsigned height,unsigned padded_width,unsigned padded_height) {
        w=width;h=height;pw=padded_width;
        graph=make_graph(manifest,w,h);
        const char* stripe_env=std::getenv("NR_V08_C32_STRIPES");
        const bool is_ptl=((gpu.device_id()&0xff00u)==0xb000u);
#if defined(NR_SMALL)
        stripe_option=(stripe_env && *stripe_env) ? std::string(stripe_env)
                                                 : (is_ptl ? std::string("auto") : std::string("0"));
#else
        // v4.1.0: Measured on Arc B390 (LPDDR5X-8533): Full 720p c32_stripes=0 saves -0.50 ms bit-exact!
        stripe_option=(stripe_env && *stripe_env) ? std::string(stripe_env) : std::string("0");
#endif
        const int refit_level=select_refit_level(manifest);
        int sink_mode=0;
#if defined(NR_SMALL)
        {
            const NRGeometry geo=nr_geometry({w,h},{w,h},{w,h});
            const int ih=int((h+31u)/32u), iw=int((w+31u)/32u);
            const int zr=(ih+1)/2, zc=(iw+1)/2;
            const int gr=int((geo.levels[5].h+1u)/2u), gc=int((geo.levels[5].w+1u)/2u);
            const int rh=int(geo.levels[6].h), rw=int(geo.levels[6].w);
            const int edge_rows=(std::max)(0,(std::min)(rh,gr)-zr);
            const int zero_rows=(std::max)(0,rh-(std::max)(zr,gr));
            const int edge_cols=(std::max)(0,(std::min)(rw,gc)-zc);
            const int zero_cols=(std::max)(0,rw-(std::max)(zc,gc));
            const bool vit_sink=(edge_rows>0 || edge_cols>0) && zero_rows==0 && zero_cols==0;
            if(vit_sink) sink_mode=(edge_rows>0) ? 1 : 2;
        }
#endif
        fs::path refit_delta_path;
        // v4.0.1 49dB Alignment: L0=lossless(vit=0), L1=lossless weights+INT8 ViT(49dB vs 5090!), L2=light refit(1), L3=max refit(3)
        if(refit_level>=2){
            if(const char* dp=std::getenv("NR_V08_REFIT_DELTA"); dp && *dp)
                refit_delta_path=fs::u8path(dp);
            else
                refit_delta_path=manifest.parent_path()/"refit.delta";
        }
        DeviceOrCpu dev{&gpu};
        runner=std::make_unique<Runner>(graph,dev,false,0,last_ordinal,stripe_option,refit_delta_path,refit_level,sink_mode);
        int dense_rows=is_ptl ? 16 : 32, attn_rows=is_ptl ? 8 : 16;
        if(const char* e=std::getenv("NR_V08_DENSE_ROWS")){ int v=std::atoi(e); if(v==16||v==32) dense_rows=v; }
        if(const char* e=std::getenv("NR_V08_ATTN_ROWS")){ int v=std::atoi(e); if(v==8||v==16) attn_rows=v; }
        if(dense_rows!=32 || attn_rows!=16){
            for(auto& b:runner->frames){ b.dense_rows=dense_rows; b.attention_rows=attn_rows; }
        }
        const auto& tail=graph.passes.back();
        const auto d=tail.desc.at(6);
        const auto& r=graph.resources.at(d.resource);
        const auto word=read_exact<Word>(r.file,r.bytes/2).at(d.offset/2+tail.pc[31]);
        half gain;
        std::memcpy(&gain,&word,2);
        history_gain=float(gain);
        ph=padded_height;
        const size_t history_elems=size_t(pw)*padded_height*4;
        history_index=0;
        history[0]=gpu.alloc<half>(history_elems);
        history[1]=gpu.alloc<half>(history_elems);
        for(unsigned s=0;s<3;++s)record(frames[s]);
        std::fprintf(stderr,"PACING_ZE_REPLAY lists=3 launches=%u c32_stripes=%s queried_l3=%zu pixel_io_bytes=%zu\n",
                     recorded_launches,stripe_option.c_str(),gpu.l3_cache_bytes(),sizeof(PixelIO));
    }

    void* import(HANDLE handle,std::size_t bytes) {
        ze_external_memory_import_win32_handle_t share{ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMPORT_WIN32,nullptr,
                                                       ZE_EXTERNAL_MEMORY_TYPE_FLAG_D3D12_RESOURCE,handle};
        ze_device_mem_alloc_desc_t d{ZE_STRUCTURE_TYPE_DEVICE_MEM_ALLOC_DESC,&share};
        void* p=nullptr;
        gpu.check(gpu.zeMemAllocDevice(gpu.context,&d,bytes,0,gpu.device,&p),"Import D3D12 resource");
        gpu.allocations.push_back(p);
        return p;
    }

    void fill_pixel_io(const EngineFrame& input,PixelIO& pixels,bool use_p2_history=false) {
        pixels={};
        if(input.io16) {
            pixels.color16=reinterpret_cast<const half*>(input.color);
            pixels.rgba16=reinterpret_cast<half*>(input.output);
        } else {
            pixels.color=input.color;
            pixels.rgba32=input.output;
        }
        pixels.motion=input.motion;pixels.depth=input.depth;
        half* const* hist=use_p2_history ? history_p2 : history;
        pixels.history16=hist[history_index];
        pixels.next16=hist[history_index^1u];
        pixels.color_pitch=pixels.motion_pitch=pixels.depth_pitch=pixels.output_pitch=input.pitch;
        pixels.history_pitch=pw;pixels.w=pixels.hw=int(w);pixels.h=pixels.hh=int(h);
        pixels.seed=input.seed;pixels.keep_alpha=input.keep_alpha;
        std::copy_n(input.controls,20,pixels.ctl);
        pixels.history_gain=history_gain;
    }

    void enable_split() {
        for(unsigned s=0;s<3;++s){
            if(frames[s].list) record_split(frames[s]);
        }
        std::fprintf(stderr,"[nrvk-l0] split_frame_reuse enabled split_ordinal=%u/%u\n",split_ordinal,last_ordinal);
    }

    void enable_vit_reuse() {
        for(unsigned s=0;s<3;++s){
            if(frames[s].list) record_vit_reuse(frames[s]);
        }
    }

    void enable_deep_reuse() {
        for(unsigned s=0;s<3;++s){
            if(frames[s].list) record_deep_reuse(frames[s]);
        }
    }

    void enable_vit_pipe(int stages) {
        for(unsigned s=0;s<3;++s){
            if(frames[s].list) record_vit_pipe(frames[s],stages);
        }
    }

    void enable_vit_bypass() {
        for(unsigned s=0;s<3;++s){
            if(frames[s].list) record_vit_bypass(frames[s]);
        }
    }

    ze_command_list_handle_t select_exec_list(Frame& f, int part) {
        if((part==1||part==2) && (!f.list_a || !f.list_b)) record_split(f);
        if((part==3||part==4) && (!f.list_vit_save || !f.list_vit_skip)) record_vit_reuse(f);
        if((part==5||part==6) && (!f.list_deep_save || !f.list_deep_skip)) record_deep_reuse(f);
        if((part==10||part==11) && !f.list_vit_pipe2[0]) record_vit_pipe(f,2);
        if((part>=12&&part<=15) && !f.list_vit_pipe4[0]) record_vit_pipe(f,4);
        if(part==16 && !f.list_vit_bypass) record_vit_bypass(f);
        switch(part){
        case 1: return f.list_a;
        case 2: return f.list_b;
        case 3: return f.list_vit_save;
        case 4: return f.list_vit_skip;
        case 5: return f.list_deep_save;
        case 6: return f.list_deep_skip;
        case 10: return f.list_vit_pipe2[0];
        case 11: return f.list_vit_pipe2[1];
        case 12: return f.list_vit_pipe4[0];
        case 13: return f.list_vit_pipe4[1];
        case 14: return f.list_vit_pipe4[2];
        case 15: return f.list_vit_pipe4[3];
        case 16: return f.list_vit_bypass;
        default: return f.list;
        }
    }

    double read_slot_ms(unsigned slot,int part=0) {
        auto& f=frames.at(slot);
        const uint64_t t0=(part==2)?f.time[2]:f.time[0];
        const uint64_t t1=(part==2)?f.time[3]:f.time[1];
        const double total_ms=gpu.microseconds(t0,t1)/1000.0;
        if(part==0 && profile_stages && f.stage_ts){
            std::fprintf(stderr,"[nrvk-prof]");
            double sum_ms=0.0;
            for(size_t i=0;i<spans.size();++i){
                const double ms=gpu.microseconds(f.stage_ts[2*i],f.stage_ts[2*i+1])/1000.0;
                sum_ms+=ms;
                std::fprintf(stderr," %s=%.3f",spans[i].name,ms);
            }
            std::fprintf(stderr," sum=%.3f total=%.3f\n",sum_ms,total_ms);
        }
        return total_ms;
    }

    bool attach_fences(HANDLE prepared_fence,HANDLE network_done_fence) {
        const char* gs_env=std::getenv("NR_V08_GPU_SYNC");
        if(gs_env && std::strcmp(gs_env,"0")==0)return false;
        if(!gpu.supports_external_semaphores())return false;
        sem_prep=gpu.import_d3d12_semaphore(prepared_fence);
        sem_done=gpu.import_d3d12_semaphore(network_done_fence);
        const bool ok=(sem_prep!=nullptr && sem_done!=nullptr);
        std::fprintf(stderr,"[nrvk-l0] gpu_external_semaphore enabled=%u\n",unsigned(ok));
        return ok;
    }

    void submit_gpu_sync(const EngineFrame& input,uint64_t fence_value,unsigned slot,int part=0) {
        auto& f=frames.at(slot);
        if(!f.list)record(f);
        if(part!=2) fill_pixel_io(input,*f.staging);
        ze_command_list_handle_t exec_list=select_exec_list(f,part);
        ze_external_semaphore_wait_params_ext_t wp{ZE_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_WAIT_PARAMS_EXT,nullptr,fence_value};
        ze_external_semaphore_signal_params_ext_t sp{ZE_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS_EXT,nullptr,fence_value};
        if(gpu.imm_list){
            gpu.check(gpu.fnWaitSem(gpu.imm_list,1,&sem_prep,&wp,nullptr,0,nullptr),"Imm wait ext sem");
            gpu.check(gpu.fnImmAppendLists(gpu.imm_list,1,&exec_list,nullptr,0,nullptr),"Imm append graph");
            gpu.check(gpu.fnSigSem(gpu.imm_list,1,&sem_done,&sp,nullptr,0,nullptr),"Imm sig ext sem");
        }else{
            gpu.check(gpu.zeCommandListReset(f.wait_list),"Reset sem wait list");
            gpu.check(gpu.fnWaitSem(f.wait_list,1,&sem_prep,&wp,nullptr,0,nullptr),"Append wait external semaphore");
            gpu.check(gpu.zeCommandListClose(f.wait_list),"Close sem wait list");
            gpu.check(gpu.zeCommandListReset(f.signal_list),"Reset sem sig list");
            gpu.check(gpu.fnSigSem(f.signal_list,1,&sem_done,&sp,nullptr,0,nullptr),"Append signal external semaphore");
            gpu.check(gpu.zeCommandListClose(f.signal_list),"Close sem sig list");
            ze_command_list_handle_t batch[3]={f.wait_list,exec_list,f.signal_list};
            gpu.check(gpu.zeCommandQueueExecuteCommandLists(gpu.queue,3,batch,nullptr),"Execute GPU-sync batch");
        }
        if(part!=1) history_index^=1u;
    }

    double execute(const EngineFrame& input,unsigned slot_override=UINT_MAX,int part=0) {
        const unsigned slot=(slot_override==UINT_MAX) ? history_index : slot_override;
        auto& f=frames.at(slot);
        if(!f.list)record(f);
        if(part!=2) fill_pixel_io(input,*f.staging);
        ze_command_list_handle_t exec_list=select_exec_list(f,part);
        if(gpu.imm_list)
            gpu.check(gpu.fnImmAppendLists(gpu.imm_list,1,&exec_list,nullptr,0,nullptr),"Imm replay graph");
        else
            gpu.check(gpu.zeCommandQueueExecuteCommandLists(gpu.queue,1,&exec_list,nullptr),"Replay recorded graph");
        drain();
        const double total_ms=read_slot_ms(slot,part);
        if(part!=1) history_index^=1u;
        return total_ms;
    }

    double read_slot_ms_2pass(unsigned slot) {
        auto& f=frames.at(slot);
        return gpu.microseconds(f.time[0],f.time[3])/1000.0;
    }

    void submit_gpu_sync_2pass(const EngineFrame& p1,const EngineFrame& p2,uint64_t fence_value,unsigned slot) {
        auto& f=frames.at(slot);
        if(!f.list)record(f);
        if(!f.list_p2)record_p2(f);
        EngineFrame e1=p1;
        e1.output=static_cast<float*>(pass1_buf);
        EngineFrame e2=p2;
        e2.color=static_cast<const float*>(pass1_buf);
        fill_pixel_io(e1,*f.staging,false);
        fill_pixel_io(e2,*f.staging_p2,true);
        ze_external_semaphore_wait_params_ext_t wp{ZE_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_WAIT_PARAMS_EXT,nullptr,fence_value};
        ze_external_semaphore_signal_params_ext_t sp{ZE_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS_EXT,nullptr,fence_value};
        if(gpu.imm_list){
            gpu.check(gpu.fnWaitSem(gpu.imm_list,1,&sem_prep,&wp,nullptr,0,nullptr),"Imm wait ext sem (2pass)");
            gpu.check(gpu.fnImmAppendLists(gpu.imm_list,1,&f.list,nullptr,0,nullptr),"Imm append graph pass1");
            gpu.check(gpu.fnImmAppendLists(gpu.imm_list,1,&f.list_p2,nullptr,0,nullptr),"Imm append graph pass2");
            gpu.check(gpu.fnSigSem(gpu.imm_list,1,&sem_done,&sp,nullptr,0,nullptr),"Imm sig ext sem (2pass)");
        }else{
            gpu.check(gpu.zeCommandListReset(f.wait_list),"Reset sem wait list");
            gpu.check(gpu.fnWaitSem(f.wait_list,1,&sem_prep,&wp,nullptr,0,nullptr),"Append wait external semaphore");
            gpu.check(gpu.zeCommandListClose(f.wait_list),"Close sem wait list");
            gpu.check(gpu.zeCommandListReset(f.signal_list),"Reset sem sig list");
            gpu.check(gpu.fnSigSem(f.signal_list,1,&sem_done,&sp,nullptr,0,nullptr),"Append signal external semaphore");
            gpu.check(gpu.zeCommandListClose(f.signal_list),"Close sem sig list");
            ze_command_list_handle_t batch[4]={f.wait_list,f.list,f.list_p2,f.signal_list};
            gpu.check(gpu.zeCommandQueueExecuteCommandLists(gpu.queue,4,batch,nullptr),"Execute GPU-sync 2pass batch");
        }
        history_index^=1u;
    }

    double execute_2pass(const EngineFrame& p1,const EngineFrame& p2) {
        const unsigned slot=history_index;
        auto& f=frames.at(slot);
        if(!f.list)record(f);
        if(!f.list_p2)record_p2(f);
        EngineFrame e1=p1;
        e1.output=static_cast<float*>(pass1_buf);
        EngineFrame e2=p2;
        e2.color=static_cast<const float*>(pass1_buf);
        fill_pixel_io(e1,*f.staging,false);
        fill_pixel_io(e2,*f.staging_p2,true);
        if(gpu.imm_list){
            gpu.check(gpu.fnImmAppendLists(gpu.imm_list,1,&f.list,nullptr,0,nullptr),"Imm replay pass1");
            gpu.check(gpu.fnImmAppendLists(gpu.imm_list,1,&f.list_p2,nullptr,0,nullptr),"Imm replay pass2");
        }else{
            ze_command_list_handle_t batch[2]={f.list,f.list_p2};
            gpu.check(gpu.zeCommandQueueExecuteCommandLists(gpu.queue,2,batch,nullptr),"Replay recorded 2pass graph");
        }
        drain();
        const double total_ms=read_slot_ms_2pass(slot);
        history_index^=1u;
        return total_ms;
    }

    void drain() {
        if(gpu.imm_list && gpu.fnCmdListHostSync)
            gpu.check(gpu.fnCmdListHostSync(gpu.imm_list,10000000000ull),"Wait for imm graph");
        else
            gpu.check(gpu.zeCommandQueueSynchronize(gpu.queue,10000000000ull),"Wait for recorded graph");
    }
};

Engine* engine_open(LUID luid,const char* manifest,int ordinal){return new Engine(luid,manifest,ordinal);}
void engine_close(Engine* engine){delete engine;}
void engine_configure(Engine& e,unsigned w,unsigned h,unsigned pw,unsigned ph){e.configure(w,h,pw,ph);}
void* engine_import(Engine& e,HANDLE h,std::size_t n){return e.import(h,n);}
double engine_execute(Engine& e,const EngineFrame& f){return e.execute(f);}
double engine_execute_part(Engine& e,const EngineFrame& f,unsigned s,int part){return e.execute(f,s,part);}
double engine_execute_2pass(Engine& e,const EngineFrame& p1,const EngineFrame& p2){return e.execute_2pass(p1,p2);}
bool engine_attach_fences(Engine& e,HANDLE p,HANDLE n){return e.attach_fences(p,n);}
void engine_submit_gpu_sync(Engine& e,const EngineFrame& f,uint64_t v,unsigned s){e.submit_gpu_sync(f,v,s,0);}
void engine_submit_gpu_sync_part(Engine& e,const EngineFrame& f,uint64_t v,unsigned s,int part){e.submit_gpu_sync(f,v,s,part);}
void engine_submit_gpu_sync_2pass(Engine& e,const EngineFrame& p1,const EngineFrame& p2,uint64_t v,unsigned s){e.submit_gpu_sync_2pass(p1,p2,v,s);}
double engine_read_slot_ms(Engine& e,unsigned s){return e.read_slot_ms(s,0);}
double engine_read_slot_ms_part(Engine& e,unsigned s,int part){return e.read_slot_ms(s,part);}
double engine_read_slot_ms_2pass(Engine& e,unsigned s){return e.read_slot_ms_2pass(s);}
void engine_enable_split(Engine& e){e.enable_split();}
void engine_enable_vit_reuse(Engine& e){e.enable_vit_reuse();}
void engine_enable_deep_reuse(Engine& e){e.enable_deep_reuse();}
void engine_enable_vit_pipe(Engine& e,int stages){e.enable_vit_pipe(stages);}
void engine_enable_vit_bypass(Engine& e){e.enable_vit_bypass();}
void engine_drain(Engine& e){e.drain();}
const char* engine_profile(const Engine& e){return e.profile();}
const char* engine_build_id(const Engine& e){return e.build_id();}

unsigned engine_plan_check(const char* manifest,unsigned width,unsigned height) {
    auto graph=make_graph(fs::u8path(manifest),width,height);
    DeviceOrCpu cpu{nullptr};
    Runner runner(graph,cpu,true);
    unsigned launches=0;
    StageQueue verify([&](const KernelLaunch& launch){
        std::cout<<"ABI "<<launch.name;
        for(unsigned a=0;a<launch.arg_count;++a)
            std::cout<<' '<<(launch.args[a].pointer?'p':'v')<<launch.args[a].size;
        std::cout<<'\n';
        ++launches;
    });
    for(unsigned i=0;i<=last_ordinal;++i)runner.record(verify,i,true);
    if(launches!=expected_launches)throw std::runtime_error("Host launch inventory changed");
    return launches;
}

