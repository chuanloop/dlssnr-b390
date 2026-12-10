#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <bcrypt.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "bridge_abi.hpp"
#include "engine_api.hpp"
#include "nr_geometry.h"
#include "nr_resample.h"
#include "controls_status.inc"
#include "NativePrepare.h"
#include "PrepareY.h"
#include "PrepareX.h"
#include "NativeRecover.h"
#include "RecoverFused.h"
#include "ReuseSeed.h"
#include "ReuseWarp.h"
#include "FastPrep.h"
#include "FastBoxCoef.h"
#include "FastBoxMean.h"
#include "FastApply.h"
#include "IlPrep.h"
#include "IlCommit.h"
#include "PostFinish.h"

using Microsoft::WRL::ComPtr;
namespace fs=std::filesystem;
namespace {
void check(HRESULT hr,const char* stage) {
    if(FAILED(hr)){
        char text[256];
        sprintf_s(text,"%s failed HRESULT 0x%08x",stage,unsigned(hr));
        throw std::runtime_error(text);
    }
}

struct Handle {
    HANDLE value=nullptr;
    ~Handle(){if(value)CloseHandle(value);}
    Handle()=default;
    Handle(Handle&& other) noexcept : value(other.value){other.value=nullptr;}
    Handle& operator=(Handle&& other) noexcept {
        if(value)CloseHandle(value);
        value=other.value;other.value=nullptr;
        return *this;
    }
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
};

enum Shader { PREPARE, PREPARE_Y, PREPARE_X, RECOVER, RECOVER_FUSED, REUSE_SEED, REUSE_WARP,
              FAST_PREP, FAST_BOX_COEF, FAST_BOX_MEAN, FAST_APPLY, IL_PREP, IL_COMMIT, POST_FINISH };
constexpr unsigned descriptors=32, bars_per_slot=4;

struct Shared {
    ComPtr<ID3D12Resource> resource;
    void* ze=nullptr;
    Handle nt;
};
struct FrameBuffers {
    Shared color,motion,depth,netout;
    ComPtr<ID3D12Resource> temp;
};
struct OutputSlot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> prepare,recover;
    ComPtr<ID3D12Resource> output;
    std::array<ComPtr<ID3D12Resource>,3> inputs,depth_alias;
    bool in_flight=false;
    uint64_t serial=0,frame_id=0;
    bool temporal=false;
    bool two_pass=false;
    unsigned engine_slot=0;
    int engine_part=0;
    double network_ms=0;
    uint64_t network_qpc=0;
};
struct Push {
    unsigned sizes[4],bases[4],depth[4],colors[4],motions[4],cat[4],fovea[4],reuse[4],fast[4],look[4],look2[4],look_zone[4],look_col[4],look_clamp[4],style_grade[4];
};
static_assert(sizeof(Push)==240);

D3D12_RESOURCE_DESC buffer_desc(size_t bytes,D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;d.Width=bytes;d.Height=1;
    d.DepthOrArraySize=d.MipLevels=1;d.SampleDesc.Count=1;
    d.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;d.Flags=flags;
    return d;
}
unsigned up(unsigned n,unsigned a){return (n+a-1)/a*a;}
D3D12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE t){
    D3D12_HEAP_PROPERTIES h{};h.Type=t;h.CreationNodeMask=h.VisibleNodeMask=1;return h;
}
void transition(ID3D12GraphicsCommandList* c,ID3D12Resource* p,
                D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after){
    D3D12_RESOURCE_BARRIER b{};
    b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition={p,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,before,after};
    c->ResourceBarrier(1,&b);
}
void uav(ID3D12GraphicsCommandList* c,ID3D12Resource* p){
    D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_UAV;b.UAV.pResource=p;c->ResourceBarrier(1,&b);
}
DXGI_FORMAT srv_format(DXGI_FORMAT f, unsigned port){
    switch(f){
    case DXGI_FORMAT_R32_TYPELESS:case DXGI_FORMAT_D32_FLOAT:return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS:case DXGI_FORMAT_D24_UNORM_S8_UINT:return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R16_TYPELESS:case DXGI_FORMAT_D16_UNORM:return DXGI_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R32G32_TYPELESS:return DXGI_FORMAT_R32G32_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS:return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_UNKNOWN: return port==2?DXGI_FORMAT_R32_FLOAT:DXGI_FORMAT_R32G32_FLOAT;
    default:return f;
    }
}

std::string manifest_sha256(const fs::path& path) {
    std::ifstream in(path,std::ios::binary);
    if(!in)throw std::runtime_error("Cannot read model metadata");
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)),{});
    BCRYPT_ALG_HANDLE algorithm=nullptr;
    if(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)
        throw std::runtime_error("Cannot initialize metadata SHA-256");
    unsigned char digest[32]{};
    const NTSTATUS status=BCryptHash(algorithm,nullptr,0,bytes.data(),ULONG(bytes.size()),digest,sizeof(digest));
    BCryptCloseAlgorithmProvider(algorithm,0);
    if(status<0)throw std::runtime_error("Cannot hash model metadata");
    std::string hex;
    for(auto b:digest){
        hex.push_back("0123456789abcdef"[b>>4]);
        hex.push_back("0123456789abcdef"[b&15]);
    }
    return hex;
}

enum class Pacing { EventShared, EventSlots, Late };
#ifndef NR_PACING_DEFAULT_MODE
#define NR_PACING_DEFAULT_MODE 1
#endif
#ifndef NR_PACING_DEFAULT_ORDINAL
#define NR_PACING_DEFAULT_ORDINAL -1
#endif
static_assert(NR_PACING_DEFAULT_MODE>=0&&NR_PACING_DEFAULT_MODE<=2);

Pacing select_pacing() {
    const auto* value=std::getenv("NR_V08_PACING");
    if(!value)return Pacing(NR_PACING_DEFAULT_MODE);
    if(std::strcmp(value,"late")==0)return Pacing::Late;
    if(std::strcmp(value,"event-shared")==0)return Pacing::EventShared;
    if(std::strcmp(value,"event-slots")==0)return Pacing::EventSlots;
    throw std::runtime_error("Unknown NR_V08_PACING value");
}

int select_ordinal() {
    const auto* value=std::getenv("NR_V08_ZE_ORDINAL");
    if(!value)return NR_PACING_DEFAULT_ORDINAL;
    char* end=nullptr;
    const auto ordinal=std::strtol(value,&end,10);
    if(end==value||*end||ordinal<0||ordinal>INT_MAX)
        throw std::runtime_error("Invalid NR_V08_ZE_ORDINAL");
    return int(ordinal);
}

std::filesystem::path find_optiscaler_ini(const std::string& manifest_dir) {
    try{
        std::filesystem::path p=std::filesystem::u8path(manifest_dir);
        if(!p.has_filename()&&p.has_parent_path())p=p.parent_path();
        std::filesystem::path walk=p;
        for(int i=0;i<6&&walk.has_parent_path();++i){
            const auto candidate=walk/"OptiScaler.ini";
            std::error_code ec;
            if(std::filesystem::exists(candidate,ec)&&!ec){
                auto resolved=std::filesystem::canonical(candidate,ec);
                return (!ec&&!resolved.empty()) ? resolved : candidate;
            }
            walk=walk.parent_path();
        }
        for(int i=0;i<3&&p.has_parent_path();++i)p=p.parent_path();
        return p/"OptiScaler.ini";
    }catch(...){}
    return {};
}

bool read_ini_stamp(const std::filesystem::path& path, uint64_t& mtime, uint64_t& fsize) {
    if(path.empty()) return false;
    HANDLE h=CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                         FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if(h!=INVALID_HANDLE_VALUE){
        BY_HANDLE_FILE_INFORMATION info{};
        const BOOL ok=GetFileInformationByHandle(h,&info);
        CloseHandle(h);
        if(ok){
            mtime=(uint64_t(info.ftLastWriteTime.dwHighDateTime)<<32)|info.ftLastWriteTime.dwLowDateTime;
            fsize=(uint64_t(info.nFileSizeHigh)<<32)|info.nFileSizeLow;
            return true;
        }
    }
    WIN32_FILE_ATTRIBUTE_DATA st{};
    if(!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&st)) return false;
    mtime=(uint64_t(st.ftLastWriteTime.dwHighDateTime)<<32)|st.ftLastWriteTime.dwLowDateTime;
    fsize=(uint64_t(st.nFileSizeHigh)<<32)|st.nFileSizeLow;
    return true;
}

bool is_ini_auto(const char* s) {
    return !s || !*s || std::strncmp(s, "auto", 4) == 0;
}

int parse_flag_str(const char* s,int def_val=0) {
    if(is_ini_auto(s)) return def_val;
    char* end=nullptr;
    const long v=std::strtol(s,&end,10);
    if(end!=s && (!*end || *end=='#' || *end==';')) return v!=0 ? 1 : 0;
    std::string lo;
    for(const char* q=s;*q&&lo.size()<8;++q) lo.push_back((char)std::tolower((unsigned char)*q));
    if(lo.rfind("true",0)==0 || lo.rfind("on",0)==0 || lo.rfind("yes",0)==0) return 1;
    if(lo.rfind("false",0)==0 || lo.rfind("off",0)==0 || lo.rfind("no",0)==0) return 0;
    return def_val;
}

int parse_int_str(const char* s,int def_val,int min_v,int max_v) {
    if(is_ini_auto(s)) return def_val;
    char* end=nullptr;
    const long v=std::strtol(s,&end,10);
    if(end==s) return def_val;
    return std::clamp(int(v),min_v,max_v);
}

float parse_float_str(const char* s,float def_val) {
    if(is_ini_auto(s)) return def_val;
    char* end=nullptr;
    const float v=std::strtof(s,&end);
    if(end==s || !std::isfinite(v)) return def_val;
    return v;
}

int select_ini_or_env_int(const std::string& manifest_dir,const char* env_name,const char* ini_key,int def_val,int min_v,int max_v) {
    const auto* value=std::getenv(env_name);
    if(value&&*value) return parse_int_str(value,def_val,min_v,max_v);
    if(!ini_key || !*ini_key) return def_val;
    try{
        std::ifstream in(find_optiscaler_ini(manifest_dir));
        std::string line;
        const std::string key=ini_key;
        while(in&&std::getline(in,line)){
            std::string low;low.reserve(line.size());
            for(char ch:line)if(ch!=' '&&ch!='\t'&&ch!='\r')low.push_back((char)std::tolower((unsigned char)ch));
            if(low.rfind(key,0)==0) return parse_int_str(low.c_str()+key.size(),def_val,min_v,max_v);
        }
    }catch(...){}
    return def_val;
}

int select_foveated(const std::string& manifest_dir) {
    return select_ini_or_env_int(manifest_dir,"NR_V08_FOVEATED","intelfoveated=",0,0,2);
}

int select_ini_or_env_flag(const std::string& manifest_dir,const char* env_name,const char* ini_key,int def_val=0) {
    const auto* value=std::getenv(env_name);
    if(value&&*value) return parse_flag_str(value,def_val);
    if(!ini_key || !*ini_key) return def_val;
    try{
        std::ifstream in(find_optiscaler_ini(manifest_dir));
        std::string line;
        const std::string key=ini_key;
        while(in&&std::getline(in,line)){
            std::string low;low.reserve(line.size());
            for(char ch:line)if(ch!=' '&&ch!='\t'&&ch!='\r')low.push_back((char)std::tolower((unsigned char)ch));
            if(low.rfind(key,0)==0) return parse_flag_str(low.c_str()+key.size(),def_val);
        }
    }catch(...){}
    return def_val;
}

float select_ini_or_env_float(const std::string& manifest_dir,const char* env_name,const char* ini_key,float def_val=0.f) {
    const auto* value=std::getenv(env_name);
    if(value&&*value) return parse_float_str(value,def_val);
    if(!ini_key || !*ini_key) return def_val;
    try{
        std::ifstream in(find_optiscaler_ini(manifest_dir));
        std::string line;
        const std::string key=ini_key;
        while(in&&std::getline(in,line)){
            std::string low;low.reserve(line.size());
            for(char ch:line)if(ch!=' '&&ch!='\t'&&ch!='\r')low.push_back((char)std::tolower((unsigned char)ch));
            if(low.rfind(key,0)==0) return parse_float_str(low.c_str()+key.size(),def_val);
        }
    }catch(...){}
    return def_val;
}

float fast_passes_gain(float passes) {
    const float n=std::clamp(passes,1.f,8.f);
    if(n>4.f) return 2.94f+0.58f*(n-4.f);
    const unsigned seg=std::min(unsigned(n),3u)-1u;
    const float kt[]={1.f,1.77f,2.36f,2.94f};
    const float part=n-float(seg+1u);
    return kt[seg]+part*(kt[seg+1]-kt[seg]);
}

