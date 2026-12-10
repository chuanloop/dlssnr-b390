#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>
#include <iomanip>
#include "port_network_bridge_backend_model_identity.inc"
#include "port_network_bridge_backend_plan.inc"
#include "nr_geometry.h"
#include "nr_network_shape.inc"
#include "port_network_bridge_backend_frozen.inc"
struct NRVK_Backend {
    NRGeometry geometry=nr_geometry({1280,720},{1280,720},{1280,720});
    Plan plan;
    std::string manifest_dir,image_tail16_spv;
    bool direct_images=false;
};
#ifdef STAGE2_MULTIRES_ROUTE
#include "build/multires_route_functions.inc"
#else
#include "build/route_functions.inc"
#endif
int main(int argc,char** argv) try {
#ifdef STAGE2_MULTIRES_ROUTE
    if(argc!=4) return 2;
#else
    if(argc!=2) return 2;
#endif
    NRVK_Backend b;
#ifdef STAGE2_MULTIRES_ROUTE
    const NRSize extent{uint32_t(std::stoul(argv[2])),uint32_t(std::stoul(argv[3]))};
    b.geometry=nr_geometry(extent,extent,extent);
#endif
    auto p=read_plan((std::filesystem::path(argv[1])/"port_network_runtime.txt").string());
    route_production_plan(&b,std::move(p),argv[1]);
    if(!b.direct_images || b.plan.passes.size()!=193) throw std::runtime_error("K6 full route mismatch");
    for(size_t i=0;i<b.plan.buffers.size();++i) {
        const auto& x=b.plan.buffers[i];
        std::cout<<"BUFFER\t"<<i<<'\t'<<x.name<<'\t'<<x.bytes<<'\t'<<x.path<<'\n';
    }
    for(size_t i=0;i<b.plan.passes.size();++i) {
        const auto& x=b.plan.passes[i];
        std::cout<<"PASS\t"<<i<<'\t'<<x.row<<'\t'<<x.name<<'\t'<<x.spv<<'\t'<<x.gx<<','<<x.gy<<','<<x.gz<<'\n';
        std::cout<<"PUSH";for(auto n:x.push)std::cout<<'\t'<<int32_t(n); std::cout<<'\n';
        for(const auto& a:x.bindings)std::cout<<"BIND\t"<<a.binding<<'\t'<<a.resource<<'\t'<<a.offset<<'\t'<<a.bytes<<'\n';
    }
    return 0;
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 2;}
