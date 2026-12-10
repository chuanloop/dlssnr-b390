#pragma once

#include <functional>
#include <sycl/detail/compile_time_kernel_info.hpp>



struct KernelArgument {
    const void* data;
    std::size_t size;
    bool pointer;
};

struct KernelLaunch {
    const char* name;
    std::array<unsigned,3> groups, local;
    std::array<KernelArgument,24> args;
    unsigned arg_count;
    bool indirect_device;
};

// The same closure is used for the AOT entry and for Level Zero argument
// packing. Read capture offsets from the compiler rather than duplicating ABI
// or transcribing the order of kernel captures in each pass.
class StageQueue {
    std::function<void(const KernelLaunch&)> record;
#ifdef NR_GENERATE_ABI
    sycl::queue* aot_queue = nullptr;
#endif
public:
    explicit StageQueue(std::function<void(const KernelLaunch&)> sink) : record(std::move(sink)) {}

    template<class Name, int D, class Properties, class Kernel>
    void parallel_for(sycl::nd_range<D> range, Properties props, Kernel kernel, bool indirect_device=false) {
#ifdef NR_GENERATE_ABI
        // This arm instantiates the SYCL AOT entry. The benchmark and CPU
        // recorder only construct StageQueue with a native sink.
        if (aot_queue) {
            aot_queue->parallel_for<Name>(range,props,kernel);
            return;
        }

#endif
        const auto& info = sycl::detail::CompileTimeKernelInfo<Name>;
        KernelLaunch launch{info.Name.data(),{1,1,1},{1,1,1},{},0,indirect_device};
        if (!info.NumParams || info.NumParams > launch.args.size())
            throw std::runtime_error("Invalid AOT kernel argument count");
        for (int i = 0; i < D; ++i) {
            const auto n=range.get_global_range()[i], local=range.get_local_range()[i];
            if(!local || !n || n%local)throw std::runtime_error(std::string("Nondivisible native launch: ")+launch.name);
            // SYCL's last dimension is Level Zero X.
            launch.groups[i] = static_cast<unsigned>(range.get_group_range()[D-1-i]);
            launch.local[i] = static_cast<unsigned>(range.get_local_range()[D-1-i]);
        }
        using Kind = sycl::detail::kernel_param_kind_t;
        const auto* bytes = reinterpret_cast<const char*>(&kernel);
        for (unsigned i = 0; i < info.NumParams; ++i) {
            const auto desc = info.ParamDescGetter(i);
            const bool pointer = desc.kind == Kind::kind_pointer;
            if ((!pointer && desc.kind != Kind::kind_std_layout) || desc.offset < 0)
                throw std::runtime_error("Unsupported AOT kernel capture");
            const std::size_t size = pointer ? sizeof(void*) : std::size_t(desc.info);
            if (!size || std::size_t(desc.offset)+size > sizeof(kernel))
                throw std::runtime_error("AOT kernel capture outside closure");
            launch.args[launch.arg_count++] = {bytes+desc.offset,size,pointer};
        }
        record(launch);
    }
};

class NativeList {
    friend struct RecordedProbe;
    friend class Engine;
    // A single engine, FIFO start order, and no IN_ORDER completion dependency.
    static constexpr ze_command_list_flags_t list_flags = ZE_COMMAND_LIST_FLAG_EXPLICIT_ONLY;
    static constexpr ze_command_queue_flags_t queue_flags = ZE_COMMAND_QUEUE_FLAG_EXPLICIT_ONLY;
    static_assert(!(list_flags & (ZE_COMMAND_LIST_FLAG_IN_ORDER | ZE_COMMAND_LIST_FLAG_RELAXED_ORDERING)));
    static_assert(!(queue_flags & ZE_COMMAND_QUEUE_FLAG_IN_ORDER));

#define STAGE_ZE_FUNCTIONS(X) \
    X(zeInit) X(zeDriverGet) X(zeDeviceGet) X(zeDeviceGetProperties) \
    X(zeDeviceGetCommandQueueGroupProperties) X(zeContextCreate) X(zeContextDestroy) \
    X(zeCommandQueueCreate) X(zeCommandQueueDestroy) X(zeCommandQueueExecuteCommandLists) \
    X(zeCommandQueueSynchronize) X(zeCommandListCreate) X(zeCommandListDestroy) \
    X(zeCommandListIsImmediate) X(zeCommandListGetFlags) X(zeCommandListClose) \
    X(zeCommandListReset) X(zeCommandListAppendLaunchKernel) X(zeCommandListAppendBarrier) \
    X(zeCommandListAppendWriteGlobalTimestamp) X(zeCommandListAppendMemoryCopy) \
    X(zeModuleCreate) X(zeModuleDestroy) X(zeModuleBuildLogGetString) X(zeModuleBuildLogDestroy) \
    X(zeKernelCreate) X(zeKernelDestroy) X(zeKernelSetGroupSize) X(zeKernelSetArgumentValue) X(zeKernelSetIndirectAccess) \
    X(zeMemAllocDevice) X(zeMemAllocHost) X(zeMemFree)
    

#define STAGE_DECLARE(name) decltype(&::name) name = nullptr;
    STAGE_ZE_FUNCTIONS(STAGE_DECLARE)
#undef STAGE_DECLARE