float fast_passes_fb_w(float passes) {
    const float n=std::clamp(passes,1.f,8.f);
    if(n>4.f) return std::min(0.8f,1.f-1.f/n);
    const unsigned seg=std::min(unsigned(n),3u)-1u;
    const float wt[]={0.f,0.5f,0.67f,0.75f};
    const float part=n-float(seg+1u);
    return wt[seg]+part*(wt[seg+1]-wt[seg]);
}

struct QueueClock {
    uint64_t gpu=0,cpu=0,freq=0;
    void read(ID3D12CommandQueue& queue){
        check(queue.GetTimestampFrequency(&freq),"Get D3D12 timestamp frequency");
        check(queue.GetClockCalibration(&gpu,&cpu),"Calibrate D3D12 queue clock");
    }
    double ms(uint64_t stamp,uint64_t cpu_hz) const {
        return 1000.0*(double(cpu)/cpu_hz+(double(stamp)-double(gpu))/freq);
    }
};

struct Ctx {
    ComPtr<ID3D12Device> d3d;
    ComPtr<ID3D12CommandQueue> queue,recover_queue;
    NRB_RegisterFn host=nullptr;
    std::string manifest,status,manifest_hash,runtime_hash;
    std::unique_ptr<AsyncStatusWriter> writer;
    std::unique_ptr<Engine,decltype(&engine_close)> engine{nullptr,engine_close};
    ComPtr<ID3D12RootSignature> root;
    std::array<ComPtr<ID3D12PipelineState>,14> psos;
    ComPtr<ID3D12DescriptorHeap> views;
    ComPtr<ID3D12Fence> prepared,network_done,output_ready;
    Handle prepared_event,prepared_nt,network_done_nt;
    bool gpu_sync=false;
    std::vector<FrameBuffers> data;
    std::array<ComPtr<ID3D12Resource>,2> reuse_edit_tex,reuse_depth_tex;
    ComPtr<ID3D12Resource> fast_fine_tex,fast_d0_tex,fast_t0_tex,fast_d1_tex,fast_t1_tex;
    std::array<ComPtr<ID3D12Resource>,2> fast_g0_tex,fast_g1_tex,fast_hist_tex;
    ComPtr<ID3D12Resource> table,table_upload,ticks;
    size_t table_bytes=0;
    bool table_uploaded=false;
    ComPtr<ID3D12QueryHeap> queries;
    std::vector<OutputSlot> slots;
    struct Work {
        unsigned slot;
        unsigned engine_slot;
        int part;
        bool two_pass;
        uint64_t value;
        EngineFrame frame;
        EngineFrame frame2;
    };
    std::array<Work,8> work{};
    unsigned work_read=0,work_write=0,work_count=0;
    std::mutex work_mutex;
    std::condition_variable work_cv;
    std::thread worker;
    std::atomic<bool> worker_failed=false;
    bool stopping=false;
    Pacing mode=Pacing::Late;
    int ordinal=-1;
    int opt_level=0;
    int foveated=1;
    int colour_limit=0;
    int hud_fix=0;
    int hdr_protect=0;
    int bilateral_recover=0;
    int frame_reuse=0;
    int vit_reuse=0;
    int vit_phase=0;
    int multi_pass=0; // v5.1.0: 0=Off(1-Pass), 1=Same-Frame Residual (adapter), 2=True Synchronous Same-Frame 2-Pass
    int lite_mode=0;  // v5.1.0: 0=Off, 4=Center 1:1 Focus ROI (legacy 1..3/5 still supported if set in INI)
    int oled_mode=0;  // v5.1.0: removed (always 0)
    float env_gi=1.00f;
    float env_tex=1.00f;
    float char_light=1.00f;
    float char_skin=1.00f;
    bool use_roi=false;
    unsigned roi_x=0, roi_y=0;
    float pass2_skin=0.85f;
    float pass2_strength=0.75f;
    bool p2_history_ready=false;
    float style_exposure=0.f;
    float style_contrast=0.f;
    float style_saturation=0.f;
    float black_restore=0.f;
    float cas_strength=0.f;
    int skin_protect_4d=0;
    float skin_detail=0.80f;
    float skin_color=0.90f;
    float env_detail=1.00f;
    float env_color=1.00f;
    int show_skin_mask=0;
    int compare_split_on=0;
    float compare_split=0.50f;
    float fast_passes=0.f;
    int fast_passes_method=0;
    int fast_passes_halo_limit=1;
    float fast_passes_fine=1.f;
    float look_tone=1.f;
    float look_detail=1.f;
    float look_skin_soften=0.f;
    float look_halo_bright=0.f;
    float look_detail_stability=0.f;
    float look_strength=1.f;
    float look_shadows=1.f;
    float look_midtones=1.f;
    float look_highlights=1.f;
    float look_brighten=1.f;
    float look_darken=1.f;
    float look_colour=1.f;
    float look_hue=1.f;
    float look_max_brighten=0.f;
    float look_max_darken=0.f;
    float look_max_colour=0.f;
    int look_detail_radius=0;
    unsigned fast_hist_idx=0, fast_fb_idx=0;
    bool fast_hist_valid=false, fast_fb_valid=false;
    float img_noise=1.f;
    int noise_every_frame=1;
    float history_strength=1.f;
    int depth_neighborhood=0;
    std::filesystem::path ini_path;
    uint64_t ini_mtime=0, ini_size=0, ini_checked_ms=0;
    bool ini_reconfig=false;
    int reuse_phase=0;
    int reuse_net_gap=1;
    unsigned reuse_anchor_slot=0;
    unsigned reuse_edit_idx=0;
    int io16=1;
    bool use_fovea=false;
    QueueClock prepare_clock,recover_clock;
    uint64_t cpu_hz=0;
    NRGeometry geom{};
    DXGI_FORMAT output_format=DXGI_FORMAT_R32G32B32A32_FLOAT;
    Push push{};
    UINT step=0,next_slot=0;
    uint64_t frame_serial=0,last_frame=0,epoch=0,processed=0,bypassed=0,ring_full=0,timeouts=0;
    uint32_t fps_status=NRB_OK;
    uint32_t input_formats[3]{},input_widths[3]{},input_heights[3]{};
    bool history=false,used_history=false,reset_requested=false,configured=false,faulted=false;
    bool log_gpu=GetEnvironmentVariableW(L"NR_V08_GPU_TIMES",nullptr,0)>0;
    double frame_ms=0,avg_ms=0,gpu_prepare=0,gpu_network=0,gpu_recover=0,gpu_chain=0;
    std::string failure;
    unsigned slot_count=3;

    ~Ctx(){ stop_worker();engine.reset(); }

    FrameBuffers& buffers(unsigned slot){return data[mode==Pacing::EventShared ? 0 : slot];}

    float effective_fast_passes() const {
        return 0.f;
    }

    bool is_hybrid_active() const {
        return false;
    }

    bool is_fast_active() const {
        return false;
    }

    bool is_two_pass_active() const {
        return (!frame_reuse) && (mode!=Pacing::Late) && (multi_pass==2);
    }

    int effective_vit_reuse() const {
        if(vit_reuse>0) return vit_reuse;
        if(lite_mode==5) return 6; // Zero-ViT Pure Local (0-frame lag)
        return 0; // v5.0.2: Every-frame full INT4 ViT on Lite modes 1..4 => 0-frame camera-turn lag!
    }

    bool is_lite_split_active() const {
        return (std::fabs(env_gi-1.f)>1e-3f || std::fabs(env_tex-1.f)>1e-3f ||
                std::fabs(char_light-1.f)>1e-3f || std::fabs(char_skin-1.f)>1e-3f);
    }

    void sync_push_flags() {
        const bool eff_bi=(bilateral_recover!=0) || (lite_mode==1 || lite_mode==2 || lite_mode==3 || lite_mode==5);
        const unsigned post_flags=(io16?1u:0u)|(hud_fix?2u:0u)|(hdr_protect?4u:0u)|(eff_bi?8u:0u);
        const unsigned eg_6=unsigned(std::lround(std::clamp(env_gi,0.f,1.5f)*42.f))&63u;
        const unsigned et_6=unsigned(std::lround(std::clamp(env_tex,0.f,1.5f)*42.f))&63u;
        const unsigned cl_6=unsigned(std::lround(std::clamp(char_light,0.f,1.5f)*42.f))&63u;
        const unsigned cs_6=unsigned(std::lround(std::clamp(char_skin,0.f,1.5f)*42.f))&63u;
        const unsigned sd_7=unsigned(std::lround(std::clamp(skin_detail,0.f,1.5f)*84.f))&127u;
        const unsigned sc_7=unsigned(std::lround(std::clamp(skin_color,0.f,1.5f)*84.f))&127u;
        const unsigned ed_7=unsigned(std::lround(std::clamp(env_detail,0.f,1.5f)*84.f))&127u;
        const unsigned ec_7=unsigned(std::lround(std::clamp(env_color,0.f,1.5f)*84.f))&127u;
        const bool skin4d_on=(skin_protect_4d!=0)&&
            (std::fabs(skin_detail-1.f)>1e-3f||std::fabs(skin_color-1.f)>1e-3f||
             std::fabs(env_detail-1.f)>1e-3f||std::fabs(env_color-1.f)>1e-3f);
        push.fovea[2]=unsigned(colour_limit?1u:0u)
            |(sd_7<<1u)|(sc_7<<8u)|(ed_7<<15u)|(ec_7<<22u)
            |(skin4d_on?(1u<<29u):0u)
            |(show_skin_mask?(1u<<30u):0u)
            |(compare_split_on?(1u<<31u):0u);
        push.fovea[3]=post_flags|(eg_6<<8u)|(et_6<<14u)|(cl_6<<20u)|(cs_6<<26u);
        const float efp=effective_fast_passes();
        const float fk=efp>1.0f ? fast_passes_gain(efp) : 1.0f;
        const float ffw=std::clamp(fast_passes_fine,0.0f,1.5f);
        const float fb_w=efp>1.0f ? fast_passes_fb_w(efp) : 0.f;
        const float pn=efp>1.0f ? std::clamp(efp,1.f,8.f) : 1.f;
        std::memcpy(&push.fast[0],&fk,4);
        std::memcpy(&push.fast[1],&ffw,4);
        push.fast[2]=fast_passes_halo_limit?1u:0u;
        const float lt=std::clamp(look_tone,0.f,2.f);
        const float ld=std::clamp(look_detail,0.f,2.f);
        const float ls=std::clamp(look_skin_soften,0.f,1.f);
        const float lh=std::clamp(look_halo_bright,0.f,1.f);
        const float lds=std::clamp(look_detail_stability,0.f,0.95f);
        const float lst=std::clamp(look_strength,0.f,2.f);
        const float lsh=std::clamp(look_shadows,0.f,2.f);
        const float lmi=std::clamp(look_midtones,0.f,2.f);
        const float lhi=std::clamp(look_highlights,0.f,2.f);
        const float lbr=std::clamp(look_brighten,0.f,2.f);
        const float ldk=std::clamp(look_darken,0.f,2.f);
        const float lco=std::clamp(look_colour,0.f,2.f);
        const float lhu=std::clamp(look_hue,0.f,2.f);
        std::memcpy(&push.look[0],&lt,4);
        std::memcpy(&push.look[1],&ld,4);
        std::memcpy(&push.look[2],&ls,4);
        std::memcpy(&push.look[3],&lh,4);
        std::memcpy(&push.look2[0],&lds,4);
        std::memcpy(&push.look2[2],&fb_w,4);
        std::memcpy(&push.look2[3],&pn,4);
        std::memcpy(&push.look_zone[0],&lst,4);
        std::memcpy(&push.look_zone[1],&lsh,4);
        std::memcpy(&push.look_zone[2],&lmi,4);
        std::memcpy(&push.look_zone[3],&lhi,4);
        std::memcpy(&push.look_col[0],&lbr,4);
        std::memcpy(&push.look_col[1],&ldk,4);
        std::memcpy(&push.look_col[2],&lco,4);
        std::memcpy(&push.look_col[3],&lhu,4);
        const float lmb=std::clamp(look_max_brighten,0.f,1.f);
        const float lmd=std::clamp(look_max_darken,0.f,1.f);
        const float lmc=std::clamp(look_max_colour,0.f,0.5f);
        std::memcpy(&push.look_clamp[0],&lmb,4);
        std::memcpy(&push.look_clamp[1],&lmd,4);
        std::memcpy(&push.look_clamp[2],&lmc,4);
        const unsigned dr=(look_detail_radius==2)?2u:((look_detail_radius==6)?6u:((look_detail_radius==4)?4u:0u));
        const unsigned br_b=unsigned(std::lround(std::clamp(black_restore,0.f,1.f)*255.f))&255u;
        const unsigned cas_b=unsigned(std::lround(std::clamp(cas_strength,0.f,1.f)*255.f))&255u;
        push.look_clamp[3]=dr|(br_b<<8)|(cas_b<<16)|(1u<<24)
            |((unsigned(oled_mode)&3u)<<25u)
            |(is_lite_split_active()?(1u<<27u):0u)
            |(use_roi?(1u<<28u):0u);
    }

