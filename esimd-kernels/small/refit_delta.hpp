#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace refit {

struct E4M3Codec {
    std::array<uint16_t, 256> to_fp16{};
    std::array<int16_t, 65536> from_fp16{};

    E4M3Codec() {
        from_fp16.fill(-1);
        for (unsigned b = 0; b < 256u; ++b) {
            const uint16_t s = uint16_t((b & 0x80u) << 8);
            const unsigned e = (b >> 3) & 0xFu;
            const unsigned m = b & 7u;
            if (e == 15u && m == 7u) {
                to_fp16[b] = uint16_t(s | 0x7E00u);
                continue;
            }
            uint16_t h = 0;
            if (e == 0u) {
                if (m == 0u) {
                    h = s;
                } else {
                    static constexpr uint16_t sub[8] = {
                        0x0000u, 0x1800u, 0x1C00u, 0x1E00u,
                        0x2000u, 0x2100u, 0x2200u, 0x2300u
                    };
                    h = uint16_t(s | sub[m]);
                }
            } else {
                h = uint16_t(s | uint16_t((e + 8u) << 10) | uint16_t(m << 7));
            }
            to_fp16[b] = h;
            from_fp16[h] = int16_t(b);
        }
    }

    static const E4M3Codec& instance() {
        static const E4M3Codec codec;
        return codec;
    }

    static float fp16_to_f32(uint16_t h) {
        const uint32_t s = uint32_t(h & 0x8000u) << 16;
        const uint32_t e = (h >> 10) & 0x1Fu;
        const uint32_t m = h & 0x3FFu;
        uint32_t f = 0;
        if (e == 0u) {
            if (m == 0u) {
                f = s;
            } else {
                uint32_t mm = m;
                uint32_t ee = 127u - 14u;
                while ((mm & 0x400u) == 0u) { mm <<= 1; --ee; }
                mm &= 0x3FFu;
                f = s | (ee << 23) | (mm << 13);
            }
        } else if (e == 31u) {
            f = s | 0x7F800000u | (m << 13);
        } else {
            f = s | ((e + (127u - 15u)) << 23) | (m << 13);
        }
        float out = 0.0f;
        std::memcpy(&out, &f, sizeof(float));
        return out;
    }

    static uint16_t f32_to_fp16_rne(float v) {
        uint32_t f = 0;
        std::memcpy(&f, &v, sizeof(float));
        const uint16_t s = uint16_t((f >> 16) & 0x8000u);
        const uint32_t mag = f & 0x7FFFFFFFu;
        if (mag >= 0x47800000u) {
            if (mag > 0x7F800000u) return uint16_t(s | 0x7E00u);
            return uint16_t(s | 0x7C00u);
        }
        if (mag < 0x38800000u) {
            if (mag < 0x33000000u) return s;
            const uint32_t e = mag >> 23;
            const uint32_t mant = (mag & 0x7FFFFFu) | 0x800000u;
            const unsigned shift = 126u - e;
            const uint32_t half_bit = 1u << (shift - 1u);
            const uint32_t mask = (1u << shift) - 1u;
            uint32_t q = mant >> shift;
            const uint32_t rem = mant & mask;
            if (rem > half_bit || (rem == half_bit && (q & 1u))) ++q;
            return uint16_t(s | q);
        }
        const uint32_t exp_mant = mag - 0x38000000u;
        const uint32_t round_bias = 0xFFFu + ((exp_mant >> 13) & 1u);
        return uint16_t(s | ((exp_mant + round_bias) >> 13));
    }

    static uint16_t quant_e4m3_fp16(uint16_t h) {
        float v = fp16_to_f32(h);
        if (v > 448.0f) v = 448.0f;
        else if (v < -448.0f) v = -448.0f;
        uint16_t bits = f32_to_fp16_rne(v);
        const uint16_t mag = uint16_t(bits & 0x7FFFu);
        if (mag >= 0x2400u) {
            return uint16_t((bits + 0x003Fu + ((bits >> 7) & 1u)) & 0xFF80u);
        }
        const float q = std::nearbyint(v * 512.0f) / 512.0f;
        uint16_t out = f32_to_fp16_rne(q);
        if ((out & 0x7FFFu) == 0u) out = uint16_t(bits & 0x8000u);
        return out;
    }
};