    HMODULE loader = nullptr;
    ze_driver_handle_t driver = nullptr;
    ze_device_handle_t device = nullptr;
    uint32_t engine_ordinal=0;
    bool skip_barriers=false;
    int l0_compress=1, l0_resident=1, l0_high_prio=1, l0_imm=1;
    ze_context_handle_t context = nullptr;
    ze_command_queue_handle_t queue = nullptr;
    ze_command_list_handle_t list = nullptr;
    ze_command_list_handle_t imm_list = nullptr;
    ze_module_handle_t module = nullptr;
    std::map<std::string,ze_kernel_handle_t> kernels;
    std::vector<void*> allocations;
    std::vector<std::pair<void*,std::size_t>> resident_allocs;
    std::vector<ze_external_semaphore_ext_handle_t> semaphores;
    decltype(&zeDeviceImportExternalSemaphoreExt) fnImportSem = nullptr;
    decltype(&zeDeviceReleaseExternalSemaphoreExt) fnReleaseSem = nullptr;
    decltype(&zeCommandListAppendWaitExternalSemaphoreExt) fnWaitSem = nullptr;
    decltype(&zeCommandListAppendSignalExternalSemaphoreExt) fnSigSem = nullptr;
    decltype(&zeContextMakeMemoryResident) fnMakeResident = nullptr;
    decltype(&zeContextEvictMemory) fnEvictMemory = nullptr;
    decltype(&zeCommandListCreateImmediate) fnCmdListCreateImm = nullptr;
    decltype(&zeCommandListHostSynchronize) fnCmdListHostSync = nullptr;
    decltype(&zeCommandListImmediateAppendCommandListsExp) fnImmAppendLists = nullptr;

    ze_device_properties_t properties{ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES_1_2};

    static void check(ze_result_t result, const char* operation) {
        if (result != ZE_RESULT_SUCCESS)
            throw std::runtime_error(std::string(operation)+" failed (ze_result="+
                                     std::to_string(static_cast<unsigned>(result))+")");
    }
#define STAGE_CHECK(name, ...) check(name(__VA_ARGS__), #name)

public:
    ~NativeList() {
        if (imm_list && fnCmdListHostSync) fnCmdListHostSync(imm_list,UINT64_MAX);
        if (queue) zeCommandQueueSynchronize(queue,UINT64_MAX);
        if (imm_list) zeCommandListDestroy(imm_list);
        if (list) zeCommandListDestroy(list);
        for (const auto& entry : kernels) if (entry.second) zeKernelDestroy(entry.second);
        if (fnReleaseSem) for (auto s : semaphores) if (s) fnReleaseSem(s);
        if (fnEvictMemory && context && device)
            for (const auto& r : resident_allocs) fnEvictMemory(context,device,r.first,r.second);
        for (auto* allocation : allocations) zeMemFree(context,allocation);
        if (module) zeModuleDestroy(module);
        if (queue) zeCommandQueueDestroy(queue);
        if (context) zeContextDestroy(context);
        if (loader) FreeLibrary(loader);
    }