    void load_settings(bool initial) {
        const int n_opt=select_ini_or_env_int(manifest,"NR_V08_REFIT","inteloptlevel=",0,0,3);
        const int n_fov=select_foveated(manifest);
        const int n_col=select_ini_or_env_flag(manifest,"NR_V08_COLOUR_LIMIT","intelcolourlimit=",0);
        const int n_hud=select_ini_or_env_flag(manifest,"NR_V08_HUD_FIX","intelhudfix=",0);
        const int n_hdr=select_ini_or_env_flag(manifest,"NR_V08_HDR_PROTECT","intelhdrprotect=",0);
        const int n_bi=select_ini_or_env_flag(manifest,"NR_V08_BILATERAL_RECOVER","intelbilateralrecover=",0);
        const int n_ru=select_ini_or_env_flag(manifest,"NR_V08_FRAME_REUSE","intelframereuse=",0);
        const int n_vr=select_ini_or_env_int(manifest,"NR_V08_VIT_REUSE","intelvitreuse=",0,0,6);
        const int n_mp=select_ini_or_env_int(manifest,"NR_V08_MULTI_PASS","intelmultipass=",0,0,3);
        const int n_lm=select_ini_or_env_int(manifest,"NR_V08_LITE_MODE","intellitemode=",0,0,5);
        const int n_om=0; // v5.1.0: OLED mode removed
        const float n_egi=std::clamp(select_ini_or_env_float(manifest,"NR_V08_ENV_GI","intelenvgi=",1.00f),0.f,1.5f);
        const float n_etx=std::clamp(select_ini_or_env_float(manifest,"NR_V08_ENV_TEX","intelenvtex=",1.00f),0.f,1.5f);
        const float n_clt=std::clamp(select_ini_or_env_float(manifest,"NR_V08_CHAR_LIGHT","intelcharlight=",1.00f),0.f,1.5f);
        const float n_csk=std::clamp(select_ini_or_env_float(manifest,"NR_V08_CHAR_SKIN","intelcharskin=",1.00f),0.f,1.5f);
        const float n_p2s=std::clamp(select_ini_or_env_float(manifest,"NR_V08_PASS2_SKIN","intelpass2skin=",0.85f),0.f,1.5f);
        const float n_p2str=std::clamp(select_ini_or_env_float(manifest,"NR_V08_PASS2_STRENGTH","intelpass2strength=",0.75f),0.15f,1.00f);
        const float n_se=std::clamp(select_ini_or_env_float(manifest,"NR_V08_STYLE_EXPOSURE","",0.f),-0.5f,0.5f);
        const float n_sc=std::clamp(select_ini_or_env_float(manifest,"NR_V08_STYLE_CONTRAST","",0.f),-0.5f,0.5f);
        const float n_ss=std::clamp(select_ini_or_env_float(manifest,"NR_V08_STYLE_SATURATION","",0.f),-0.5f,0.5f);
        const float n_br=std::clamp(select_ini_or_env_float(manifest,"NR_V08_BLACK_RESTORE","intelblackrestore=",0.f),0.f,1.f);
        const float n_cas=std::clamp(select_ini_or_env_float(manifest,"NR_V08_CAS_STRENGTH","intelcasstrength=",0.f),0.f,1.f);
        const int n_s4d=select_ini_or_env_flag(manifest,"NR_V08_SKIN_4D","intelskinprotect4d=",0);
        const float n_sd=std::clamp(select_ini_or_env_float(manifest,"NR_V08_SKIN_DETAIL","intelskindetail=",0.80f),0.f,1.5f);
        const float n_skc=std::clamp(select_ini_or_env_float(manifest,"NR_V08_SKIN_COLOR","intelskincolor=",0.90f),0.f,1.5f);
        const float n_ed=std::clamp(select_ini_or_env_float(manifest,"NR_V08_ENV_DETAIL","intelenvdetail=",1.00f),0.f,1.5f);
        const float n_ec=std::clamp(select_ini_or_env_float(manifest,"NR_V08_ENV_COLOR","intelenvcolor=",1.00f),0.f,1.5f);
        const int n_ssm=select_ini_or_env_flag(manifest,"NR_V08_SHOW_SKIN_MASK","",0);
        const int n_cso=select_ini_or_env_flag(manifest,"NR_V08_COMPARE_SPLIT_ON","",0);
        const float n_csp=std::clamp(select_ini_or_env_float(manifest,"NR_V08_COMPARE_SPLIT","",0.50f),0.f,1.f);
        const float n_fp=select_ini_or_env_float(manifest,"NR_V08_FAST_PASSES","intelfastpasses=",0.f);
        const int n_fm=select_ini_or_env_int(manifest,"NR_V08_FAST_PASSES_METHOD","intelfastpassesmethod=",0,0,1);
        const int n_fh=select_ini_or_env_flag(manifest,"NR_V08_FAST_PASSES_HALO_LIMIT","intelfastpasseshalolimit=",1);
        const float n_ff=select_ini_or_env_float(manifest,"NR_V08_FAST_PASSES_FINE","intelfastpassesfine=",1.f);
        const float n_lt=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_TONE","intellooktone=",1.f),0.f,2.f);
        const float n_ld=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_DETAIL","intellookdetail=",1.f),0.f,2.f);
        const float n_ls=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_SKIN_SOFTEN","intellookskinsoften=",0.f),0.f,1.f);
        const float n_lh=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_HALO_BRIGHT","intellookhalobright=",0.f),0.f,1.f);
        const float n_lds=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_DETAIL_STABILITY","intellookdetailstability=",0.f),0.f,0.95f);
        const float n_lst=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_STRENGTH","intellookstrength=",1.f),0.f,2.f);
        const float n_lsh=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_SHADOWS","intellookshadows=",1.f),0.f,2.f);
        const float n_lmi=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_MIDTONES","intellookmidtones=",1.f),0.f,2.f);
        const float n_lhi=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_HIGHLIGHTS","intellookhighlights=",1.f),0.f,2.f);
        const float n_lbr=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_BRIGHTEN","intellookbrighten=",1.f),0.f,2.f);
        const float n_ldk=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_DARKEN","intellookdarken=",1.f),0.f,2.f);
        const float n_lco=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_COLOUR","intellookcolour=",1.f),0.f,2.f);
        const float n_lhu=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_HUE","intellookhue=",1.f),0.f,2.f);
        const float n_lmb=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_MAX_BRIGHTEN","intellookmaxbrighten=",0.f),0.f,1.f);
        const float n_lmd=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_MAX_DARKEN","intellookmaxdarken=",0.f),0.f,1.f);
        const float n_lmc=std::clamp(select_ini_or_env_float(manifest,"NR_V08_LOOK_MAX_COLOUR","intellookmaxcolour=",0.f),0.f,0.5f);
        const int n_ldr=select_ini_or_env_int(manifest,"NR_V08_LOOK_DETAIL_RADIUS","intellookdetailradius=",0,0,6);
        const float n_ns=std::clamp(select_ini_or_env_float(manifest,"NR_V08_NOISE","intelnoisestrength=",1.f),0.f,1.f);
        const int n_nef=select_ini_or_env_flag(manifest,"NR_V08_NOISE_EVERY_FRAME","intelnoiseeveryframe=",1);
        const float n_hs=std::clamp(select_ini_or_env_float(manifest,"NR_V08_HISTORY_STRENGTH","intelhistorystrength=",1.f),0.f,1.f);
        const int n_dn=select_ini_or_env_flag(manifest,"NR_V08_DEPTH_NEIGHBORHOOD","inteldepthneighborhood=",0);
        const bool was_fast=is_fast_active();
        const bool now_fast=false;
        if(!initial){
            const bool vr_reconfig=(n_vr!=vit_reuse)||(n_lm!=lite_mode);
            const bool need_reconfig=(n_opt!=opt_level)||(n_fov!=foveated)||(n_ru!=frame_reuse)||vr_reconfig||(now_fast!=was_fast);
            const bool any_change=need_reconfig||(n_col!=colour_limit)||(n_hud!=hud_fix)||(n_hdr!=hdr_protect)||
                (n_bi!=bilateral_recover)||(n_vr!=vit_reuse)||(n_mp!=multi_pass)||(n_p2s!=pass2_skin)||(n_p2str!=pass2_strength)||
                (n_lm!=lite_mode)||(n_om!=oled_mode)||(n_egi!=env_gi)||(n_etx!=env_tex)||(n_clt!=char_light)||(n_csk!=char_skin)||
                (n_se!=style_exposure)||(n_sc!=style_contrast)||(n_ss!=style_saturation)||(n_br!=black_restore)||(n_cas!=cas_strength)||
                (n_s4d!=skin_protect_4d)||(n_sd!=skin_detail)||(n_skc!=skin_color)||(n_ed!=env_detail)||(n_ec!=env_color)||
                (n_ssm!=show_skin_mask)||(n_cso!=compare_split_on)||(n_csp!=compare_split)||
                (n_fp!=fast_passes)||(n_fm!=fast_passes_method)||(n_fh!=fast_passes_halo_limit)||(n_ff!=fast_passes_fine)||
                (n_lt!=look_tone)||(n_ld!=look_detail)||(n_ls!=look_skin_soften)||(n_lh!=look_halo_bright)||(n_lds!=look_detail_stability)||
                (n_lst!=look_strength)||(n_lsh!=look_shadows)||(n_lmi!=look_midtones)||(n_lhi!=look_highlights)||
                (n_lbr!=look_brighten)||(n_ldk!=look_darken)||(n_lco!=look_colour)||(n_lhu!=look_hue)||
                (n_lmb!=look_max_brighten)||(n_lmd!=look_max_darken)||(n_lmc!=look_max_colour)||(n_ldr!=look_detail_radius)||
                (n_ns!=img_noise)||(n_nef!=noise_every_frame)||(n_hs!=history_strength)||(n_dn!=depth_neighborhood);
            if(!any_change) return;
            if(need_reconfig) ini_reconfig=true;
            std::fprintf(stderr,"[nrvk-l0] live-reload opt=%d bi=%d reuse=%d vit_reuse=%d multi_pass=%d(fp=%.2f,p2skin=%.2f) skin4d=%d reconfig=%d\n",
                         n_opt,n_bi,n_ru,n_vr,n_mp,n_fp,n_p2s,n_s4d,int(need_reconfig));
        }
        if(n_lds<=0.f || (n_lds>0.f && look_detail_stability<=0.f)) fast_hist_valid=false;
        if(n_mp!=multi_pass || n_mp!=2) p2_history_ready=false;
        if(n_vr!=vit_reuse || n_lm!=lite_mode) vit_phase=0;
        opt_level=n_opt;foveated=n_fov;colour_limit=n_col;hud_fix=n_hud;hdr_protect=n_hdr;
        bilateral_recover=n_bi;frame_reuse=n_ru;vit_reuse=n_vr;
        multi_pass=n_mp;pass2_skin=n_p2s;pass2_strength=n_p2str;
        lite_mode=n_lm;oled_mode=0;env_gi=n_egi;env_tex=n_etx;char_light=n_clt;char_skin=n_csk;
        style_exposure=n_se;style_contrast=n_sc;style_saturation=n_ss;
        black_restore=n_br;cas_strength=n_cas;
        skin_protect_4d=n_s4d;skin_detail=n_sd;skin_color=n_skc;env_detail=n_ed;env_color=n_ec;
        show_skin_mask=n_ssm;compare_split_on=n_cso;compare_split=n_csp;
        fast_passes=n_fp;fast_passes_method=n_fm;fast_passes_halo_limit=n_fh;fast_passes_fine=n_ff;
        look_tone=n_lt;look_detail=n_ld;look_skin_soften=n_ls;look_halo_bright=n_lh;look_detail_stability=n_lds;
        look_strength=n_lst;look_shadows=n_lsh;look_midtones=n_lmi;look_highlights=n_lhi;
        look_brighten=n_lbr;look_darken=n_ldk;look_colour=n_lco;look_hue=n_lhu;
        look_max_brighten=n_lmb;look_max_darken=n_lmd;look_max_colour=n_lmc;look_detail_radius=n_ldr;
        img_noise=n_ns;noise_every_frame=n_nef;history_strength=n_hs;depth_neighborhood=n_dn;
        if(configured) sync_push_flags();
    }

    void poll_ini() {
        if(ini_path.empty()) return;
        const uint64_t now=GetTickCount64();
        if(now-ini_checked_ms<100) return;
        ini_checked_ms=now;
        uint64_t mt=0, sz=0;
        if(!read_ini_stamp(ini_path,mt,sz) || sz==0) return;
        if(mt==ini_mtime && sz==ini_size) return;
        ini_mtime=mt;
        ini_size=sz;
        load_settings(false);
    }

