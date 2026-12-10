#pragma once
#include <windows.h>
#include <cstdint>
#include <cstddef>

class Engine;
struct EngineFrame {
    const float* color;
    const float* motion;
    const float* depth;
    float* output;
    unsigned pitch;
    unsigned seed;
    bool keep_alpha;
    float controls[20];
    bool io16;
};
Engine* engine_open(LUID luid,const char* manifest,int ordinal);
void engine_close(Engine*);
void engine_configure(Engine&,unsigned width,unsigned height,unsigned padded_width,unsigned padded_height);
void* engine_import(Engine&,HANDLE,std::size_t bytes);
double engine_execute(Engine&,const EngineFrame&);
double engine_execute_part(Engine&,const EngineFrame&,unsigned slot,int part);
double engine_execute_2pass(Engine&,const EngineFrame& p1,const EngineFrame& p2);
bool engine_attach_fences(Engine&,HANDLE prepared_fence,HANDLE network_done_fence);
void engine_submit_gpu_sync(Engine&,const EngineFrame&,uint64_t fence_value,unsigned slot);
void engine_submit_gpu_sync_part(Engine&,const EngineFrame&,uint64_t fence_value,unsigned slot,int part);
void engine_submit_gpu_sync_2pass(Engine&,const EngineFrame& p1,const EngineFrame& p2,uint64_t fence_value,unsigned slot);
double engine_read_slot_ms(Engine&,unsigned slot);
double engine_read_slot_ms_part(Engine&,unsigned slot,int part);
double engine_read_slot_ms_2pass(Engine&,unsigned slot);
void engine_enable_split(Engine&);
void engine_enable_vit_reuse(Engine&);
void engine_enable_deep_reuse(Engine&);
void engine_enable_vit_pipe(Engine&,int stages);
void engine_enable_vit_bypass(Engine&);
void engine_drain(Engine&);
const char* engine_profile(const Engine&);
const char* engine_build_id(const Engine&);
unsigned engine_plan_check(const char* manifest,unsigned width,unsigned height);
