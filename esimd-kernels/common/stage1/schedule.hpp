#pragma once

constexpr int stage_count = 14;
enum Pass {
    L0, L1, L2, L3, Expand31, Contract31, Qkv31, Attn31, Proj31,
    Expand32, Contract32, Qkv32, Attn32, Proj32
};
constexpr const char* pass_names[] = {
    "split16_b23_l0","split16_b23_l1","split16_b23_l2","split16_b23_l3",
    "vit_block31_ffn_expand","vit_block31_ffn_contract","vit_block31_qkv",
    "vit_block31_attention","vit_block31_projection","vit_block32_ffn_expand",
    "vit_block32_ffn_contract","vit_block32_qkv","vit_block32_attention","vit_block32_projection"
};
static_assert(Proj32+1 == stage_count && sizeof(pass_names)/sizeof(*pass_names) == stage_count);
