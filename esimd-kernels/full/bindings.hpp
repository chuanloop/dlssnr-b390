#pragma once
#include "rounded_half.hpp"

// All tensor offsets are bytes in the frozen descriptor. slot[] already includes
// the binding offset. pc[] contains the original signed push words unchanged.
struct Bindings {
    std::array<half*,16> slot{};
    std::array<int32_t,32> pc{};
    std::array<unsigned,3> grid{};
    const half *x{}, *skip{};
    half *out{}, *scratch{};
    std::array<const half*,16> w{};
    const half *scale{};
    const float *aux{};
    const float *w_scale{};
    int8_t *q_buf{};
    float *q_scale{};
    int8_t *q_buf1{};
    float *q_scale1{};
    unsigned q_mpad=0;
    int vit_s4_mode=0;
    uint8_t vit_quant_kind=0;
    uint8_t swin_mode=0;
    int dense_rows=32, attention_rows=16;
    uint32_t const_head_mask=0;
    bool fused{};
    void (*barrier)(){};
};
// Frozen gain arrays can begin at an 8-halfword offset inside a weight asset.
constexpr auto raw_gain_hint=es::properties{es::alignment<4>,
    es::cache_hint_L1<es::cache_hint::cached>,es::cache_hint_L2<es::cache_hint::cached>};