    void stop_worker() {
        {
            std::lock_guard<std::mutex> lock(work_mutex);
            stopping=true;
        }
        work_cv.notify_one();
        if(worker.joinable())worker.join();
    }

    void run_worker() noexcept {
        if(!SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_HIGHEST))
            std::fprintf(stderr,"PACING_WORKER_PRIORITY win32_error=%lu\n",GetLastError());
        for(;;){
            Work job{};
            {
                std::unique_lock<std::mutex> lock(work_mutex);
                work_cv.wait(lock,[&]{return stopping||work_count;});
                if(!work_count)return;
                job=work[work_read];
                work_read=(work_read+1)%unsigned(work.size());
                --work_count;
            }
            try {
                auto completed=prepared->GetCompletedValue();
                if(completed==UINT64_MAX)throw std::runtime_error("Prepare device removed");
                if(completed<job.value){
                    check(prepared->SetEventOnCompletion(job.value,prepared_event.value),"Arm prepare event");
                    if(WaitForSingleObject(prepared_event.value,10000)!=WAIT_OBJECT_0)
                        throw std::runtime_error("Prepare fence timeout");
                    completed=prepared->GetCompletedValue();
                    if(completed==UINT64_MAX||completed<job.value)
                        throw std::runtime_error("Prepare fence did not complete");
                }
                const double network=job.two_pass
                    ? engine_execute_2pass(*engine,job.frame,job.frame2)
                    : (job.part
                        ? engine_execute_part(*engine,job.frame,job.engine_slot,job.part)
                        : engine_execute(*engine,job.frame));
                LARGE_INTEGER begin{},end{};
                QueryPerformanceCounter(&begin);
                {
                    std::lock_guard<std::mutex> lock(work_mutex);
                    slots[job.slot].network_ms=network;
                    slots[job.slot].network_qpc=uint64_t(begin.QuadPart);
                }
                if(mode==Pacing::Late){
                    ID3D12CommandList* lists[]{slots[job.slot].recover.Get()};
                    recover_queue->ExecuteCommandLists(1,lists);
                    check(recover_queue->Signal(output_ready.Get(),job.value),"Signal late recover");
                }else{
                    QueryPerformanceCounter(&begin);
                    check(network_done->Signal(job.value),"CPU signal network completion");
                    QueryPerformanceCounter(&end);
                    if(log_gpu)std::fprintf(stderr,"PACING_CPU_SIGNAL value=%llu cpu_signal_us=%.3f\n",
                                             job.value,double(end.QuadPart-begin.QuadPart)*1000000.0/cpu_hz);
                }
            }catch(const std::exception& e){
                worker_failed.store(true,std::memory_order_release);
                std::fprintf(stderr,"PACING_WORKER_FAILURE value=%llu error=%s\n",job.value,e.what());
                return;
            }
        }
    }

    ComPtr<ID3D12Resource> buffer(size_t bytes,D3D12_HEAP_TYPE type,
                                  D3D12_RESOURCE_FLAGS flags=D3D12_RESOURCE_FLAG_NONE,
                                  D3D12_HEAP_FLAGS share=D3D12_HEAP_FLAG_NONE,
                                  D3D12_RESOURCE_STATES custom_initial=D3D12_RESOURCE_STATE_COMMON) {
        const auto hp=heap(type);
        const auto desc=buffer_desc(bytes,flags);
        const auto initial=type==D3D12_HEAP_TYPE_UPLOAD?D3D12_RESOURCE_STATE_GENERIC_READ:
            type==D3D12_HEAP_TYPE_READBACK?D3D12_RESOURCE_STATE_COPY_DEST:custom_initial;
        ComPtr<ID3D12Resource> out;
        check(d3d->CreateCommittedResource(&hp,share,&desc,initial,nullptr,IID_PPV_ARGS(&out)),"D3D12 buffer");
        return out;
    }

    Shared shared(size_t bytes) {
        Shared s;
        s.resource=buffer(bytes,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                          D3D12_HEAP_FLAG_SHARED);
        check(d3d->CreateSharedHandle(s.resource.Get(),nullptr,GENERIC_ALL,nullptr,&s.nt.value),"Share D3D12 linear buffer");
        s.ze=engine_import(*engine,s.nt.value,bytes);
        return s;
    }

    void pipelines() {
        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        ranges[0]={D3D12_DESCRIPTOR_RANGE_TYPE_SRV,16,0,0,0};
        ranges[1]={D3D12_DESCRIPTOR_RANGE_TYPE_UAV,16,0,0,0};
        D3D12_ROOT_PARAMETER params[3]{};
        params[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants={0,0,sizeof(Push)/4};
        for(unsigned i=0;i<2;++i){
            params[i+1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[i+1].DescriptorTable={1,&ranges[i]};
        }
        D3D12_ROOT_SIGNATURE_DESC r{3,params,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob> serialized;
        check(D3D12SerializeRootSignature(&r,D3D_ROOT_SIGNATURE_VERSION_1,&serialized,nullptr),"Serialize frame root signature");
        check(d3d->CreateRootSignature(0,serialized->GetBufferPointer(),serialized->GetBufferSize(),IID_PPV_ARGS(&root)),"Create frame root signature");
        const D3D12_SHADER_BYTECODE values[]={{NativePrepare,sizeof(NativePrepare)},{PrepareY,sizeof(PrepareY)},
            {PrepareX,sizeof(PrepareX)},{NativeRecover,sizeof(NativeRecover)},{RecoverFused,sizeof(RecoverFused)},
            {ReuseSeed,sizeof(ReuseSeed)},{ReuseWarp,sizeof(ReuseWarp)},
            {FastPrep,sizeof(FastPrep)},{FastBoxCoef,sizeof(FastBoxCoef)},
            {FastBoxMean,sizeof(FastBoxMean)},{FastApply,sizeof(FastApply)},
            {IlPrep,sizeof(IlPrep)},{IlCommit,sizeof(IlCommit)},{PostFinish,sizeof(PostFinish)}};
        for(unsigned i=0;i<psos.size();++i) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
            d.pRootSignature=root.Get();d.CS=values[i];
            check(d3d->CreateComputePipelineState(&d,IID_PPV_ARGS(&psos[i])),"Create frame shader pipeline");
        }
    }

    void geometry(const NRGeometry& g,ID3D12CommandQueue* target,DXGI_FORMAT format,bool fovea_active,bool roi_active=false,unsigned rx=0,unsigned ry=0) {
        if(configured){
            stop_worker();
            engine_drain(*engine);
            engine.reset();
            slots.clear();data.clear();
            engine.reset(engine_open(d3d->GetAdapterLuid(),manifest.c_str(),ordinal));
            attach_gpu_sync();
        }
        geom=g;queue=target;output_format=format;use_fovea=fovea_active;use_roi=roi_active;roi_x=rx;roi_y=ry;
        recover_queue=target;
        if(mode==Pacing::Late){
            D3D12_COMMAND_QUEUE_DESC desc{D3D12_COMMAND_LIST_TYPE_DIRECT,D3D12_COMMAND_QUEUE_PRIORITY_NORMAL};
            check(d3d->CreateCommandQueue(&desc,IID_PPV_ARGS(recover_queue.ReleaseAndGetAddressOf())),"Create late recover queue");
        }
        prepare_clock.read(*queue.Get());recover_clock.read(*recover_queue.Get());
        LARGE_INTEGER freq{};
        if(!QueryPerformanceFrequency(&freq))throw std::runtime_error("QueryPerformanceFrequency failed");
        cpu_hz=uint64_t(freq.QuadPart);
        history=false;p2_history_ready=false;configured=false;next_slot=0;reuse_phase=0;reuse_net_gap=1;reuse_anchor_slot=0;reuse_edit_idx=0;vit_phase=0;
        reuse_edit_tex={};reuse_depth_tex={};
        fast_fine_tex.Reset();fast_d0_tex.Reset();fast_t0_tex.Reset();fast_d1_tex.Reset();fast_t1_tex.Reset();
        fast_g0_tex={};fast_g1_tex={};fast_hist_tex={};
        fast_hist_idx=0;fast_hist_valid=false;fast_fb_idx=0;fast_fb_valid=false;
        // The shader descriptor heap, allocators and resources belong to this geometry.
        D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                      descriptors*slot_count,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,0};
        check(d3d->CreateDescriptorHeap(&hd,IID_PPV_ARGS(views.ReleaseAndGetAddressOf())),"Create frame views");
        step=d3d->GetDescriptorHandleIncrementSize(hd.Type);
        D3D12_QUERY_HEAP_DESC qd{D3D12_QUERY_HEAP_TYPE_TIMESTAMP,bars_per_slot*slot_count,0};
        check(d3d->CreateQueryHeap(&qd,IID_PPV_ARGS(queries.ReleaseAndGetAddressOf())),"Create frame timestamps");
        ticks=buffer(size_t(slot_count)*bars_per_slot*sizeof(uint64_t),D3D12_HEAP_TYPE_READBACK);
        engine_configure(*engine,g.network.w,g.network.h,g.padded.w,g.padded.h);
        const int eff_vr=effective_vit_reuse();
        if(frame_reuse) engine_enable_split(*engine);
        else if(eff_vr==6) engine_enable_vit_bypass(*engine);
        else if(eff_vr==5) engine_enable_vit_pipe(*engine,4);
        else if(eff_vr==4) engine_enable_vit_pipe(*engine,2);
        else if(eff_vr==3) engine_enable_deep_reuse(*engine);
        else if(eff_vr>0) engine_enable_vit_reuse(*engine);
        if(frame_reuse){
            const auto hp=heap(D3D12_HEAP_TYPE_DEFAULT);
            for(unsigned r=0;r<2;++r){
                auto ed=buffer_desc(1,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                ed.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;ed.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
                ed.Width=g.render.w;ed.Height=g.render.h;ed.Layout=D3D12_TEXTURE_LAYOUT_UNKNOWN;
                check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&ed,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&reuse_edit_tex[r])),"Create reuse edit texture");
                auto dd=ed;dd.Format=DXGI_FORMAT_R32_FLOAT;
                check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&dd,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&reuse_depth_tex[r])),"Create reuse depth texture");
            }
        }
        if(is_fast_active()){
            const auto hp=heap(D3D12_HEAP_TYPE_DEFAULT);
            auto fd=buffer_desc(1,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            fd.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;fd.Format=DXGI_FORMAT_R16G16_FLOAT;
            fd.Width=g.render.w;fd.Height=g.render.h;fd.Layout=D3D12_TEXTURE_LAYOUT_UNKNOWN;
            check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&fd,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&fast_fine_tex)),"Create fast fine texture");
            check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&fd,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&fast_hist_tex[0])),"Create fast hist0 texture");
            check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&fd,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&fast_hist_tex[1])),"Create fast hist1 texture");
            auto qd=fd;qd.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;
            qd.Width=(g.render.w+3u)/4u;qd.Height=(g.render.h+3u)/4u;
            check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&qd,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&fast_d0_tex)),"Create fast d0 texture");
            check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&qd,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&fast_d1_tex)),"Create fast d1 texture");
            check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&qd,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&fast_t0_tex)),"Create fast t0 texture");
            check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&qd,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&fast_t1_tex)),"Create fast t1 texture");
            for(unsigned r=0;r<2;++r){
                check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&qd,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&fast_g0_tex[r])),"Create fast g0 texture");
                check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&qd,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&fast_g1_tex[r])),"Create fast g1 texture");
            }
        }
        const auto n=size_t(up(g.network.w,4))*up(g.network.h,4);
        data.resize(mode==Pacing::EventShared?1:slot_count);
        const size_t io_stride=io16 ? 8u : 16u;
        for(auto& b:data){
            b.color=shared(n*io_stride);b.motion=shared(n*8);b.depth=shared(n*4);b.netout=shared(n*io_stride);
            if(g.render!=g.network)b.temp=buffer(size_t(g.render.w)*g.network.h*24,D3D12_HEAP_TYPE_DEFAULT,
                                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        }
        push={};
        push.sizes[0]=g.network.w;push.sizes[1]=g.network.h;push.sizes[2]=g.render.w;push.sizes[3]=g.render.h;
        push.depth[2]=up(g.network.w,4);
        std::vector<uint32_t> filter;
        if(use_fovea){
            const double centre_frac=(foveated==2)?0.45:0.56;
            const auto axes=[&](unsigned* dst,unsigned a,unsigned b,unsigned c,unsigned d,unsigned type){
                const auto x=nr_filter_axis_foveated(filter,a,b,centre_frac,type);
                const auto y=nr_filter_axis_foveated(filter,c,d,centre_frac,type);
                dst[0]=x.offset;dst[1]=x.taps;dst[2]=y.offset;dst[3]=y.taps;
            };
            axes(push.colors,g.render.h,g.network.h,g.render.w,g.network.w,0);
            axes(push.motions,g.render.h,g.network.h,g.render.w,g.network.w,1);
            axes(push.cat,g.network.w,g.render.w,g.network.h,g.render.h,2);
            push.fovea[0]=nr_fovea_meta_axis(filter,g.render.w,g.network.w,centre_frac);
            push.fovea[1]=nr_fovea_meta_axis(filter,g.render.h,g.network.h,centre_frac);
            const unsigned post_flags=(io16?1u:0u)|(hud_fix?2u:0u)|(hdr_protect?4u:0u)|(bilateral_recover?8u:0u);
            push.fovea[2]=unsigned(colour_limit?1:0);push.fovea[3]=post_flags;
            std::fprintf(stderr,"[nrvk-l0] foveated mode=%d render=%ux%u network=%ux%u centre=%.2f\n",
                         foveated,g.render.w,g.render.h,g.network.w,g.network.h,centre_frac);
        }else{
            const auto axes=[&](unsigned* dst,unsigned a,unsigned b,unsigned c,unsigned d,unsigned type){
                const auto x=nr_filter_axis(filter,a,b,type),y=nr_filter_axis(filter,c,d,type);
                dst[0]=x.offset;dst[1]=x.taps;dst[2]=y.offset;dst[3]=y.taps;
            };
            axes(push.colors,g.render.h,g.network.h,g.render.w,g.network.w,0);
            axes(push.motions,g.render.h,g.network.h,g.render.w,g.network.w,1);
            axes(push.cat,g.network.w,g.render.w,g.network.h,g.render.h,2);
            push.fovea[0]=push.fovea[1]=0;
            const unsigned post_flags=(io16?1u:0u)|(hud_fix?2u:0u)|(hdr_protect?4u:0u)|(bilateral_recover?8u:0u);
            push.fovea[2]=unsigned(colour_limit?1:0);push.fovea[3]=post_flags;
        }
        const float fk=fast_passes>1.0f ? fast_passes_gain(fast_passes) : 1.0f;
        const float ffw=2.0f*std::clamp(fast_passes_fine,0.0f,2.0f);
        std::memcpy(&push.fast[0],&fk,4);
        std::memcpy(&push.fast[1],&ffw,4);
        push.fast[2]=fast_passes_halo_limit?1u:0u;
        const unsigned low_w=(g.render.w+3u)/4u, low_h=(g.render.h+3u)/4u;
        push.fast[3]=(low_w&0xffffu)|((low_h&0xffffu)<<16);
        sync_push_flags();
        std::fprintf(stderr,"[nrvk-l0] io16=%d colour_limit=%d hud_fix=%d hdr_protect=%d bilateral_recover=%d frame_reuse=%d multi_pass=%d(p2skin=%.2f) fast_passes=%.2f(k=%.2f,halo_limit=%d,fine=%.2f)\n",
                     io16,colour_limit,hud_fix,hdr_protect,bilateral_recover,frame_reuse,multi_pass,pass2_skin,fast_passes,fk,fast_passes_halo_limit,fast_passes_fine);
        table_bytes=filter.size()*4;
        table_upload=buffer(table_bytes,D3D12_HEAP_TYPE_UPLOAD);
        table=buffer(table_bytes,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_FLAG_NONE,D3D12_HEAP_FLAG_NONE,
                     D3D12_RESOURCE_STATE_COPY_DEST);
        table_uploaded=false;
        void* map=nullptr;D3D12_RANGE none{0,0};
        check(table_upload->Map(0,&none,&map),"Map filter table");
        std::memcpy(map,filter.data(),table_bytes);table_upload->Unmap(0,nullptr);
        slots.resize(slot_count);
        for(unsigned i=0;i<slot_count;++i){
            auto& slot=slots[i];
            check(d3d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&slot.allocator)),"Create frame allocator");
            for(auto cmd:{std::addressof(slot.prepare),std::addressof(slot.recover)}){
                check(d3d->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,slot.allocator.Get(),nullptr,IID_PPV_ARGS(cmd->GetAddressOf())),"Create frame list");
                check((*cmd)->Close(),"Close initial list");
            }
            auto d=buffer_desc(1,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS|D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS);
            d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;d.Format=output_format;
            d.Width=g.render.w;d.Height=g.render.h;d.Layout=D3D12_TEXTURE_LAYOUT_UNKNOWN;
            const auto hp=heap(D3D12_HEAP_TYPE_DEFAULT);
            check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&d,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&slot.output)),"Create output ring texture");
            write_views(i,filter.size());
        }
        stopping=false;work_read=work_write=work_count=0;
        worker_failed.store(false,std::memory_order_relaxed);
        worker=std::thread([this]{run_worker();});
        configured=true;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE cpu(unsigned i,unsigned slot) const {
        auto h=views->GetCPUDescriptorHandleForHeapStart();h.ptr+=size_t(i*descriptors+slot)*step;return h;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE gpu(unsigned i,unsigned slot) const {
        auto h=views->GetGPUDescriptorHandleForHeapStart();h.ptr+=uint64_t(i*descriptors+slot)*step;return h;
    }

    void bind_slot_buffers(unsigned i,unsigned buf_slot) {
        auto& b=buffers(buf_slot);
        const std::array<ID3D12Resource*,5> resources{b.color.resource.Get(),b.motion.resource.Get(),b.depth.resource.Get(),b.temp.Get(),b.netout.resource.Get()};
        for(unsigned j=0;j<resources.size();++j) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
            u.ViewDimension=D3D12_UAV_DIMENSION_BUFFER;u.Format=DXGI_FORMAT_R32_TYPELESS;
            u.Buffer.NumElements=resources[j]?UINT(resources[j]->GetDesc().Width/4):1;u.Buffer.Flags=D3D12_BUFFER_UAV_FLAG_RAW;
            d3d->CreateUnorderedAccessView(resources[j],nullptr,&u,cpu(i,16+j));
        }
    }

    void bind_reuse_views(unsigned i,unsigned src_idx,unsigned dst_idx) {
        D3D12_SHADER_RESOURCE_VIEW_DESC se{};
        se.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        se.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;se.Texture2D.MipLevels=1;
        se.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
        d3d->CreateShaderResourceView(reuse_edit_tex[src_idx].Get(),&se,cpu(i,4));
        se.Format=DXGI_FORMAT_R32_FLOAT;
        d3d->CreateShaderResourceView(reuse_depth_tex[src_idx].Get(),&se,cpu(i,5));

        D3D12_UNORDERED_ACCESS_VIEW_DESC ue{};
        ue.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
        ue.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
        d3d->CreateUnorderedAccessView(reuse_edit_tex[dst_idx].Get(),nullptr,&ue,cpu(i,22));
        ue.Format=DXGI_FORMAT_R32_FLOAT;
        d3d->CreateUnorderedAccessView(reuse_depth_tex[dst_idx].Get(),nullptr,&ue,cpu(i,23));
    }

    void bind_fast_views(unsigned i,unsigned src_hist=0,unsigned dst_hist=1,unsigned src_fb=0,unsigned dst_fb=1) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sr{};
        sr.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sr.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;sr.Texture2D.MipLevels=1;
        sr.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;
        d3d->CreateShaderResourceView(fast_d0_tex.Get(),&sr,cpu(i,6));
        d3d->CreateShaderResourceView(fast_t0_tex.Get(),&sr,cpu(i,7));
        d3d->CreateShaderResourceView(fast_g0_tex[dst_fb].Get(),&sr,cpu(i,9));
        d3d->CreateShaderResourceView(fast_d1_tex.Get(),&sr,cpu(i,11));
        d3d->CreateShaderResourceView(fast_t1_tex.Get(),&sr,cpu(i,12));
        d3d->CreateShaderResourceView(fast_g1_tex[dst_fb].Get(),&sr,cpu(i,13));
        d3d->CreateShaderResourceView(fast_g0_tex[src_fb].Get(),&sr,cpu(i,14));
        d3d->CreateShaderResourceView(fast_g1_tex[src_fb].Get(),&sr,cpu(i,15));
        sr.Format=DXGI_FORMAT_R16G16_FLOAT;
        d3d->CreateShaderResourceView(fast_fine_tex.Get(),&sr,cpu(i,8));
        d3d->CreateShaderResourceView(fast_hist_tex[src_hist].Get(),&sr,cpu(i,10));

        D3D12_UNORDERED_ACCESS_VIEW_DESC ua{};
        ua.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
        ua.Format=DXGI_FORMAT_R16G16_FLOAT;
        d3d->CreateUnorderedAccessView(fast_fine_tex.Get(),nullptr,&ua,cpu(i,24));
        ua.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;
        d3d->CreateUnorderedAccessView(fast_d0_tex.Get(),nullptr,&ua,cpu(i,25));
        d3d->CreateUnorderedAccessView(fast_t0_tex.Get(),nullptr,&ua,cpu(i,26));
        d3d->CreateUnorderedAccessView(fast_g0_tex[dst_fb].Get(),nullptr,&ua,cpu(i,27));
        ua.Format=DXGI_FORMAT_R16G16_FLOAT;
        d3d->CreateUnorderedAccessView(fast_hist_tex[dst_hist].Get(),nullptr,&ua,cpu(i,28));
        ua.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;
        d3d->CreateUnorderedAccessView(fast_d1_tex.Get(),nullptr,&ua,cpu(i,29));
        d3d->CreateUnorderedAccessView(fast_t1_tex.Get(),nullptr,&ua,cpu(i,30));
        d3d->CreateUnorderedAccessView(fast_g1_tex[dst_fb].Get(),nullptr,&ua,cpu(i,31));
    }

    void write_views(unsigned i,size_t words) {
        D3D12_SHADER_RESOURCE_VIEW_DESC s{};
        s.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;s.Format=DXGI_FORMAT_R32_UINT;
        s.ViewDimension=D3D12_SRV_DIMENSION_BUFFER;s.Buffer.NumElements=UINT(words);
        d3d->CreateShaderResourceView(table.Get(),&s,cpu(i,3));
        bind_slot_buffers(i,i);
        D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
        u.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;u.Format=output_format;
        d3d->CreateUnorderedAccessView(slots[i].output.Get(),nullptr,&u,cpu(i,21));
        bind_reuse_views(i,0,0);
        bind_fast_views(i);
    }

    void bind_inputs(const NRB_Frame& f,unsigned i) {
        auto& slot=slots[i];
        slot.inputs={f.color,f.motion,f.depth};
        const unsigned bases_xy[][2]={{f.color_base_x,f.color_base_y},{f.motion_base_x,f.motion_base_y},{f.depth_base_x,f.depth_base_y}};
        for(unsigned j=0;j<3;++j){
            auto* resource=slot.inputs[j].Get();
            D3D12_SHADER_RESOURCE_VIEW_DESC s{};
            s.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            s.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;s.Texture2D.MipLevels=1;
            if(resource){
                const auto d=resource->GetDesc();
                if(d.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.SampleDesc.Count!=1 || d.DepthOrArraySize!=1 ||
                   uint64_t(bases_xy[j][0])+f.render_width>d.Width || uint64_t(bases_xy[j][1])+f.render_height>d.Height)
                    throw std::runtime_error("Input format or subrect outside texture");
                input_formats[j]=d.Format;input_widths[j]=unsigned(d.Width);input_heights[j]=d.Height;
                s.Format=srv_format(d.Format,j);
                if(j==2 && (d.Format==DXGI_FORMAT_D32_FLOAT || d.Format==DXGI_FORMAT_D24_UNORM_S8_UINT ||
                            d.Format==DXGI_FORMAT_D16_UNORM || (d.Flags&D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))){
                    auto td=d;td.Flags=D3D12_RESOURCE_FLAG_NONE;td.Layout=D3D12_TEXTURE_LAYOUT_UNKNOWN;
                    if(s.Format==DXGI_FORMAT_R32_FLOAT)td.Format=DXGI_FORMAT_R32_TYPELESS;
                    if(s.Format==DXGI_FORMAT_R16_UNORM)td.Format=DXGI_FORMAT_R16_TYPELESS;
                    if(s.Format==DXGI_FORMAT_R24_UNORM_X8_TYPELESS)td.Format=DXGI_FORMAT_R24G8_TYPELESS;
                    const auto hp=heap(D3D12_HEAP_TYPE_DEFAULT);
                    check(d3d->CreateCommittedResource(&hp,D3D12_HEAP_FLAG_NONE,&td,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,
                                                        IID_PPV_ARGS(slot.depth_alias[j].ReleaseAndGetAddressOf())),"Shader-readable depth copy");
                    auto* c=slot.prepare.Get();
                    transition(c,resource,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_COPY_SOURCE);
                    c->CopyResource(slot.depth_alias[j].Get(),resource);
                    transition(c,resource,D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    transition(c,slot.depth_alias[j].Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    resource=slot.depth_alias[j].Get();
                }
            } else{
                input_formats[j]=input_widths[j]=input_heights[j]=0;
                s.Format=srv_format(DXGI_FORMAT_UNKNOWN,j);
            }
            d3d->CreateShaderResourceView(resource,&s,cpu(i,j));
        }
    }


    void dispatch(ID3D12GraphicsCommandList* c,unsigned i,Shader shader,unsigned w,unsigned h) {
        ID3D12DescriptorHeap* heaps[]{views.Get()};
        c->SetDescriptorHeaps(1,heaps);
        c->SetComputeRootSignature(root.Get());
        c->SetPipelineState(psos[shader].Get());
        c->SetComputeRoot32BitConstants(0,sizeof(Push)/4,&push,0);
        c->SetComputeRootDescriptorTable(1,gpu(i,0));
        c->SetComputeRootDescriptorTable(2,gpu(i,16));
        const unsigned gx=shader==PREPARE_Y?32u:16u;
        const bool is16y=(shader==RECOVER_FUSED || shader==FAST_PREP || shader==FAST_BOX_COEF ||
                          shader==FAST_BOX_MEAN || shader==FAST_APPLY || shader==IL_COMMIT || shader==POST_FINISH);
        const unsigned gy=is16y?16u:(shader==PREPARE_Y||shader==PREPARE_X?4u:8u);
        c->Dispatch((w+gx-1)/gx,(h+gy-1)/gy,1);
    }

    // reuse_op: 0=off, 1=full+seed, 2=partB+anchor_warp, 3=partA+carry_warp
    void record(const NRB_Frame& f,unsigned i,int reuse_op=0,unsigned anchor_buf=0,unsigned src_edit=0,unsigned dst_edit=0) {
        auto& s=slots[i];
        auto& data=buffers((reuse_op==2)?anchor_buf:i);
        const bool resize=(geom.network!=geom.render) && !use_roi;
        constexpr auto common=D3D12_RESOURCE_STATE_COMMON;
        constexpr auto unordered=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        constexpr auto srv_state=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        push.bases[0]=f.color_base_x;push.bases[1]=f.color_base_y;
        push.bases[2]=f.motion_base_x;push.bases[3]=f.motion_base_y;
        push.depth[0]=f.depth_base_x;push.depth[1]=f.depth_base_y;push.depth[3]=f.depth!=nullptr;
        const float mvx=(f.controls.history==NRB_HISTORY_ZERO_MOTION)?0.f:f.motion_scale_x;
        const float mvy=(f.controls.history==NRB_HISTORY_ZERO_MOTION)?0.f:f.motion_scale_y;
        std::memcpy(&push.reuse[0],&mvx,4);
        std::memcpy(&push.reuse[1],&mvy,4);
        push.reuse[2]=(reuse_op==2)?1u:2u;
        push.reuse[3]=f.depth_inverted?1u:0u;
        const bool fast_active=is_fast_active();
        {
            // v5.1.0: All style/color grading runs ONCE in nr_input_adapter.hlsl (highlight-safe, zero double grading!).
            const float eff_int=std::clamp(f.controls.model_intensity,0.0f,1.0f);
            const unsigned int16=unsigned(std::lround(eff_int*65535.0f))&0xffffu;
            const unsigned split_b=unsigned(std::lround(std::clamp(compare_split,0.f,1.f)*255.f))&255u;
            push.style_grade[0]=(split_b<<4u)|(int16<<16);
            push.style_grade[1]=0u;
            push.style_grade[2]=0u;
            push.style_grade[3]=0u;
        }
        check(s.allocator->Reset(),"Reset retired frame allocator");
        check(s.prepare->Reset(s.allocator.Get(),nullptr),"Reset prepare list");
        bind_inputs(f,i);
        if(frame_reuse){
            bind_slot_buffers(i,(reuse_op==2)?anchor_buf:i);
            bind_reuse_views(i,src_edit,dst_edit);
        }
        const bool hybrid=fast_active && is_hybrid_active();
        const unsigned src_h=fast_hist_idx;
        const unsigned dst_h=src_h^1u;
        const unsigned src_fb=fast_fb_idx;
        const unsigned dst_fb=src_fb^1u;
        const bool can_hist=fast_active && used_history && fast_hist_valid && look_detail_stability>0.f && f.controls.history!=NRB_HISTORY_RESET;
        const bool can_fb=hybrid && (reuse_op==0) && used_history && fast_fb_valid && f.controls.history!=NRB_HISTORY_RESET;
        push.look2[1]=(can_hist?1u:0u)|(can_fb?2u:0u)|(hybrid?4u:0u)|(fast_active?32u:0u)
            |(use_roi ? (((roi_x&4095u)<<8u)|((roi_y&4095u)<<20u)) : 0u);
        const bool skin_mask_on=(f.controls.auto_mask!=0 && f.controls.skin_structure>=0.f);
        const unsigned dr_r=(look_detail_radius==2)?2u:((look_detail_radius==6)?6u:((look_detail_radius==4)?4u:0u));
        const unsigned br_r=unsigned(std::lround(std::clamp(black_restore,0.f,1.f)*255.f))&255u;
        const unsigned cas_r=unsigned(std::lround(std::clamp(cas_strength,0.f,1.f)*255.f))&255u;
        push.look_clamp[3]=dr_r|(br_r<<8)|(cas_r<<16)|(1u<<24)
            |((unsigned(oled_mode)&3u)<<25u)
            |(is_lite_split_active()?(1u<<27u):0u)
            |(use_roi?(1u<<28u):0u);
        const unsigned p2s_byte=unsigned(std::lround(std::clamp(pass2_skin,0.f,1.5f)*160.f))&255u;
        push.fast[2]=(fast_passes_halo_limit?1u:0u)
            |(skin_mask_on ? ((1u<<28)|(p2s_byte<<20)) : 0u);
        if(fast_active) bind_fast_views(i,src_h,dst_h,src_fb,dst_fb);
        auto* a=s.prepare.Get();
        if(!table_uploaded) {
            a->CopyBufferRegion(table.Get(),0,table_upload.Get(),0,table_bytes);
            transition(a,table.Get(),D3D12_RESOURCE_STATE_COPY_DEST,srv_state);
            table_uploaded=true;
        }
        a->EndQuery(queries.Get(),D3D12_QUERY_TYPE_TIMESTAMP,i*bars_per_slot);
        if(reuse_op!=2){
            for(auto* r:{data.color.resource.Get(),data.motion.resource.Get(),data.depth.resource.Get()})transition(a,r,common,unordered);
            if(can_fb){
                transition(a,fast_g0_tex[src_fb].Get(),common,srv_state);
                transition(a,fast_g1_tex[src_fb].Get(),common,srv_state);
            }
            if(resize){
                transition(a,data.temp.Get(),common,unordered);
                dispatch(a,i,PREPARE_Y,geom.render.w,geom.network.h);
                uav(a,data.temp.Get());
                dispatch(a,i,PREPARE_X,push.depth[2],up(geom.network.h,4));
                transition(a,data.temp.Get(),unordered,common);
            }else dispatch(a,i,PREPARE,push.depth[2],up(geom.network.h,4));
            if(can_fb){
                transition(a,fast_g0_tex[src_fb].Get(),srv_state,common);
                transition(a,fast_g1_tex[src_fb].Get(),srv_state,common);
            }
            for(auto* r:{data.color.resource.Get(),data.motion.resource.Get(),data.depth.resource.Get()})transition(a,r,unordered,common);
        }
        a->EndQuery(queries.Get(),D3D12_QUERY_TYPE_TIMESTAMP,i*bars_per_slot+1);
        if(mode==Pacing::Late)
            a->ResolveQueryData(queries.Get(),D3D12_QUERY_TYPE_TIMESTAMP,i*bars_per_slot,2,ticks.Get(),
                                size_t(i)*bars_per_slot*sizeof(uint64_t));
        check(a->Close(),"Close prepare list");
        check(s.recover->Reset(s.allocator.Get(),nullptr),"Reset recover list");
        auto* b=s.recover.Get();
        b->EndQuery(queries.Get(),D3D12_QUERY_TYPE_TIMESTAMP,i*bars_per_slot+2);
        transition(b,s.output.Get(),common,unordered);
        if(can_fb){
            transition(b,fast_g0_tex[src_fb].Get(),common,srv_state);
            transition(b,fast_g1_tex[src_fb].Get(),common,srv_state);
        }
        if(reuse_op==0 || reuse_op==1){
            transition(b,data.netout.resource.Get(),common,unordered);
            if(resize){
                transition(b,data.color.resource.Get(),common,unordered);
                if(bilateral_recover)transition(b,data.depth.resource.Get(),common,unordered);
                dispatch(b,i,RECOVER_FUSED,geom.render.w,geom.render.h);
                if(bilateral_recover)transition(b,data.depth.resource.Get(),unordered,common);
                transition(b,data.color.resource.Get(),unordered,common);
            }else dispatch(b,i,RECOVER,geom.render.w,geom.render.h);
            transition(b,data.netout.resource.Get(),unordered,common);
            if(reuse_op==1){
                uav(b,s.output.Get());
                transition(b,reuse_edit_tex[dst_edit].Get(),common,unordered);
                transition(b,reuse_depth_tex[dst_edit].Get(),common,unordered);
                dispatch(b,i,REUSE_SEED,geom.render.w,geom.render.h);
                transition(b,reuse_edit_tex[dst_edit].Get(),unordered,common);
                transition(b,reuse_depth_tex[dst_edit].Get(),unordered,common);
            }
        } else if(reuse_op==2){
            // Anchor-Warp from freshly completed Part-B network buffers
            transition(b,data.netout.resource.Get(),common,unordered);
            transition(b,data.color.resource.Get(),common,unordered);
            transition(b,data.depth.resource.Get(),common,unordered);
            transition(b,reuse_edit_tex[dst_edit].Get(),common,unordered);
            transition(b,reuse_depth_tex[dst_edit].Get(),common,unordered);
            dispatch(b,i,REUSE_WARP,geom.render.w,geom.render.h);
            transition(b,reuse_edit_tex[dst_edit].Get(),unordered,common);
            transition(b,reuse_depth_tex[dst_edit].Get(),unordered,common);
            transition(b,data.depth.resource.Get(),unordered,common);
            transition(b,data.color.resource.Get(),unordered,common);
            transition(b,data.netout.resource.Get(),unordered,common);
        } else {
            // Carry-Warp from previous frame render-res edit/depth (src_edit -> dst_edit)
            transition(b,reuse_edit_tex[src_edit].Get(),common,srv_state);
            transition(b,reuse_depth_tex[src_edit].Get(),common,srv_state);
            transition(b,reuse_edit_tex[dst_edit].Get(),common,unordered);
            transition(b,reuse_depth_tex[dst_edit].Get(),common,unordered);
            dispatch(b,i,REUSE_WARP,geom.render.w,geom.render.h);
            transition(b,reuse_edit_tex[dst_edit].Get(),unordered,common);
            transition(b,reuse_depth_tex[dst_edit].Get(),unordered,common);
            transition(b,reuse_edit_tex[src_edit].Get(),srv_state,common);
            transition(b,reuse_depth_tex[src_edit].Get(),srv_state,common);
        }
        if(fast_active){
            const unsigned low_w=(geom.render.w+3u)/4u, low_h=(geom.render.h+3u)/4u;
            uav(b,s.output.Get());
            transition(b,fast_fine_tex.Get(),common,unordered);
            transition(b,fast_d0_tex.Get(),common,unordered);
            if(hybrid) transition(b,fast_d1_tex.Get(),common,unordered);
            dispatch(b,i,FAST_PREP,geom.render.w,geom.render.h);
            transition(b,fast_d0_tex.Get(),unordered,srv_state);
            if(hybrid) transition(b,fast_d1_tex.Get(),unordered,srv_state);
            transition(b,fast_t0_tex.Get(),common,unordered);
            if(hybrid) transition(b,fast_t1_tex.Get(),common,unordered);
            dispatch(b,i,FAST_BOX_COEF,low_w,low_h);
            transition(b,fast_t0_tex.Get(),unordered,srv_state);
            if(hybrid) transition(b,fast_t1_tex.Get(),unordered,srv_state);
            transition(b,fast_g0_tex[dst_fb].Get(),common,unordered);
            if(hybrid) transition(b,fast_g1_tex[dst_fb].Get(),common,unordered);
            dispatch(b,i,FAST_BOX_MEAN,low_w,low_h);
            transition(b,fast_fine_tex.Get(),unordered,srv_state);
            transition(b,fast_g0_tex[dst_fb].Get(),unordered,srv_state);
            if(hybrid) transition(b,fast_g1_tex[dst_fb].Get(),unordered,srv_state);
            if(look_detail_stability>0.f){
                if(can_hist) transition(b,fast_hist_tex[src_h].Get(),common,srv_state);
                transition(b,fast_hist_tex[dst_h].Get(),common,unordered);
            }
            dispatch(b,i,FAST_APPLY,geom.render.w,geom.render.h);
            if(look_detail_stability>0.f){
                if(can_hist) transition(b,fast_hist_tex[src_h].Get(),srv_state,common);
                transition(b,fast_hist_tex[dst_h].Get(),unordered,common);
                fast_hist_idx=dst_h;
                fast_hist_valid=true;
            } else {
                fast_hist_valid=false;
            }
            transition(b,fast_fine_tex.Get(),srv_state,common);
            transition(b,fast_d0_tex.Get(),srv_state,common);
            transition(b,fast_t0_tex.Get(),srv_state,common);
            transition(b,fast_g0_tex[dst_fb].Get(),srv_state,common);
            if(hybrid){
                transition(b,fast_d1_tex.Get(),srv_state,common);
                transition(b,fast_t1_tex.Get(),srv_state,common);
                transition(b,fast_g1_tex[dst_fb].Get(),srv_state,common);
                fast_fb_idx=dst_fb;
                fast_fb_valid=true;
            } else {
                fast_fb_valid=false;
            }
        }
        if(can_fb){
            transition(b,fast_g0_tex[src_fb].Get(),srv_state,common);
            transition(b,fast_g1_tex[src_fb].Get(),srv_state,common);
        }
        if(cas_strength>1e-4f || look_skin_soften>1e-4f || ((push.fovea[2]&(7u<<29u))!=0u) || is_lite_split_active()){
            uav(b,s.output.Get());
            dispatch(b,i,POST_FINISH,geom.render.w,geom.render.h);
        }
        transition(b,s.output.Get(),unordered,common);
        b->EndQuery(queries.Get(),D3D12_QUERY_TYPE_TIMESTAMP,i*bars_per_slot+3);
        const auto begin=i*bars_per_slot+(mode==Pacing::Late?2:0);
        b->ResolveQueryData(queries.Get(),D3D12_QUERY_TYPE_TIMESTAMP,begin,mode==Pacing::Late?2:bars_per_slot,
                            ticks.Get(),size_t(begin)*sizeof(uint64_t));
        check(b->Close(),"Close recover list");
    }

    void attach_gpu_sync() {
        gpu_sync=(mode!=Pacing::Late && prepared_nt.value && network_done_nt.value)
            ? engine_attach_fences(*engine,prepared_nt.value,network_done_nt.value) : false;
    }

    void init_fences() {
        const char* gs_env=std::getenv("NR_V08_GPU_SYNC");
        const bool want_gpu_sync=(mode!=Pacing::Late) && !(gs_env && std::strcmp(gs_env,"0")==0);
        check(d3d->CreateFence(0,want_gpu_sync?D3D12_FENCE_FLAG_SHARED:D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&prepared)),"Create prepared fence");
        if(mode!=Pacing::Late)
            check(d3d->CreateFence(0,want_gpu_sync?D3D12_FENCE_FLAG_SHARED:D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&network_done)),"Create network fence");
        check(d3d->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&output_ready)),"Create output fence");
        prepared_event.value=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        if(!prepared_event.value)throw std::runtime_error("Create prepare event");
        if(want_gpu_sync){
            check(d3d->CreateSharedHandle(prepared.Get(),nullptr,GENERIC_ALL,nullptr,&prepared_nt.value),"Share prepared fence");
            check(d3d->CreateSharedHandle(network_done.Get(),nullptr,GENERIC_ALL,nullptr,&network_done_nt.value),"Share network fence");
            attach_gpu_sync();
        }
    }

    void submit(const NRB_Frame& f,unsigned i) {
        int part=0, reuse_op=0, net_gap=1;
        unsigned eng_slot=i, src_edit=0, dst_edit=0;
        const int eff_vr=effective_vit_reuse();
        if(frame_reuse){
            if(!used_history || reuse_phase==0){
                part=0; reuse_op=1; eng_slot=i; src_edit=0; dst_edit=0;
                reuse_edit_idx=0; reuse_phase=1; reuse_net_gap=1; net_gap=1;
            } else if(reuse_phase==1){
                part=1; reuse_op=3; eng_slot=i; reuse_anchor_slot=i;
                src_edit=reuse_edit_idx; dst_edit=src_edit^1u;
                reuse_edit_idx=dst_edit; reuse_phase=2;
                net_gap=reuse_net_gap; reuse_net_gap=2;
            } else {
                part=2; reuse_op=2; eng_slot=reuse_anchor_slot;
                src_edit=reuse_edit_idx; dst_edit=src_edit^1u;
                reuse_edit_idx=dst_edit; reuse_phase=1;
                net_gap=1;
            }
        } else if(eff_vr==6){
            part=16;
        } else if(eff_vr==5){
            // 4-Stage Staggered Pipelined ViT (2 layers/frame): bootstrap frame 0 with full vit_save (part=3), then 12->13->14->15
            if(!used_history){
                part=3; vit_phase=0;
            } else {
                part=12+(vit_phase&3);
                vit_phase=(vit_phase+1)&3;
            }
        } else if(eff_vr==4){
            // 2-Stage Staggered Pipelined ViT (4 layers/frame): bootstrap frame 0 with full vit_save (part=3), then 10->11
            if(!used_history){
                part=3; vit_phase=0;
            } else {
                part=10+(vit_phase&1);
                vit_phase=(vit_phase+1)&1;
            }
        } else if(eff_vr==3){
            if(!used_history || vit_phase==0){
                part=5; vit_phase=1;
            } else {
                part=6; vit_phase=0;
            }
        } else if(eff_vr>0){
            const int period=(eff_vr==2)?3:2;
            if(!used_history || vit_phase==0){
                part=3; vit_phase=1;
            } else {
                part=4; vit_phase=(vit_phase+1>=period)?0:(vit_phase+1);
            }
        } else {
            vit_phase=0;
        }
        record(f,i,reuse_op,reuse_anchor_slot,src_edit,dst_edit);
        auto& s=slots[i];
        auto& b=buffers(eng_slot);
        const auto value=++frame_serial;
        EngineFrame io{};
        io.color=static_cast<const float*>(b.color.ze);io.motion=static_cast<const float*>(b.motion.ze);
        io.depth=static_cast<const float*>(b.depth.ze);io.output=static_cast<float*>(b.netout.ze);
        io.pitch=push.depth[2];
        io.io16=(io16!=0);
        io.seed=noise_every_frame?unsigned((f.frame_id*6364136223846793005ull+1442695040888963407ull)>>33):0u;
        resolve_model_controls(io.controls,&f,geom.network,img_noise,history_strength,depth_neighborhood);
        io.controls[8]=used_history?1.f:0.f;
        if(f.controls.history==NRB_HISTORY_ZERO_MOTION)io.controls[13]=io.controls[14]=0.f;
        else {
            if(use_roi && geom.network.w>0 && geom.network.h>0){
                io.controls[13]*=float(geom.render.w)/float(geom.network.w);
                io.controls[14]*=float(geom.render.h)/float(geom.network.h);
            }
            if(frame_reuse && part==1 && used_history && net_gap>1){
                io.controls[13]*=float(net_gap);
                io.controls[14]*=float(net_gap);
            }
        }

        const bool two_pass=is_two_pass_active() && (part==0) && (!frame_reuse);
        EngineFrame io2=io;
        if(two_pass){
            io2.controls[7]=std::clamp(io.controls[7]*pass2_strength,0.0f,1.0f);
            io2.controls[8]=(used_history && p2_history_ready)?1.f:0.f;
            io2.seed=io.seed^0x9e3779b9u;
        }
        ID3D12CommandList* prepare[]{s.prepare.Get()};
        queue->ExecuteCommandLists(1,prepare);
        check(queue->Signal(prepared.Get(),value),"Signal prepared fence");
        if(gpu_sync){
            if(two_pass){
                engine_submit_gpu_sync_2pass(*engine,io,io2,value,eng_slot);
                p2_history_ready=true;
            } else {
                p2_history_ready=false;
                if(part) engine_submit_gpu_sync_part(*engine,io,value,eng_slot,part);
                else engine_submit_gpu_sync(*engine,io,value,eng_slot);
            }
        }
        if(mode!=Pacing::Late){
            check(queue->Wait(network_done.Get(),value),"Queue wait on network signal");
            ID3D12CommandList* recover[]{s.recover.Get()};
            queue->ExecuteCommandLists(1,recover);
            check(queue->Signal(output_ready.Get(),value),"Signal output slot");
        }
        s.serial=value;s.frame_id=f.frame_id;s.temporal=used_history;s.two_pass=two_pass;s.engine_slot=eng_slot;s.engine_part=part;
        s.in_flight=true;history=true;
        last_frame=f.frame_id;epoch=f.control_epoch;
        next_slot=(i+1)%slot_count;
        if(!gpu_sync){
            if(two_pass) p2_history_ready=true;
            else p2_history_ready=false;
            {
                std::lock_guard<std::mutex> lock(work_mutex);
                work[work_write]={i,eng_slot,part,two_pass,value,io,io2};
                work_write=(work_write+1)%unsigned(work.size());
                ++work_count;
            }
            work_cv.notify_one();
        }
    }

    unsigned live() const {
        return unsigned(std::count_if(slots.begin(),slots.end(),[](const auto& s){return s.in_flight;}));
    }

    void harvest(unsigned slot) {
        uint64_t network_qpc=0;
        if(gpu_sync){
            gpu_network=slots[slot].two_pass
                ? engine_read_slot_ms_2pass(*engine,slots[slot].engine_slot)
                : (slots[slot].engine_part
                    ? engine_read_slot_ms_part(*engine,slots[slot].engine_slot,slots[slot].engine_part)
                    : engine_read_slot_ms(*engine,slots[slot].engine_slot));
        }else{
            std::lock_guard<std::mutex> lock(work_mutex);
            gpu_network=slots[slot].network_ms;
            network_qpc=slots[slot].network_qpc;
        }
        uint64_t q[4]{};
        void* map=nullptr;
        const size_t pos=size_t(slot)*sizeof(q);
        D3D12_RANGE range{pos,pos+sizeof(q)};
        check(ticks->Map(0,&range,&map),"Map D3D12 timestamps");
        std::memcpy(q,static_cast<const char*>(map)+pos,sizeof(q));
        D3D12_RANGE none{0,0};ticks->Unmap(0,&none);
        if(q[0]<=q[1]&&q[2]<=q[3]){
            gpu_prepare=(q[1]-q[0])*1000.0/prepare_clock.freq;
            gpu_recover=(q[3]-q[2])*1000.0/recover_clock.freq;
            if(log_gpu&&network_qpc)
                std::fprintf(stderr,"PACING_RECOVER_WAKE value=%llu post_network_ms=%.6f\n",
                             slots[slot].serial,recover_clock.ms(q[2],cpu_hz)-double(network_qpc)*1000.0/cpu_hz);
            gpu_chain=mode==Pacing::Late ?
                recover_clock.ms(q[3],cpu_hz)-prepare_clock.ms(q[0],cpu_hz) :
                (double(q[3])-double(q[0]))*1000.0/prepare_clock.freq;
        }
    }

    void report() {
        if(!writer)return;
        const auto& g=geom;
        char s[3072];
        const char* prof=engine ? engine_profile(*engine) : "level-zero-xe";
        const char* bid=engine ? engine_build_id(*engine) : "intel-nr-b390-v1.0.1";
        sprintf_s(s,
            "{\"init_state\":%d,\"processed_count\":%llu,\"last_process_ms\":%.3f,"
            "\"avg_process_ms\":%.3f,\"last_status\":%u,\"bypass\":%llu,\"ring_full\":%llu,"
            "\"converted_frames\":0,\"gpu_timeout\":%llu,\"slots_in_flight\":%u,\"slots_total\":%u,"
            "\"staging_groups\":0,\"staging_bytes\":0,\"profile\":\"%s\","
            "\"required_nrvk\":1,\"fallback\":0,\"build_id\":\"%s\",\"manifest_sha256\":\"%s\",\"runtime_sha256\":\"%s\","
            "\"input_contract\":{\"color_dxgi\":%u,\"color_extent\":[%u,%u],\"motion_dxgi\":%u,"
            "\"motion_extent\":[%u,%u],\"depth_dxgi\":%u,\"depth_extent\":[%u,%u]},"
            "\"output_contract\":{\"dxgi\":%u,\"extent\":[%u,%u]},"
            "\"dispatch_contract\":{\"gather\":[0,0,0],\"scatter\":[0,0,0]},"
            "\"history\":{\"committed_before\":%u,\"used\":%u,\"reset_requested\":%u,\"frame_id\":%llu,\"control_epoch\":%llu},"
            "\"first_wait_failure\":{\"present\":%s},\"first_wait_payloads\":null,"
            "\"geometry\":{\"render\":[%u,%u],\"network\":[%u,%u],\"padded\":[%u,%u],\"output\":[%u,%u]},"
            "\"opt_level\":%d,\"reuse\":%d,\"multi_pass\":%d,\"fast_passes\":%.2f,"
            "\"gpu_ms\":{\"prepare\":%.4f,\"network\":%.4f,\"recover\":%.4f,\"chain\":%.4f}}\n",
            faulted?3:configured?2:1,processed,frame_ms,avg_ms,fps_status,bypassed,ring_full,timeouts,live(),slot_count,
            prof,bid,
            manifest_hash.c_str(),runtime_hash.c_str(),input_formats[0],input_widths[0],input_heights[0],input_formats[1],input_widths[1],input_heights[1],
            input_formats[2],input_widths[2],input_heights[2],unsigned(output_format),g.render.w,g.render.h,
            unsigned(history),unsigned(used_history),unsigned(reset_requested),last_frame,epoch,faulted?"true":"false",
            g.render.w,g.render.h,g.network.w,g.network.h,g.padded.w,g.padded.h,g.output.w,g.output.h,
            opt_level,frame_reuse,multi_pass,fast_passes,
            gpu_prepare,gpu_network,gpu_recover,gpu_chain);
        writer->publish(s);
    }
};