    size_t l3_cache_bytes() const {
        using Query=decltype(&::zeDeviceGetCacheProperties);
        const auto query=reinterpret_cast<Query>(GetProcAddress(loader,"zeDeviceGetCacheProperties"));
        uint32_t count=0;
        if(!query || query(device,&count,nullptr)!=ZE_RESULT_SUCCESS || !count) return 0;
        std::vector<ze_device_cache_properties_t> caches(count,{ZE_STRUCTURE_TYPE_DEVICE_CACHE_PROPERTIES});
        if(query(device,&count,caches.data())!=ZE_RESULT_SUCCESS) return 0;
        size_t largest=0;
        for(uint32_t i=0;i<count;++i) largest=std::max(largest,caches[i].cacheSize);
        return largest;
    }

    uint32_t device_id() const { return properties.deviceId; }
    const char* device_name() const { return properties.name; }

    bool supports_external_semaphores() const {
        return fnImportSem && fnReleaseSem && fnWaitSem && fnSigSem;
    }

    ze_external_semaphore_ext_handle_t import_d3d12_semaphore(HANDLE nt_handle) {
        if (!supports_external_semaphores() || !nt_handle) return nullptr;
        ze_external_semaphore_win32_ext_desc_t win{ZE_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_WIN32_EXT_DESC,nullptr,nt_handle,nullptr};
        ze_external_semaphore_ext_desc_t desc{ZE_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_EXT_DESC,&win,ZE_EXTERNAL_SEMAPHORE_EXT_FLAG_D3D12_FENCE};
        ze_external_semaphore_ext_handle_t sem = nullptr;
        if (fnImportSem(device,&desc,&sem) != ZE_RESULT_SUCCESS || !sem) return nullptr;
        semaphores.push_back(sem);
        return sem;
    }

