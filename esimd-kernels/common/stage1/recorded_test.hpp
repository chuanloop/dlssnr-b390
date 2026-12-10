#pragma once

// The callbacks exercise the production L0 adapter without opening a device.
struct RecordedProbe {
    static inline RecordedProbe* active=nullptr;
    unsigned launched=0, barriers=0, stamps=0, n16_launches=0;
    std::array<std::uint64_t*,2> stamp_addresses{};
    bool ready=false;
    std::map<std::string,std::string> bindings;
    void attach(NativeList& gpu) {
        active=this;
        gpu.zeKernelCreate=[](ze_module_handle_t,const ze_kernel_desc_t*,ze_kernel_handle_t* h) {
            *h=reinterpret_cast<ze_kernel_handle_t>(active);
            return ZE_RESULT_SUCCESS;
        };
        gpu.zeKernelDestroy=[](ze_kernel_handle_t){return ZE_RESULT_SUCCESS;};
        gpu.zeKernelSetGroupSize=[](ze_kernel_handle_t,unsigned,unsigned,unsigned){return ZE_RESULT_SUCCESS;};
        gpu.zeKernelSetArgumentValue=[](ze_kernel_handle_t,unsigned,std::size_t,const void*){return ZE_RESULT_SUCCESS;};
        gpu.zeCommandListAppendLaunchKernel=[](ze_command_list_handle_t,ze_kernel_handle_t,const ze_group_count_t* g,
              ze_event_handle_t signal,unsigned count,ze_event_handle_t* wait) {
            if (!active->ready || signal || count || wait || !g->groupCountX || !g->groupCountY || !g->groupCountZ)
                throw std::runtime_error("Missing pass barrier or invalid native launch");
            active->ready=false;
            ++active->launched;
            return ZE_RESULT_SUCCESS;
        };
        gpu.zeCommandListAppendBarrier=[](ze_command_list_handle_t,ze_event_handle_t,unsigned,ze_event_handle_t*) {
            active->ready=true; ++active->barriers; return ZE_RESULT_SUCCESS;
        };
        gpu.zeCommandListAppendWriteGlobalTimestamp=[](ze_command_list_handle_t,std::uint64_t* dst,
                ze_event_handle_t signal,unsigned count,ze_event_handle_t* wait) {
            if (active->stamps>=2 || signal || count || wait ||
                (active->stamps==0 && active->launched!=0) ||
                (active->stamps==1 && (active->launched!=stage_count || !active->ready)))
                throw std::runtime_error("Misplaced frame timestamp");
            active->stamp_addresses[active->stamps++]=dst;
            return ZE_RESULT_SUCCESS;
        };
    }
    void bind(const KernelLaunch& launch) {
        if (std::string(launch.name).find("DenseN16")!=std::string::npos) {
            if (launch.local!=std::array<unsigned,3>{2,3,1} || launch.groups!=std::array<unsigned,3>{32,3,1})
                throw std::runtime_error("M32xN16 full-shape grid");
            ++n16_launches;
        }
        std::string args;
        for (unsigned i=0;i<launch.arg_count;++i)
            args+=(launch.args[i].pointer ? " p" : " v")+std::to_string(launch.args[i].size);
        if (bindings.emplace(launch.name,args).first->second!=args) throw std::runtime_error("Unstable kernel ABI");
    }
};

void test_recorded() {
    RecordedProbe probe;
    NativeList gpu;
    probe.attach(gpu);
    StageQueue q([&](const KernelLaunch& launch){probe.bind(launch); gpu.launch(launch);});
    Replay replay(q);
    std::vector<half> arena(3*1024*1024/2), residual(vit_rows*1024), xs(split_rows*512), xv(vit_rows*1024);
    replay.workspace(arena.data(),residual.data(),xs.data(),xv.data());
    const auto* a=arena.data();
    const auto* y=a+xs.size();
    const auto* attn=a+arena.size()-residual.size();
    const auto* r=residual.data();
    const std::array<const half*,stage_count> outputs{
        a,y,a,y,
        a,r,a,attn,r,
        a,r,a,attn,r
    };
    std::uint64_t stamps[2]{};
    int next_pass=0;
    replay.frame(gpu,stamps,[&](int i,const half* ptr,unsigned count){
        if (i!=next_pass || probe.launched!=static_cast<unsigned>(i+1) || count!=elements(i))
            throw std::runtime_error("Audit must cover each full output in launch order");
        const auto addr=reinterpret_cast<std::uintptr_t>(ptr);
        const auto fits=[&](const std::vector<half>& buf){
            const auto begin=reinterpret_cast<std::uintptr_t>(buf.data());
            return addr>=begin && addr+count*sizeof(half)<=begin+buf.size()*sizeof(half);
        };
        if (ptr!=outputs[i] || (!fits(arena) && !fits(residual)))
            throw std::runtime_error("Incorrect reused output binding");
        ++next_pass;
    });
    if (next_pass!=stage_count || probe.launched!=stage_count || probe.bindings.size()!=9 ||
        probe.barriers!=stage_count+1 || probe.stamps!=2 ||
        probe.stamp_addresses!=std::array<std::uint64_t*,2>{stamps,stamps+1} ||
        Replay::workspace_bytes()!=(arena.size()+residual.size())*sizeof(half))
        throw std::runtime_error("Invalid production frame record");
    if (probe.n16_launches!=4) throw std::runtime_error("Expected four M32xN16 passes");
    std::cout<<"PLAN launches="<<probe.launched<<" workspace_bytes="<<Replay::workspace_bytes()
             <<" outputs="<<next_pass<<" timestamp_pair=1 PASS\n";
    std::cout<<"M32xN16 full-shape WGs=96 threads=576 split_k=1 launches="<<probe.n16_launches<<" PASS\n";
    std::array<unsigned,split_rows> visited{};
    for (unsigned win=0;win<split_window_count;++win)
        for (unsigned m=0;m<split_window_rows;++m) {
            if (!window_valid(win,m/16)) continue;
            const unsigned row=window_tile(win,m/16)*16+m%16;
            if (row>=visited.size() || visited[row]++) throw std::runtime_error("Invalid window mapping");
        }
    if (std::count(visited.begin(),visited.end(),1u)!=split_rows) throw std::runtime_error("Missing row");
    std::cout<<"Split16 valid rows=1056 padded=96 PASS\n";
    for (auto& [name,args]:probe.bindings) std::cout<<"ABI "<<name<<args<<'\n';
}