struct ResourceTag {
    int block = -1;
    bool is_pre = false;
    bool is_post = false;
    bool is_aux = false;
};

inline ResourceTag parse_resource_name(const std::string& name) {
    ResourceTag t{};
    if (name.rfind("swin_", 0) == 0) {
        const size_t pos = name.find('_', 5);
        if (pos == std::string::npos) return t;
        t.block = std::atoi(name.substr(5, pos - 5).c_str());
        const std::string tail = name.substr(pos + 1);
        if (tail == "aux") { t.is_aux = true; return t; }
        if (tail.rfind("weights", 0) == 0) { t.is_aux = false; return t; }
        t.block = -1;
        return t;
    }
    if (name.rfind("ioport_", 0) == 0) {
        const size_t pos = name.find('_', 7);
        if (pos == std::string::npos) return t;
        const int b = std::atoi(name.substr(7, pos - 7).c_str());
        const std::string tail = name.substr(pos + 1);
        const bool pre = (b == 0);
        if (tail.rfind("ioport_pack", 0) == 0) { t.block = b; t.is_pre = pre; t.is_post = !pre; t.is_aux = false; }
        else if (tail == "ioport_body_aux") { t.block = b; t.is_pre = pre; t.is_post = !pre; t.is_aux = true; }
    }
    return t;
}

inline const char* classify_swin_matrix(int dest, int k, int n) {
    if (n == 4 * k) return "mlp_expand";
    if (n == 3 * k) return "qkv";
    if (k == 4 * n) return "mlp_contract";
    if ((dest == 1 && k == 128 && (n == 64 || n == 128 || n == 256)) ||
        (dest == 2 && k == 128 && n == 64))
        return "mlp_mid";
    if ((dest == 2 && k == n && (k == 64 || k == 128 || k == 256)) ||
        (dest == 3 && k == 64 && n == 64))
        return "mlp_contract";
    if ((dest == 4 && k == n) || (dest == 5 && k == n))
        return "attn_out_proj";
    return nullptr;
}

struct DeltaArchive {
    std::map<std::string, std::vector<uint8_t>> entries;
    unsigned applied_matrices = 0;
    unsigned applied_scales = 0;
    unsigned applied_aux = 0;
    unsigned applied_fixp = 0;

    bool loaded() const { return !entries.empty(); }

