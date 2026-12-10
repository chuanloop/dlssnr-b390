#pragma once
#include "nr_bridge.h"

struct NRVK_Config {
    uint32_t abi_size;
    const char* manifest_dir;
    const char* cache_dir;
    const char* status_json_path;
    uint32_t output_ring_slots;
    uint32_t log_verbose;
};
using NRB_RegisterFn=int (*)(const void*);
static_assert(sizeof(NRVK_Config)==40);