std::mutex mutex;
std::unique_ptr<Ctx> context;

void record_error(Ctx* c,const char* message){
    std::fprintf(stderr,"[nrvk-l0] %s\n",message);
    if(c){c->failure=message;c->fps_status=NRB_PROCESS_ERROR;c->report();}
}

int process(void* cookie,const NRB_Frame* f,NRB_Result* out){
    std::lock_guard<std::mutex> lock(mutex);
    if(!context||cookie!=context.get()||!f||!out||f->abi_size!=sizeof(NRB_Frame)||out->abi_size!=sizeof(NRB_Result))return -1;
    auto& c=*context;
    out->color=nullptr;out->ready_fence=nullptr;out->ready_value=0;
    const auto bypass=[&](NRB_Status status) {
        c.fps_status=status;++c.bypassed;c.report();return int(status);
    };
    if(c.faulted||c.worker_failed.load(std::memory_order_acquire))return bypass(NRB_PROCESS_ERROR);
    if(!f->controls.enabled)return bypass(NRB_BYPASS_DISABLED);
    if(f->controls.abi_size!=sizeof(NRB_Controls)||f->device!=c.d3d.Get()||!f->queue||!f->color||!f->motion||
       !f->render_width||!f->render_height||f->render_width>16384||f->render_height>16384)
        return bypass(NRB_BYPASS_UNSUPPORTED);
    c.poll_ini();
    const NRSize render{f->render_width,f->render_height},output{f->output_width,f->output_height};
    if(output.w<render.w||output.h<render.h)return bypass(NRB_BYPASS_UNSUPPORTED);
    NRSize net=nr_network_size(render,f->controls.input_height);
    bool fovea_active=false;
    bool roi_active=false;
    unsigned rx=0, ry=0;
    if(c.lite_mode==4 && render.w>=512 && render.h>=320){
        const uint32_t rw=(std::max)(320u,(uint32_t(std::lround(double(render.w)*0.60))+3u)&~3u);
        const uint32_t rh=(std::max)(240u,(uint32_t(std::lround(double(render.h)*0.60))+3u)&~3u);
        if(rw<render.w && rh<render.h){
            net={rw,rh};
            roi_active=true;
            rx=(render.w-rw)/2u;
            ry=unsigned(std::lround(double(render.h-rh)*0.55));
        }
    } else if((c.lite_mode==1 || c.lite_mode==2 || c.lite_mode==3 || c.lite_mode==5) && net==render && render.w>=512 && render.h>=320){
        const double sf=(c.lite_mode==2)?0.60:((c.lite_mode==3)?0.40:0.50);
        const uint32_t nw=(std::max)(320u,(uint32_t(std::lround(double(render.w)*sf))+3u)&~3u);
        const uint32_t nh=(std::max)(200u,(uint32_t(std::lround(double(render.h)*sf))+3u)&~3u);
        if(nw<render.w && nh<render.h) net={nw,nh};
    } else if(c.foveated>0 && net==render && render.w>=640 && render.h>=480){
        const double wf=(c.foveated==2)?0.75:0.82;
        const uint32_t mw=(std::max)(320u,(uint32_t(std::lround(double(render.w)*wf))+1u)&~1u);
        const uint32_t mh=(std::max)(320u,(uint32_t(std::lround(double(render.h)*wf))+1u)&~1u);
        if(mw<render.w && mh<render.h){
            net={mw,mh};
            fovea_active=true;
        }
    }
    auto g=nr_geometry(render,net,output);
    // The shipped host leaves output null and expects an RGBA32F composite source.
    const auto format=f->output&&f->output->GetDesc().Format==DXGI_FORMAT_R16G16B16A16_FLOAT
        ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT;
    const auto time=std::chrono::steady_clock::now();
    bool submitted=false;
    try {
        if(!c.configured||c.ini_reconfig||c.geom.render!=g.render||c.geom.network!=g.network||c.use_fovea!=fovea_active||c.use_roi!=roi_active||c.roi_x!=rx||c.roi_y!=ry||c.queue.Get()!=f->queue||c.output_format!=format){
            if(c.live())return bypass(NRB_BYPASS_UNSYNCED);
            c.ini_reconfig=false;
            c.geometry(g,f->queue,format,fovea_active,roi_active,rx,ry);
        }
        c.geom.output=output;
        const auto index=c.next_slot;
        if(c.slots[index].in_flight){++c.ring_full;return bypass(NRB_BYPASS_UNSYNCED);}
        c.reset_requested=f->reset_history!=0;
        c.used_history=c.history&&!c.reset_requested&&f->controls.history!=NRB_HISTORY_RESET&&
            f->control_epoch==c.epoch&&f->frame_id==c.last_frame+1;
        submitted=true;
        c.submit(*f,index);
        const auto& slot=c.slots[index];
        out->color=slot.output.Get();out->color->AddRef();
        out->ready_fence=c.output_ready.Get();out->ready_fence->AddRef();out->ready_value=slot.serial;
        ++c.processed;
        c.frame_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-time).count();
        c.avg_ms+=(c.frame_ms-c.avg_ms)/c.processed;
        c.fps_status=NRB_OK;c.report();
        return NRB_OK;
    }catch(const std::exception& e){
        c.faulted=submitted||!c.configured;
        record_error(&c,e.what());
        return NRB_PROCESS_ERROR;
    }
}

