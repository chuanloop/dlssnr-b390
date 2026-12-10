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
    sycl::queue* aot_queue = nullptr;
public:
    explicit StageQueue(std::function<void(const KernelLaunch&)> sink) : record(std::move(sink)) {}

    template<class Name, int D, class Properties, class Kernel>
    void parallel_for(sycl::nd_range<D> range, Properties props, Kernel kernel, bool indirect_device=false) {
        // This arm instantiates the SYCL AOT entry. The benchmark and CPU
        // recorder only construct StageQueue with a native sink.
        if (aot_queue) {
            aot_queue->parallel_for<Name>(range,props,kernel);
            return;
        }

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
    ze_device_handle_t device = nullptr;
    ze_context_handle_t context = nullptr;
    ze_command_queue_handle_t queue = nullptr;
    ze_command_list_handle_t list = nullptr;
    ze_module_handle_t module = nullptr;
    std::map<std::string,ze_kernel_handle_t> kernels;
    std::vector<void*> allocations;

    ze_device_properties_t properties{ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES_1_2};

    static void check(ze_result_t result, const char* operation) {
        if (result != ZE_RESULT_SUCCESS)
            throw std::runtime_error(std::string(operation)+" failed (ze_result="+
                                     std::to_string(static_cast<unsigned>(result))+")");
    }
#define STAGE_CHECK(name, ...) check(name(__VA_ARGS__), #name)

public:
    ~NativeList() {
        if (queue) zeCommandQueueSynchronize(queue,UINT64_MAX);
        if (list) zeCommandListDestroy(list);
        for (const auto& entry : kernels) if (entry.second) zeKernelDestroy(entry.second);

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

    void open(const std::vector<std::uint8_t>& zebin) {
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
        ze_driver_handle_t driver = nullptr;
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
                const unsigned family = p.deviceId & 0xff00u;
                if (family != 0xe200u && family != 0xb000u)
                    continue;
                if (device) throw std::runtime_error("Multiple Intel Xe (BMG/PTL) devices");
                device = candidate;
                driver = candidate_driver;
                properties = p;
            }
        }
        if (!device) throw std::runtime_error("Expected one native Level Zero Intel BMG device");

        uint32_t group_count = 0;
        STAGE_CHECK(zeDeviceGetCommandQueueGroupProperties,device,&group_count,nullptr);
        std::vector<ze_command_queue_group_properties_t> groups(
            group_count,{ZE_STRUCTURE_TYPE_COMMAND_QUEUE_GROUP_PROPERTIES});
        if (group_count) STAGE_CHECK(zeDeviceGetCommandQueueGroupProperties,device,&group_count,groups.data());
        const auto compute = std::find_if(groups.begin(),groups.end(),[](const auto& group) {
            return group.numQueues && (group.flags & ZE_COMMAND_QUEUE_GROUP_PROPERTY_FLAG_COMPUTE);
        });
        if (compute == groups.end()) throw std::runtime_error("No compute queue group");
        const auto ordinal = static_cast<uint32_t>(compute-groups.begin());
        const ze_context_desc_t c{ZE_STRUCTURE_TYPE_CONTEXT_DESC};
        STAGE_CHECK(zeContextCreate,driver,&c,&context);
        const ze_command_queue_desc_t q{ZE_STRUCTURE_TYPE_COMMAND_QUEUE_DESC,nullptr,ordinal,0,
                                        queue_flags,ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS,
                                        ZE_COMMAND_QUEUE_PRIORITY_NORMAL};
        STAGE_CHECK(zeCommandQueueCreate,context,device,&q,&queue);
        const ze_command_list_desc_t l{ZE_STRUCTURE_TYPE_COMMAND_LIST_DESC,nullptr,ordinal,list_flags};
        STAGE_CHECK(zeCommandListCreate,context,device,&l,&list);
        ze_bool_t immediate = true;
        ze_command_list_flags_t observed_flags = 0;
        STAGE_CHECK(zeCommandListIsImmediate,list,&immediate);
        STAGE_CHECK(zeCommandListGetFlags,list,&observed_flags);
        if (immediate || observed_flags != list_flags)
            throw std::runtime_error("Expected regular FIFO-start Level Zero list");

        const bool is_spirv = zebin.size() >= 4 && zebin[0] == 0x03 && zebin[1] == 0x02 && zebin[2] == 0x23 && zebin[3] == 0x07;
        const char* build_flags = is_spirv ? "-vc-codegen" : nullptr;
        const ze_module_desc_t m{ZE_STRUCTURE_TYPE_MODULE_DESC,nullptr,
                                 is_spirv ? ZE_MODULE_FORMAT_IL_SPIRV : ZE_MODULE_FORMAT_NATIVE,
                                 zebin.size(),zebin.data(),build_flags,nullptr};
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
        check(status,"zeModuleCreate(NATIVE)");
        std::cout << "LEVEL_ZERO regular=1 ordinal=" << ordinal << " queue_index=0 list_flags="
                  << observed_flags << " launch_events=0 device=" << properties.name << '\n';
    }

    template<class T> T* alloc(std::size_t n, bool host = false, bool /*compressible*/ = true) {
        void* ptr = nullptr;
        if (host) {
            const ze_host_mem_alloc_desc_t h{ZE_STRUCTURE_TYPE_HOST_MEM_ALLOC_DESC};
            STAGE_CHECK(zeMemAllocHost,context,&h,n*sizeof(T),64,&ptr);
        } else {
            const ze_device_mem_alloc_desc_t d{ZE_STRUCTURE_TYPE_DEVICE_MEM_ALLOC_DESC};
            STAGE_CHECK(zeMemAllocDevice,context,&d,n*sizeof(T),64,device,&ptr);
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