    bool load(const fs::path& path, int refit_level = 1, bool use_sink_preblock = false) {
        entries.clear();
        applied_matrices = applied_scales = applied_aux = applied_fixp = 0;
        if (!fs::is_regular_file(path)) return false;
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in) return false;
        const auto total = static_cast<size_t>(in.tellg());
        if (total < 12) return false;
        std::vector<uint8_t> buf(total);
        if (!in.seekg(0).read(reinterpret_cast<char*>(buf.data()), std::streamsize(total)))
            return false;
        if (std::memcmp(buf.data(), "NRXDIFF1", 8) != 0)
            throw std::runtime_error("Invalid refit.delta magic: " + path.string());
        uint32_t count = 0;
        std::memcpy(&count, buf.data() + 8, 4);
        std::map<std::string, std::vector<uint8_t>> base_entries, perf_entries, sink_entries;
        size_t at = 12;
        for (uint32_t i = 0; i < count; ++i) {
            if (at + 4 > total) throw std::runtime_error("Truncated refit.delta header");
            uint32_t nlen = 0;
            std::memcpy(&nlen, buf.data() + at, 4);
            at += 4;
            if (at + nlen + 8 > total) throw std::runtime_error("Truncated refit.delta entry");
            std::string name(reinterpret_cast<const char*>(buf.data() + at), nlen);
            at += nlen;
            uint64_t sz = 0;
            std::memcpy(&sz, buf.data() + at, 8);
            at += 8;
            if (at + sz > total) throw std::runtime_error("Truncated refit.delta payload");
            std::vector<uint8_t> payload(buf.begin() + at, buf.begin() + at + sz);
            if (name.rfind("performance-sink/", 0) == 0) {
                sink_entries.emplace(name.substr(17), std::move(payload));
            } else if (name.rfind("performance/", 0) == 0) {
                perf_entries.emplace(name.substr(12), std::move(payload));
            } else {
                base_entries.emplace(std::move(name), std::move(payload));
            }
            at += size_t(sz);
        }
        entries = std::move(base_entries);
        if (refit_level >= 2) {
            for (auto& [k, v] : perf_entries) entries[k] = std::move(v);
            if (use_sink_preblock) {
                for (auto& [k, v] : sink_entries) entries[k] = std::move(v);
            }
        }
        return !entries.empty();
    }

    const std::vector<uint8_t>* find(int block, bool is_pre, bool is_post, const char* kind) const {
        if (block < 0 || !kind) return nullptr;
        const std::string prefix = is_pre  ? std::string("unpacked-preblock/block")
                                 : is_post ? std::string("unpacked-postblock/block")
                                           : std::string("unpacked/block");
        const std::string key = prefix + std::to_string(block) + ".layer0.layer." + kind + ".bin";
        auto it = entries.find(key);
        return it == entries.end() ? nullptr : &it->second;
    }

    static void xor_words(Words& raw, size_t word_off, const std::vector<uint8_t>& delta) {
        const size_t nwords = delta.size() / 2;
        if (delta.size() % 2 != 0 || word_off + nwords > raw.size())
            throw std::runtime_error("refit.delta scalar span out of range");
        auto* dst = reinterpret_cast<uint8_t*>(raw.data() + word_off);
        for (size_t i = 0; i < delta.size(); ++i) dst[i] ^= delta[i];
    }

    static void xor_matrix(Words& raw, const MatrixView& v, size_t binding_words,
                           const std::vector<uint8_t>& delta) {
        const size_t base = binding_words + v.offset;
        const size_t count = size_t(v.k) * size_t(v.n);
        if (delta.size() != count || base + count > raw.size())
            throw std::runtime_error("refit.delta matrix size mismatch");
        const auto& codec = E4M3Codec::instance();
        const bool column = (v.layout == "column");
        const bool row = (v.layout == "row");
        const bool innerrow = (v.layout == "tile16row");
        const int tile = (v.layout == "tile32") ? 32 : 16;
        for (int k = 0; k < v.k; ++k) {
            for (int n = 0; n < v.n; ++n) {
                const size_t src = column ? (size_t(n) * v.k + k)
                                 : row ? (size_t(k) * v.n + n)
                                 : (size_t(n / tile) * tile * v.k + size_t(k / 16) * tile * 16 +
                                    (innerrow ? (size_t(k % 16) * tile + (n % tile))
                                              : (size_t(n % tile) * 16 + (k % 16))));
                const Word orig = raw[base + src];
                const int16_t e4 = codec.from_fp16[orig];
                if (e4 < 0)
                    throw std::runtime_error("refit.delta encountered non-E4M3 weight word");
                const uint8_t patched = uint8_t(uint8_t(e4) ^ delta[size_t(n) * v.k + k]);
                raw[base + src] = codec.to_fp16[patched];
            }
        }
    }

    // Patch bias (stored as 4096 float32 in raw[0..8191]) and overwrite raw[0..4095] with
    // the 64x64 FP16 E4M3-quantized fixed probability table P[query][key].
    static void patch_aux_fixp(Words& raw, const std::vector<uint8_t>& bias_delta,
                               const std::vector<uint8_t>* scalars_delta) {
        if (bias_delta.size() != 8192 || raw.size() < 8200)
            throw std::runtime_error("refit.delta aux size mismatch");
        std::array<float, 4096> orig_f32{};
        std::memcpy(orig_f32.data(), raw.data(), 4096 * sizeof(float));
        std::array<uint16_t, 4096> swizzled{};
        for (size_t i = 0; i < 64; ++i) {
            for (size_t j = 0; j < 64; ++j) {
                const size_t lane = 4 * ((i % 16) % 8) + ((j % 16) % 8) / 2;
                const size_t sl = (j % 2) | (((i % 16) / 8) << 1) | (((j % 16) / 8) << 2);
                const size_t idx = (4 * (i / 16) + (j / 16)) * 256 + lane * 8 + sl;
                swizzled[idx] = E4M3Codec::f32_to_fp16_rne(orig_f32[i * 64 + j]);
            }
        }
        auto* sw_bytes = reinterpret_cast<uint8_t*>(swizzled.data());
        for (size_t i = 0; i < 8192; ++i) sw_bytes[i] ^= bias_delta[i];
        std::array<uint16_t, 4096> fixp_h{};
        for (size_t i = 0; i < 64; ++i) {
            for (size_t j = 0; j < 64; ++j) {
                const size_t lane = 4 * ((i % 16) % 8) + ((j % 16) % 8) / 2;
                const size_t sl = (j % 2) | (((i % 16) / 8) << 1) | (((j % 16) / 8) << 2);
                const size_t idx = (4 * (i / 16) + (j / 16)) * 256 + lane * 8 + sl;
                const float raw_b = E4M3Codec::fp16_to_f32(swizzled[idx]);
                const float baked = std::fma(raw_b, 0.044921875f, 1.30078125f);
                const uint16_t h16 = E4M3Codec::f32_to_fp16_rne(baked);
                fixp_h[i * 64 + j] = E4M3Codec::quant_e4m3_fp16(h16);
            }
        }
        std::memcpy(raw.data(), fixp_h.data(), 4096 * sizeof(uint16_t));
        if (scalars_delta && scalars_delta->size() == 16 && raw.size() >= 8200) {
            xor_words(raw, 8192, *scalars_delta);
        }
    }

    void patch_resource(const std::string& res_name, Words& raw,
                        const std::vector<std::pair<int, MatrixView>>& views,
                        const Graph& g) {
        const ResourceTag tag = parse_resource_name(res_name);
        if (tag.block < 0) return;
        if (tag.is_aux) {
            if (const auto* bd = find(tag.block, tag.is_pre, tag.is_post, "attn_pos_bias")) {
                const auto* sd = find(tag.block, tag.is_pre, tag.is_post, "scalars_b");
                patch_aux_fixp(raw, *bd, sd);
                ++applied_aux;
                ++applied_fixp;
                if (sd) ++applied_aux;
            }
            return;
        }
        // Non-matrix scale spans on C32 blocks
        if (const auto* rs = find(tag.block, tag.is_pre, tag.is_post, "residual_scale")) {
            if (tag.is_pre) {
                xor_words(raw, 17288u, *rs);
            } else if (tag.is_post) {
                xor_words(raw, 17544u, *rs);
                xor_words(raw, 8192u, *rs);
            } else {
                xor_words(raw, 16512u, *rs);
            }
            ++applied_scales;
        }
        if (const auto* ars = find(tag.block, tag.is_pre, tag.is_post, "attn_residual_scale")) {
            const size_t off = tag.is_pre  ? 17152u
                             : tag.is_post ? 16896u
                                           : 5120u;
            xor_words(raw, off, *ars);
            ++applied_scales;
        }
        // Matrix views (deduplicate by (binding_words + v.offset) so shared spans are XORed once!)
        std::set<size_t> patched_offsets;
        for (const auto& [ord, v] : views) {
            if (v.slot != 0) continue;
            const size_t binding_words = g.passes.at(ord).desc.at(v.slot).offset / 2;
            const size_t abs_off = binding_words + v.offset;
            if (!patched_offsets.insert(abs_off).second) continue;
            const char* kind = classify_swin_matrix(v.dest, v.k, v.n);
            if (!kind) continue;
            if (const auto* md = find(tag.block, tag.is_pre, tag.is_post, kind)) {
                xor_matrix(raw, v, binding_words, *md);
                ++applied_matrices;
            }
        }
    }
};

} // namespace refit