int retire(void* cookie,ID3D12Fence* fence,uint64_t value){
    std::lock_guard<std::mutex> lock(mutex);
    if(!context||cookie!=context.get()||!fence)return -1;
    auto& c=*context;
    const auto completed=fence->GetCompletedValue();
    if(completed==UINT64_MAX)return NRB_PROCESS_ERROR;
    if(completed<value)return NRB_BYPASS_UNSYNCED;
    unsigned oldest=UINT_MAX;
    for(unsigned i=0;i<c.slots.size();++i)if(c.slots[i].in_flight&&
        (oldest==UINT_MAX||c.slots[i].serial<c.slots[oldest].serial))oldest=i;
    if(oldest==UINT_MAX)return -1;
    auto& slot=c.slots[oldest];
    const auto ready=c.output_ready->GetCompletedValue();
    if(ready==UINT64_MAX)return NRB_PROCESS_ERROR;
    if(ready<slot.serial)return NRB_BYPASS_UNSYNCED;
    try {
        c.harvest(oldest);
        if(c.log_gpu)
            std::fprintf(stderr,"[nrvk-l0] frame=%llu history=%u prepare_ms=%.6f network_ms=%.6f recover_ms=%.6f chain_ms=%.6f\n",
                         slot.frame_id,unsigned(slot.temporal),c.gpu_prepare,c.gpu_network,c.gpu_recover,c.gpu_chain);
        slot.in_flight=false;
        slot.inputs={};slot.depth_alias={};
        c.report();
        return NRB_OK;
    }catch(const std::exception& e){record_error(&c,e.what());return NRB_PROCESS_ERROR;}
}