    void open_device(const LUID* requested=nullptr, int requested_ordinal=-1) {
        loader = LoadLibraryExW(L"ze_loader.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!loader) throw std::runtime_error("Cannot load System32\\ze_loader.dll");
#define STAGE_LOAD(name) \
        name = reinterpret_cast<decltype(name)>(GetProcAddress(loader,#name)); \
        if (!name) throw std::runtime_error("Missing Level Zero entry: " #name);
        STAGE_ZE_FUNCTIONS(STAGE_LOAD)
#undef STAGE_LOAD

        STAGE_CHECK(zeInit,ZE_INIT_FLAG_GPU_ONLY);
        uint32_t ndrivers = 0;
        STAGE_CHECK(zeDriverGet,&ndrivers,nullptr);
        std::vector<ze_driver_handle_t> drivers(ndrivers);
        STAGE_CHECK(zeDriverGet,&ndrivers,drivers.data());
        for (const auto candidate_driver : drivers) {
            uint32_t ndevices = 0;
            STAGE_CHECK(zeDeviceGet,candidate_driver,&ndevices,nullptr);
            std::vector<ze_device_handle_t> devices(ndevices);
            if (ndevices) STAGE_CHECK(zeDeviceGet,candidate_driver,&ndevices,devices.data());
            for (const auto candidate : devices) {
                ze_device_properties_t p{ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES_1_2};
                STAGE_CHECK(zeDeviceGetProperties,candidate,&p);
                if (p.type != ZE_DEVICE_TYPE_GPU || p.vendorId != 0x8086)
                    continue;
                if (!requested) {
                    const unsigned family = p.deviceId & 0xff00u;
                    if (family != 0xe200u && family != 0xb000u)
                        continue;
                }
                if (requested) {
                    ze_device_luid_ext_properties_t lid{ZE_STRUCTURE_TYPE_DEVICE_LUID_EXT_PROPERTIES};
                    p.pNext=&lid;
                    if(zeDeviceGetProperties(candidate,&p)!=ZE_RESULT_SUCCESS) continue;
                    static_assert(sizeof(LUID)==sizeof(lid.luid.id));
                    if(std::memcmp(requested,lid.luid.id,sizeof(LUID))!=0)continue;
                    p.pNext=nullptr;
                }
                if (device) throw std::runtime_error("Multiple matching Intel Level Zero GPU devices");
                device = candidate;
                driver = candidate_driver;
                properties = p;
            }
        }
        if (!device) throw std::runtime_error("Expected one matching Level Zero Intel GPU device");

        uint32_t group_count = 0;
        STAGE_CHECK(zeDeviceGetCommandQueueGroupProperties,device,&group_count,nullptr);
        std::vector<ze_command_queue_group_properties_t> groups(
            group_count,{ZE_STRUCTURE_TYPE_COMMAND_QUEUE_GROUP_PROPERTIES});
        if (group_count) STAGE_CHECK(zeDeviceGetCommandQueueGroupProperties,device,&group_count,groups.data());
        uint32_t ordinal = 0;
        if (requested_ordinal >= 0) {
            if (static_cast<uint32_t>(requested_ordinal) >= groups.size() ||
                !groups[requested_ordinal].numQueues ||
                !(groups[requested_ordinal].flags & ZE_COMMAND_QUEUE_GROUP_PROPERTY_FLAG_COMPUTE))
                throw std::runtime_error("Requested Level Zero compute queue ordinal is unavailable");
            ordinal = static_cast<uint32_t>(requested_ordinal);
        } else {
            const auto compute = std::find_if(groups.begin(),groups.end(),[](const auto& group) {
                return group.numQueues && (group.flags & ZE_COMMAND_QUEUE_GROUP_PROPERTY_FLAG_COMPUTE);
            });
            if (compute == groups.end()) throw std::runtime_error("No compute queue group");
            ordinal = static_cast<uint32_t>(compute-groups.begin());
        }
        engine_ordinal = ordinal;
        {
            using GetExtFn = decltype(&zeDriverGetExtensionFunctionAddress);
            const auto getExt = reinterpret_cast<GetExtFn>(GetProcAddress(loader,"zeDriverGetExtensionFunctionAddress"));
            auto load_ext = [&](const char* sym) -> void* {
                if (void* p = reinterpret_cast<void*>(GetProcAddress(loader,sym))) return p;
                void* p = nullptr;
                if (getExt && driver) getExt(driver,sym,&p);
                return p;
            };
            fnImportSem = reinterpret_cast<decltype(fnImportSem)>(load_ext("zeDeviceImportExternalSemaphoreExt"));
            fnReleaseSem = reinterpret_cast<decltype(fnReleaseSem)>(load_ext("zeDeviceReleaseExternalSemaphoreExt"));
            fnWaitSem = reinterpret_cast<decltype(fnWaitSem)>(load_ext("zeCommandListAppendWaitExternalSemaphoreExt"));
            fnSigSem = reinterpret_cast<decltype(fnSigSem)>(load_ext("zeCommandListAppendSignalExternalSemaphoreExt"));
            fnMakeResident = reinterpret_cast<decltype(fnMakeResident)>(GetProcAddress(loader,"zeContextMakeMemoryResident"));
            fnEvictMemory = reinterpret_cast<decltype(fnEvictMemory)>(GetProcAddress(loader,"zeContextEvictMemory"));
            fnCmdListCreateImm = reinterpret_cast<decltype(fnCmdListCreateImm)>(GetProcAddress(loader,"zeCommandListCreateImmediate"));
            fnCmdListHostSync = reinterpret_cast<decltype(fnCmdListHostSync)>(GetProcAddress(loader,"zeCommandListHostSynchronize"));
            fnImmAppendLists = reinterpret_cast<decltype(fnImmAppendLists)>(load_ext("zeCommandListImmediateAppendCommandListsExp"));
        }
        auto env_int=[](const char* name,int def){
            const char* v=std::getenv(name);
            return (v && *v) ? std::atoi(v) : def;
        };
        l0_compress=env_int("NR_V08_L0_COMPRESS",0);
        l0_resident=(env_int("NR_V08_L0_RESIDENT",1)!=0 && fnMakeResident!=nullptr) ? 1 : 0;
        l0_high_prio=(env_int("NR_V08_L0_HIGH_PRIO",0)!=0) ? 1 : 0;
        l0_imm=(env_int("NR_V08_L0_IMM",1)!=0 && fnCmdListCreateImm && fnCmdListHostSync && fnImmAppendLists) ? 1 : 0;

        const ze_context_desc_t c{ZE_STRUCTURE_TYPE_CONTEXT_DESC};
        STAGE_CHECK(zeContextCreate,driver,&c,&context);
        ze_command_queue_priority_t prio = l0_high_prio ? ZE_COMMAND_QUEUE_PRIORITY_PRIORITY_HIGH : ZE_COMMAND_QUEUE_PRIORITY_NORMAL;
        ze_command_queue_desc_t q{ZE_STRUCTURE_TYPE_COMMAND_QUEUE_DESC,nullptr,ordinal,0,
                                  queue_flags,ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS,prio};
        if (l0_high_prio && zeCommandQueueCreate(context,device,&q,&queue) != ZE_RESULT_SUCCESS) {
            l0_high_prio = 0;
            prio = ZE_COMMAND_QUEUE_PRIORITY_NORMAL;
            q.priority = prio;
            STAGE_CHECK(zeCommandQueueCreate,context,device,&q,&queue);
        } else if (!queue) {
            STAGE_CHECK(zeCommandQueueCreate,context,device,&q,&queue);
        }
        if (l0_imm) {
            const ze_command_queue_desc_t iq{ZE_STRUCTURE_TYPE_COMMAND_QUEUE_DESC,nullptr,ordinal,0,
                                             ZE_COMMAND_QUEUE_FLAG_IN_ORDER,ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS,prio};
            if (fnCmdListCreateImm(context,device,&iq,&imm_list) != ZE_RESULT_SUCCESS) {
                imm_list = nullptr;
                l0_imm = 0;
            }
        }
        std::fprintf(stderr,"[nrvk-l0] opt compress=%d resident=%d high_prio=%d imm=%d\n",
                     l0_compress,l0_resident,l0_high_prio,l0_imm);
        const ze_command_list_desc_t l{ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC,nullptr,ordinal,list_flags};
        STAGE_CHECK(zeCommandListCreate,context,device,&l,&list);
        ze_bool_t immediate = true;
        ze_command_list_flags_t observed_flags = 0;
        STAGE_CHECK(zeCommandListIsImmediate,list,&immediate);
        STAGE_CHECK(zeCommandListGetFlags,list,&observed_flags);
        if (immediate || observed_flags != list_flags)
            throw std::runtime_error("Expected regular FIFO-start Level Zero list");
        std::cout << "LEVEL_ZERO regular=1 ordinal=" << ordinal << " queue_index=0 list_flags="
                  << observed_flags << " launch_events=0 device_id=0x" << std::hex << properties.deviceId
                  << std::dec << " device=" << properties.name << '\n';
    }

    void load_module(const std::vector<std::uint8_t>& image, ze_module_format_t format=ZE_MODULE_FORMAT_NATIVE) {
        if (module) {
            zeModuleDestroy(module);
            module = nullptr;
        }
        const char* build_flags = (format == ZE_MODULE_FORMAT_IL_SPIRV) ? "-vc-codegen" : nullptr;
        const ze_module_desc_t m{ZE_STRUCTURE_TYPE_MODULE_DESC,nullptr,format,
                                 image.size(),image.data(),build_flags,nullptr};
        ze_module_build_log_handle_t log = nullptr;
        const auto status = zeModuleCreate(context,device,&m,&module,&log);
        if (log) {
            if (status != ZE_RESULT_SUCCESS) {
                std::size_t length = 0;
                if (zeModuleBuildLogGetString(log,&length,nullptr) == ZE_RESULT_SUCCESS && length) {
                    std::string message(length,'\0');
                    if (zeModuleBuildLogGetString(log,&length,message.data()) == ZE_RESULT_SUCCESS)
                        std::cerr << message.c_str() << '\n';
                }
            }
            zeModuleBuildLogDestroy(log);
        }
        check(status, format == ZE_MODULE_FORMAT_IL_SPIRV ? "zeModuleCreate(SPIRV)" : "zeModuleCreate(NATIVE)");
    }

    void open(const std::vector<std::uint8_t>& image, const LUID* requested=nullptr,
              int requested_ordinal=-1, ze_module_format_t format=ZE_MODULE_FORMAT_NATIVE) {
        open_device(requested, requested_ordinal);
        load_module(image, format);
    }

    template<class T> T* alloc(std::size_t n, bool host = false, bool compressible = true) {
        void* ptr = nullptr;
        if (host) {
            ze_host_mem_alloc_desc_t h{ZE_STRUCTURE_TYPE_HOST_MEM_ALLOC_DESC};
            h.flags = ZE_HOST_MEM_ALLOC_FLAG_BIAS_CACHED;
            STAGE_CHECK(zeMemAllocHost,context,&h,n*sizeof(T),64,&ptr);
        } else {
            ze_memory_compression_hints_ext_desc_t comp{
                ZE_STRUCTURE_TYPE_MEMORY_COMPRESSION_HINTS_EXT_DESC, nullptr,
                ZE_MEMORY_COMPRESSION_HINTS_EXT_FLAG_COMPRESSED};
            ze_device_mem_alloc_desc_t d{ZE_STRUCTURE_TYPE_DEVICE_MEM_ALLOC_DESC};
            d.flags = ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_CACHED;
            const bool want_comp = (l0_compress == 1) || (l0_compress == 2 && compressible);
            if (want_comp) d.pNext = &comp;
            ze_result_t rc = zeMemAllocDevice(context,&d,n*sizeof(T),64,device,&ptr);
            if (rc != ZE_RESULT_SUCCESS && d.pNext) {
                d.pNext = nullptr;
                rc = zeMemAllocDevice(context,&d,n*sizeof(T),64,device,&ptr);
            }
            check(rc, "zeMemAllocDevice");
            if (l0_resident && fnMakeResident && n > 0) {
                if (fnMakeResident(context,device,ptr,n*sizeof(T)) == ZE_RESULT_SUCCESS)
                    resident_allocs.emplace_back(ptr,n*sizeof(T));
            }
        }
        allocations.push_back(ptr);
        return static_cast<T*>(ptr);
    }

    void launch(const KernelLaunch& spec) {
        auto& kernel = kernels[spec.name];
        if (!kernel) {
            const ze_kernel_desc_t d{ZE_STRUCTURE_TYPE_KERNEL_DESC,nullptr,0,spec.name};
            STAGE_CHECK(zeKernelCreate,module,&d,&kernel);
            STAGE_CHECK(zeKernelSetGroupSize,kernel,spec.local[0],spec.local[1],spec.local[2]);
            // PixelIO contains device pointers to the source, history and output images.
            // These allocations are not direct kernel arguments.
            if(spec.indirect_device)
                STAGE_CHECK(zeKernelSetIndirectAccess,kernel,ZE_KERNEL_INDIRECT_ACCESS_FLAG_DEVICE);
        }
        for (unsigned i = 0; i < spec.arg_count; ++i)
            STAGE_CHECK(zeKernelSetArgumentValue,kernel,i,spec.args[i].size,spec.args[i].data);
        const ze_group_count_t groups{spec.groups[0],spec.groups[1],spec.groups[2]};
        STAGE_CHECK(zeCommandListAppendLaunchKernel,list,kernel,&groups,nullptr,0,nullptr);
    }

    void timestamp(std::uint64_t* dst) {
        STAGE_CHECK(zeCommandListAppendWriteGlobalTimestamp,list,dst,nullptr,0,nullptr);
    }

    void barrier() {
        if (!skip_barriers)
            STAGE_CHECK(zeCommandListAppendBarrier,list,nullptr,0,nullptr);
    }

    void execute() {
        STAGE_CHECK(zeCommandListClose,list);
        STAGE_CHECK(zeCommandQueueExecuteCommandLists,queue,1,&list,nullptr);
        STAGE_CHECK(zeCommandQueueSynchronize,queue,UINT64_MAX);
        STAGE_CHECK(zeCommandListReset,list);
    }

    void copy(void* dst, const void* src, std::size_t size) {
        STAGE_CHECK(zeCommandListAppendMemoryCopy,list,dst,src,size,nullptr,0,nullptr);
        execute();
    }

    double microseconds(std::uint64_t start, std::uint64_t end) const {
        const auto bits = properties.timestampValidBits;
        if (!bits || bits > 64 || !properties.timerResolution)
            throw std::runtime_error("Invalid Level Zero global timestamp properties");
        const auto mask = UINT64_MAX >> (64-bits);
        const auto ticks = (end-start)&mask;
        if (!ticks) throw std::runtime_error("Zero Level Zero frame interval");
        return double(ticks)*1000000.0/double(properties.timerResolution);
    }
};

#undef STAGE_CHECK
#undef STAGE_ZE_FUNCTIONS