int verify_model(const NRVK_Config* cfg, Ctx* c=nullptr) {
    if(!cfg||cfg->abi_size!=sizeof(NRVK_Config)||!cfg->manifest_dir)return -1;
    if(cfg->output_ring_slots>8)return -1;
    const fs::path m=fs::u8path(cfg->manifest_dir);
    for(const auto& p:{m/"port_network_manifest.json",m/"port_network_runtime.txt",m/"engine_matrices.tsv",
                       m/"engine_pools.tsv"})
        if(!fs::is_regular_file(p)||!fs::file_size(p))return -2;
    const auto parent=m.parent_path();
    bool has_kernel=false;
    if(const auto* ov=std::getenv("NR_V08_KERNEL_IMAGE"); ov && *ov){
        const fs::path p=fs::u8path(ov);
        has_kernel=fs::is_regular_file(p)&&fs::file_size(p)>0;
    } else {
        for(const auto& k:{parent/"ptl.zebin",parent/"kernels.spv",parent/".spv",parent/"bmg.zebin"})
            if(fs::is_regular_file(k)&&fs::file_size(k)>0){has_kernel=true;break;}
    }
    if(!has_kernel)return -2;
    const auto manifest=manifest_sha256(m/"port_network_manifest.json");
    const auto runtime=manifest_sha256(m/"port_network_runtime.txt");
#if defined(NR_SMALL)
    if(manifest!="a1f15043eae3179ee0d7cea1bfae56fc3361d7ae256ed394654c0a5a6570b9ac"||
       runtime!="f3d91ef3a1e90714e335df70c886fb22d9945785663b9894e35354be7fcec2c8")return -2;
#else
    if(manifest!="8f7443a3ebc4a978fc4311bcafefa7fa40a27c3f0cfc021c43f4b6a44f7d7888"||
       runtime!="ad0163fcf2b5cfacccf26e62f2479be833a411398547a9d3069d8086567fbea1")return -2;
#endif
    if(c){c->manifest_hash=manifest;c->runtime_hash=runtime;}
    return 0;
}
}

extern "C" __declspec(dllexport) int NRVK_ComponentSelfTest(const NRVK_Config* cfg,ID3D12Device*){
    try{return verify_model(cfg);}catch(...){return -2;}
}

extern "C" __declspec(dllexport)
int NRVK_AttachToBridge(ID3D12Device* dev,const NRVK_Config* cfg,NRB_RegisterFn host){
    std::lock_guard<std::mutex> lock(mutex);
    if(!dev||!host)return -1;
    auto c=std::make_unique<Ctx>();
    try{
        if(context)return context->d3d.Get()==dev?0:-1;
        if(const int rc=verify_model(cfg,c.get()))return rc;
        c->d3d=dev;c->host=host;c->manifest=cfg->manifest_dir;
        c->mode=select_pacing();c->ordinal=select_ordinal();
        c->ini_path=find_optiscaler_ini(c->manifest);
        if(!c->ini_path.empty()){
            read_ini_stamp(c->ini_path,c->ini_mtime,c->ini_size);
            c->ini_checked_ms=GetTickCount64();
        }
        c->load_settings(true);
        c->io16=select_ini_or_env_flag(c->manifest,"NR_V08_IO16","",1);
        c->slot_count=cfg->output_ring_slots?cfg->output_ring_slots:3;
        if(cfg->status_json_path&&*cfg->status_json_path){
            c->status=cfg->status_json_path;c->writer=std::make_unique<AsyncStatusWriter>(c->status.c_str());
        }
        c->engine.reset(engine_open(dev->GetAdapterLuid(),c->manifest.c_str(),c->ordinal));
        c->pipelines();c->init_fences();
        NRB_Processor p{sizeof(NRB_Processor),c.get(),process,retire};
        const int registration=host(&p);
        if(registration!=1)return registration?registration:-3;
        c->report();context=std::move(c);
        return 0;
    }catch(const std::exception& e){c->faulted=true;record_error(c.get(),e.what());return -2;}
}

extern "C" __declspec(dllexport) int NRVK_Shutdown(){
    std::lock_guard<std::mutex> lock(mutex);
    if(!context)return 0;
    auto& c=*context;
    if(c.live())return 2;
    try {
        engine_drain(*c.engine);
        if(c.host(nullptr)!=1)return -2;
        c.configured=false;c.report();context.reset();
        return 0;
    }catch(const std::exception& e){record_error(&c,e.what());return -2;}
}

extern "C" __declspec(dllexport)
int NRVK_PreparedGpuOrderedV1(void* cookie,ID3D12Device* dev,ID3D12CommandQueue* q){
    std::lock_guard<std::mutex> lock(mutex);
    return context&&context.get()==cookie&&dev&&q&&context->d3d.Get()==dev&&context->prepared&&!context->faulted;
}
extern "C" __declspec(dllexport) void NRVK_DiagSetState(uint32_t,uint32_t,uint32_t){}

