#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace vit_s4_detail {

inline float fp16_bits_to_f32(uint16_t h) {
    const uint32_t s = (uint32_t(h & 0x8000u)) << 16;
    const uint32_t e = (h >> 10) & 0x1Fu;
    const uint32_t m = h & 0x03FFu;
    uint32_t fbits = 0;
    if (e == 0) {
        if (m != 0) {
            uint32_t mant = m;
            uint32_t exp = 127 - 14;
            while ((mant & 0x0400u) == 0) { mant <<= 1; --exp; }
            mant &= 0x03FFu;
            fbits = s | (exp << 23) | (mant << 13);
        } else {
            fbits = s;
        }
    } else if (e == 31) {
        fbits = s | 0x7F800000u | (m << 13);
    } else {
        fbits = s | ((e + (127 - 15)) << 23) | (m << 13);
    }
    float out;
    std::memcpy(&out, &fbits, sizeof(out));
    return out;
}

template<int K>
ESIMD_INLINE void wht8_16x16(simd<float, 256>& f) {
    {
        auto v128 = f.bit_cast_view<float, 128, 2>();
        simd<float, 128> e = v128.select<128, 1, 1, 1>(0, 0).read();
        simd<float, 128> o = v128.select<128, 1, 1, 1>(0, 1).read();
        simd<float, 128> sum = e + o;
        simd<float, 128> diff = e - o;
        v128.select<128, 1, 1, 1>(0, 0) = sum.bit_cast_view<float, 128, 1>();
        v128.select<128, 1, 1, 1>(0, 1) = diff.bit_cast_view<float, 128, 1>();
    }
    {
        auto v64 = f.bit_cast_view<float, 64, 4>();
        simd<float, 128> e = v64.select<64, 1, 2, 1>(0, 0).read();
        simd<float, 128> o = v64.select<64, 1, 2, 1>(0, 2).read();
        simd<float, 128> sum = e + o;
        simd<float, 128> diff = e - o;
        v64.select<64, 1, 2, 1>(0, 0) = sum.bit_cast_view<float, 64, 2>();
        v64.select<64, 1, 2, 1>(0, 2) = diff.bit_cast_view<float, 64, 2>();
    }
    {
        auto v32 = f.bit_cast_view<float, 32, 8>();
        simd<float, 128> e = v32.select<32, 1, 4, 1>(0, 0).read();
        simd<float, 128> o = v32.select<32, 1, 4, 1>(0, 4).read();
        simd<float, 128> sum = e + o;
        simd<float, 128> diff = e - o;
        v32.select<32, 1, 4, 1>(0, 0) = sum.bit_cast_view<float, 32, 4>();
        v32.select<32, 1, 4, 1>(0, 4) = diff.bit_cast_view<float, 32, 4>();
    }
}

ESIMD_INLINE void wht8_8x16(simd<float, 128>& f) {
    {
        auto v64 = f.bit_cast_view<float, 64, 2>();
        simd<float, 64> e = v64.select<64, 1, 1, 1>(0, 0).read();
        simd<float, 64> o = v64.select<64, 1, 1, 1>(0, 1).read();
        simd<float, 64> sum = e + o;
        simd<float, 64> diff = e - o;
        v64.select<64, 1, 1, 1>(0, 0) = sum.bit_cast_view<float, 64, 1>();
        v64.select<64, 1, 1, 1>(0, 1) = diff.bit_cast_view<float, 64, 1>();
    }
    {
        auto v32 = f.bit_cast_view<float, 32, 4>();
        simd<float, 64> e = v32.select<32, 1, 2, 1>(0, 0).read();
        simd<float, 64> o = v32.select<32, 1, 2, 1>(0, 2).read();
        simd<float, 64> sum = e + o;
        simd<float, 64> diff = e - o;
        v32.select<32, 1, 2, 1>(0, 0) = sum.bit_cast_view<float, 32, 2>();
        v32.select<32, 1, 2, 1>(0, 2) = diff.bit_cast_view<float, 32, 2>();
    }
    {
        auto v16 = f.bit_cast_view<float, 16, 8>();
        simd<float, 64> e = v16.select<16, 1, 4, 1>(0, 0).read();
        simd<float, 64> o = v16.select<16, 1, 4, 1>(0, 4).read();
        simd<float, 64> sum = e + o;
        simd<float, 64> diff = e - o;
        v16.select<16, 1, 4, 1>(0, 0) = sum.bit_cast_view<float, 16, 4>();
        v16.select<16, 1, 4, 1>(0, 4) = diff.bit_cast_view<float, 16, 4>();
    }
}

ESIMD_INLINE simd<float, 128> expand_s4_scale(const simd<float, 8>& rs, const simd<float, 16>& ws) {
    simd<float, 128> out;
    #pragma unroll
    for (unsigned i = 0; i < 8; ++i)
        out.select<16, 1>(i * 16) = ws * rs[i];
    return out;
}

} // namespace vit_s4_detail

struct S4Packed {
    std::vector<uint32_t> data;
    std::vector<float> scales;
};

inline std::vector<float> decode_matrix_fp32(const Words& raw, const MatrixView& v, size_t binding_words) {
    if (v.k <= 0 || v.n <= 0 || (v.k % 128) != 0 || (v.n % 16) != 0)
        throw std::runtime_error("Unsupported matrix dims for s4/s8 packing");
    const size_t base = binding_words + v.offset;
    const size_t size = size_t(v.k) * v.n;
    if (base > raw.size() || size > raw.size() - base)
        throw std::runtime_error("Quantized matrix extent outside material");

    const bool column = (v.layout == "column");
    const bool row = (v.layout == "row");
    const bool innerrow = (v.layout == "tile16row");
    const int tile = (v.layout == "tile32") ? 32 : 16;

    std::vector<float> wfp(size);
    for (int k = 0; k < v.k; ++k) {
        for (int n = 0; n < v.n; ++n) {
            const size_t src = column ? size_t(n) * v.k + k
                             : row    ? size_t(k) * v.n + n
                             : size_t(n / tile) * tile * v.k + size_t(k / 16) * tile * 16
                               + (innerrow ? size_t(k % 16) * tile + (n % tile)
                                           : size_t(n % tile) * 16 + (k % 16));
            wfp[size_t(k) * v.n + n] = vit_s4_detail::fp16_bits_to_f32(raw[base + src]);
        }
    }
    return wfp;
}

inline S4Packed pack_view_s4(const Words& raw, const MatrixView& v, size_t binding_words, bool hadamard) {
    std::vector<float> wfp = decode_matrix_fp32(raw, v, binding_words);

    if (hadamard) {
        for (int k0 = 0; k0 < v.k; k0 += 8) {
            for (int n = 0; n < v.n; ++n) {
                float x[8];
                for (int i = 0; i < 8; ++i) x[i] = wfp[size_t(k0 + i) * v.n + n];
                for (int i = 0; i < 8; i += 2) {
                    const float a = x[i], b = x[i + 1];
                    x[i] = a + b; x[i + 1] = a - b;
                }
                for (int i = 0; i < 8; i += 4) {
                    const float a0 = x[i], a1 = x[i + 1], b0 = x[i + 2], b1 = x[i + 3];
                    x[i] = a0 + b0; x[i + 2] = a0 - b0;
                    x[i + 1] = a1 + b1; x[i + 3] = a1 - b1;
                }
                for (int i = 0; i < 4; ++i) {
                    const float a = x[i], b = x[i + 4];
                    wfp[size_t(k0 + i) * v.n + n] = a + b;
                    wfp[size_t(k0 + i + 4) * v.n + n] = a - b;
                }
            }
        }
    }

    const int groups = v.k / 128;
    const int n_panels = v.n / 16;
    S4Packed out;
    out.data.assign(size_t(v.k / 32) * n_panels * 64, 0u);
    out.scales.assign(size_t(groups) * v.n, 0.0f);

    const float had_norm = hadamard ? 0.125f : 1.0f;
    for (int g = 0; g < groups; ++g) {
        for (int n = 0; n < v.n; ++n) {
            float amax = 0.0f;
            for (int kk = 0; kk < 128; ++kk) {
                const float val = std::fabs(wfp[size_t(g * 128 + kk) * v.n + n]);
                if (val > amax) amax = val;
            }
            const float sc = (amax > 0.0f) ? (amax / 7.0f) : 1.0f;
            const float inv = (amax > 0.0f) ? (7.0f / amax) : 0.0f;
            out.scales[size_t(g) * v.n + n] = sc * had_norm;
            const int np = n / 16, n0 = n % 16;
            for (int kk = 0; kk < 128; ++kk) {
                const int k = g * 128 + kk;
                const int kp = k / 32, k0 = k % 32;
                const int d = k0 / 8, sh = (k0 % 8) * 4;
                const float qf = wfp[size_t(k) * v.n + n] * inv;
                const int q = std::clamp(int(std::lrintf(qf)), -7, 7);
                const size_t dw = (size_t(kp) * n_panels + np) * 64 + size_t(d) * 16 + n0;
                out.data[dw] |= (uint32_t(q & 0xF) << sh);
            }
        }
    }
    return out;
}

inline S4Packed pack_view_s8(const Words& raw, const MatrixView& v, size_t binding_words) {
    const std::vector<float> wfp = decode_matrix_fp32(raw, v, binding_words);
    const int groups = v.k / 128;
    const int n_panels = v.n / 16;
    S4Packed out;
    out.data.assign(size_t(v.k / 32) * n_panels * 128, 0u);
    out.scales.assign(size_t(groups) * v.n, 0.0f);
    int8_t* dst = reinterpret_cast<int8_t*>(out.data.data());

    for (int g = 0; g < groups; ++g) {
        for (int n = 0; n < v.n; ++n) {
            float amax = 0.0f;
            for (int kk = 0; kk < 128; ++kk) {
                const float val = std::fabs(wfp[size_t(g * 128 + kk) * v.n + n]);
                if (val > amax) amax = val;
            }
            const float sc = (amax > 0.0f) ? (amax / 127.0f) : 1.0f;
            const float inv = (amax > 0.0f) ? (127.0f / amax) : 0.0f;
            out.scales[size_t(g) * v.n + n] = sc;
            const int np = n / 16, n0 = n % 16;
            for (int kk = 0; kk < 128; ++kk) {
                const int k = g * 128 + kk;
                const int kp = k / 32, k0 = k % 32;
                const int d = k0 / 4, j = k0 % 4;
                const float qf = wfp[size_t(k) * v.n + n] * inv;
                const int q = std::clamp(int(std::lrintf(qf)), -127, 127);
                const size_t panel_off = (size_t(kp) * n_panels + np) * 512;
                dst[panel_off + (size_t(d) * 16 + n0) * 4 + j] = int8_t(q);
            }
        }
    }
    return out;
}

template<int K, bool Rot> class VitQuantS8;
template<int K, bool Rot>
inline void vit_quant_s8(StageQueue& q, const half* x, int8_t* xq, float* xscale,
                         unsigned active_rows, unsigned m_pad) {
    static_assert(K % 128 == 0);
    const unsigned qx = (active_rows + 15u) / 16u;
    const unsigned qy = unsigned(K / 16);
    q.parallel_for<VitQuantS8<K, Rot>>(sycl::nd_range<2>({qx, qy}, {1u, 8u}), small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        const unsigned m = it.get_group(0) * 16u;
        if (m >= active_rows) return;
        const unsigned t = it.get_local_id(1);
        const unsigned g = it.get_group(1);
        const half* x_row = x + size_t(m) * K;
        const unsigned rem_h = std::min(16u, active_rows - m) - 1u;
        const unsigned k_off = g * 128u + t * 16u;

        simd<half, 256> h = es::load_2d<half, 16, 16>(x_row, K * 2 - 1, rem_h, K * 2 - 1, k_off, 0, cached);
        simd<float, 256> f = h;
        simd<float, 16> amax_t;
        if constexpr (Rot) {
            vit_s4_detail::wht8_16x16<K>(f);
            simd<float, 256> af = es::abs(f);
            auto m16x16 = af.bit_cast_view<float, 16, 16>();
            simd<float, 128> m8 = es::max(m16x16.select<16, 1, 8, 1>(0, 0).read(), m16x16.select<16, 1, 8, 1>(0, 8).read());
            auto m16x8 = m8.bit_cast_view<float, 16, 8>();
            simd<float, 64> m4 = es::max(m16x8.select<16, 1, 4, 1>(0, 0).read(), m16x8.select<16, 1, 4, 1>(0, 4).read());
            auto m16x4 = m4.bit_cast_view<float, 16, 4>();
            simd<float, 32> m2 = es::max(m16x4.select<16, 1, 2, 1>(0, 0).read(), m16x4.select<16, 1, 2, 1>(0, 2).read());
            amax_t = es::max(m2.select<16, 2>(0).read(), m2.select<16, 2>(1).read());
        } else {
            simd<half, 256> ah = es::abs(h);
            auto m16x16 = ah.bit_cast_view<half, 16, 16>();
            simd<half, 128> m8 = es::max(m16x16.select<16, 1, 8, 1>(0, 0).read(), m16x16.select<16, 1, 8, 1>(0, 8).read());
            auto m16x8 = m8.bit_cast_view<half, 16, 8>();
            simd<half, 64> m4 = es::max(m16x8.select<16, 1, 4, 1>(0, 0).read(), m16x8.select<16, 1, 4, 1>(0, 4).read());
            auto m16x4 = m4.bit_cast_view<half, 16, 4>();
            simd<half, 32> m2 = es::max(m16x4.select<16, 1, 2, 1>(0, 0).read(), m16x4.select<16, 1, 2, 1>(0, 2).read());
            amax_t = es::max(m2.select<16, 2>(0).read(), m2.select<16, 2>(1).read());
        }

        es::slm_init<512>();
        es::slm_block_store<float, 16>(t * 64u, amax_t);
        es::barrier();

        simd<float, 16> amax = es::slm_block_load<float, 16>(0u);
        #pragma unroll
        for (unsigned i = 1; i < 8; ++i)
            amax = es::max(amax, es::slm_block_load<float, 16>(i * 64u));

        if (t == 0u) {
            simd<float, 16> rscale = amax * (1.0f / 127.0f);
            es::block_store<float, 16>(xscale + size_t(g) * m_pad + m, rscale);
        }

        simd<float, 16> rinv(0.0f);
        rinv.merge(127.0f / amax, amax > 1e-7f);
        auto f2d = f.bit_cast_view<float, 16, 16>();
        #pragma unroll
        for (unsigned r = 0; r < 16; ++r) {
            const float sc = rinv[r];
            f2d.select<1, 1, 16, 1>(r, 0) = f2d.select<1, 1, 16, 1>(r, 0).read() * sc;
        }
        f.merge(-127.0f, f < -127.0f);
        f.merge(127.0f, f > 127.0f);
        simd<int8_t, 256> q8 = es::rnde<int8_t>(f);
        simd<int, 64> q8i = q8.bit_cast_view<int>().read();
        int8_t* xq_row = xq + size_t(m) * K;
        es::store_2d<int, 4, 8>(reinterpret_cast<int*>(xq_row), K - 1, 7, K - 1, k_off / 4u, 0, q8i.select<32, 1>(0).read(), stream_store);
        es::store_2d<int, 4, 8>(reinterpret_cast<int*>(xq_row + size_t(8) * K), K - 1, 7, K - 1, k_off / 4u, 0, q8i.select<32, 1>(32).read(), stream_store);
    });
}

template<int Kind, bool FuseOut = false, bool Rot = false> class VitDenseS4;
template<int Kind, bool FuseOut = false, bool Rot = false>
inline void vit_dense_s4(StageQueue& q, const int8_t* xq, const float* xscale,
                         const uint32_t* w, const float* wscale, const half* skip,
                         const half* gain_scale, half* out, unsigned active_rows, unsigned m_pad,
                         int8_t* q_out = nullptr, float* q_out_scale = nullptr) {
    static_assert(Kind == 0 || Kind == 1 || Kind == 2);
    constexpr int K = (Kind == 1) ? 4096 : 1024;
    constexpr int N = (Kind == 0) ? 4096 : 1024;
    constexpr unsigned rows = 32;
    const auto range = FuseOut
        ? sycl::nd_range<2>({aligned_items(active_rows, rows, 2), unsigned(N / 16)}, {2u, 8u})
        : sycl::nd_range<2>({aligned_items(active_rows, rows, 3), unsigned(N / 16)}, {3u, 4u});
    q.parallel_for<VitDenseS4<Kind, FuseOut, Rot>>(range, small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        unsigned om = it.get_group(0), on = it.get_group(1);
        if (it.get_group_range(0) >= 8u)
            swizzle_mn<4>(om, on, it.get_group_range(0), it.get_group_range(1), om, on);
        const unsigned lm = it.get_local_id(0);
        const unsigned lt = it.get_local_id(1);
        const unsigned m = (om * (FuseOut ? 2u : 3u) + lm) * rows;
        const unsigned n = (on * (FuseOut ? 8u : 4u) + lt) * 16u;
        if constexpr (!FuseOut) {
            if (m >= active_rows) return;
        }
        namespace xmx = sycl::ext::intel::esimd::xmx;
        using dt = xmx::dpas_argument_type;

        const unsigned n_panels = unsigned(N / 16);
        const unsigned np = n / 16u;
        simd<float, 128> fl[4]{0.0f, 0.0f, 0.0f, 0.0f};
        const int* a_hi = reinterpret_cast<const int*>(xq + size_t(m) * K);
        const int* a_lo = reinterpret_cast<const int*>(xq + size_t(m + 16u) * K);

        if (m < active_rows) {
            #pragma unroll 1
            for (unsigned g = 0; g < unsigned(K / 128); ++g) {
                simd<int32_t, 128> il[4]{0, 0, 0, 0};
                #pragma unroll
                for (unsigned b = 0; b < 4; ++b) {
                    const unsigned kp = g * 4u + b;
                    if (kp + 2 < unsigned(K / 32)) {
                        const size_t pf = (size_t(kp + 2) * n_panels + np) * 64;
                        es::prefetch<int, 64>(reinterpret_cast<const int*>(w + pf), cached);
                    }
                    const size_t off = (size_t(kp) * n_panels + np) * 64;
                    auto w4 = es::block_load<int, 64>(reinterpret_cast<const int*>(w + off), cached_align64);
                    auto x01 = es::load_2d<int, 8, 16>(a_hi, K - 1, 15, K - 1, kp * 8u, 0, cached);
                    il[0] = xmx::dpas<8, 8, int, int, int, int8_t, dt::s4, dt::s8>(il[0], w4, x01.template select<64, 1>(0).bit_cast_view<int8_t>().read());
                    il[1] = xmx::dpas<8, 8, int, int, int, int8_t, dt::s4, dt::s8>(il[1], w4, x01.template select<64, 1>(64).bit_cast_view<int8_t>().read());
                    auto x23 = es::load_2d<int, 8, 16>(a_lo, K - 1, 15, K - 1, kp * 8u, 0, cached);
                    il[2] = xmx::dpas<8, 8, int, int, int, int8_t, dt::s4, dt::s8>(il[2], w4, x23.template select<64, 1>(0).bit_cast_view<int8_t>().read());
                    il[3] = xmx::dpas<8, 8, int, int, int, int8_t, dt::s4, dt::s8>(il[3], w4, x23.template select<64, 1>(64).bit_cast_view<int8_t>().read());
                }
                auto ws = es::block_load<float, 16>(wscale + size_t(g) * N + n, cached_align64);
                auto rs = es::block_load<float, 32>(xscale + size_t(g) * m_pad + m, cached_align64);
                #pragma unroll
                for (int i = 0; i < 4; ++i)
                    fl[i] = ee::fma(simd<float, 128>(il[i]), vit_s4_detail::expand_s4_scale(rs.select<8, 1>(i * 8).read(), ws), fl[i]);
            }
        }

        if constexpr (FuseOut) {
            es::slm_init<2u * 8u * 32u * sizeof(float)>();
            const unsigned g = on;

            if (m < active_rows) {
                if constexpr (Kind == 0) {
                    #pragma unroll
                    for (int i = 0; i < 4; ++i) {
                        H128 h = cubic(H128(fl[i]));
                        fl[i] = h;
                    }
                } else {
                    const F128 gain = es::block_load<half, 16>(gain_scale + n, cached_scale).replicate_w<8, 16>(0);
                    #pragma unroll
                    for (int i = 0; i < 4; i += 2) {
                        if (m + 8u * i >= active_rows) continue;
                        if (m + 8u * i + 16u <= active_rows) {
                            H256 residual = load_skip<N>(skip, m + 8u * i, n);
                            const F128 top = residual.select<128, 1>(0).read();
                            const F128 bottom = residual.select<128, 1>(128).read();
                            fl[i] = ee::fma(gain, top, fl[i]);
                            fl[i + 1] = ee::fma(gain, bottom, fl[i + 1]);
                            H128 q0 = quant_e4m3(H128(fl[i]));
                            H128 q1 = quant_e4m3(H128(fl[i + 1]));
                            fl[i] = q0;
                            fl[i + 1] = q1;
                            store_c<N>(out, m + 8u * i, n, q0);
                            store_c<N>(out, m + 8u * (i + 1), n, q1);
                        } else {
                            H128 top_h = es::load_2d<half, 16, 8>(skip + size_t(m + 8u * i) * N, N * 2 - 1,
                                std::min(8u, active_rows - (m + 8u * i)) - 1u, N * 2 - 1, n, 0, cached);
                            fl[i] = ee::fma(gain, F128(top_h), fl[i]);
                            H128 q0 = quant_e4m3(H128(fl[i]));
                            fl[i] = q0;
                            store_c<N>(out, m + 8u * i, n, q0);
                        }
                    }
                }
            }

            simd<float, 32> amax_t(0.0f);
            if (m < active_rows) {
                #pragma unroll
                for (int i = 0; i < 4; ++i) {
                    if constexpr (Rot) vit_s4_detail::wht8_8x16(fl[i]);
                    simd<float, 128> af = es::abs(fl[i]);
                    auto a8x16 = af.bit_cast_view<float, 8, 16>();
                    simd<float, 64> a8 = es::max(a8x16.select<8, 1, 8, 1>(0, 0).read(), a8x16.select<8, 1, 8, 1>(0, 8).read());
                    auto a8x8 = a8.bit_cast_view<float, 8, 8>();
                    simd<float, 32> a4 = es::max(a8x8.select<8, 1, 4, 1>(0, 0).read(), a8x8.select<8, 1, 4, 1>(0, 4).read());
                    auto a8x4 = a4.bit_cast_view<float, 8, 4>();
                    simd<float, 16> a2 = es::max(a8x4.select<8, 1, 2, 1>(0, 0).read(), a8x4.select<8, 1, 2, 1>(0, 2).read());
                    amax_t.select<8, 1>(i * 8) = es::max(a2.select<8, 2>(0).read(), a2.select<8, 2>(1).read());
                }
            }
            es::slm_block_store<float, 32>((lm * 8u + lt) * 128u, amax_t);
            es::barrier();
            if (m >= active_rows) return;

            simd<float, 32> amax = es::slm_block_load<float, 32>(lm * 1024u);
            #pragma unroll
            for (unsigned j = 1; j < 8; ++j)
                amax = es::max(amax, es::slm_block_load<float, 32>((lm * 8u + j) * 128u));

            if (lt == 0u) {
                simd<float, 32> rscale = amax * (1.0f / 127.0f);
                es::block_store<float, 32>(q_out_scale + size_t(g) * m_pad + m, rscale);
            }

            simd<float, 32> rinv(0.0f);
            rinv.merge(127.0f / amax, amax > 1e-7f);
            #pragma unroll
            for (int i = 0; i < 4; ++i) {
                if (m + 8u * i >= active_rows) continue;
                auto f2d = fl[i].bit_cast_view<float, 8, 16>();
                #pragma unroll
                for (unsigned r = 0; r < 8; ++r) {
                    const float sc = rinv[i * 8 + int(r)];
                    f2d.select<1, 1, 16, 1>(r, 0) = f2d.select<1, 1, 16, 1>(r, 0).read() * sc;
                }
                fl[i].merge(-127.0f, fl[i] < -127.0f);
                fl[i].merge(127.0f, fl[i] > 127.0f);
                simd<int8_t, 128> q8 = es::rnde<int8_t>(fl[i]);
                simd<int, 32> q8i = q8.bit_cast_view<int>().read();
                es::store_2d<int, 4, 8>(reinterpret_cast<int*>(q_out + size_t(m + 8u * i) * N), N - 1, 7, N - 1, n / 4u, 0, q8i, stream_store);
            }
        } else if constexpr (Kind == 0) {
            #pragma unroll
            for (int i = 0; i < 4; ++i) {
                if (m + 8u * i < active_rows)
                    store_c<N>(out, m + 8u * i, n, quant_e4m3(cubic(H128(fl[i]))));
            }
        } else {
            const F128 gain = es::block_load<half, 16>(gain_scale + n, cached_scale).replicate_w<8, 16>(0);
            #pragma unroll
            for (int i = 0; i < 4; i += 2) {
                if (m + 8u * i >= active_rows) continue;
                if (m + 8u * i + 16u <= active_rows) {
                    H256 residual = load_skip<N>(skip, m + 8u * i, n);
                    const F128 top = residual.select<128, 1>(0).read();
                    const F128 bottom = residual.select<128, 1>(128).read();
                    store_c<N>(out, m + 8u * i, n, quant_e4m3(H128(ee::fma(gain, top, fl[i]))));
                    store_c<N>(out, m + 8u * (i + 1), n, quant_e4m3(H128(ee::fma(gain, bottom, fl[i + 1]))));
                } else {
                    H128 top_h = es::load_2d<half, 16, 8>(skip + size_t(m + 8u * i) * N, N * 2 - 1,
                        std::min(8u, active_rows - (m + 8u * i)) - 1u, N * 2 - 1, n, 0, cached);
                    store_c<N>(out, m + 8u * i, n, quant_e4m3(H128(ee::fma(gain, F128(top_h), fl[i]))));
                }
            }
        }
    });
}

class VitQkvS4;
inline void vit_qkv_s4(StageQueue& q, const int8_t* xq, const float* xscale,
                       const uint32_t* w, const float* wscale, const float* head_scale,
                       half* qkv, unsigned active_rows, unsigned m_pad) {
    constexpr int K = 1024, N = 3072;
    q.parallel_for<VitQkvS4>(sycl::nd_range<2>({aligned_items(active_rows, 16, 2), 96}, {2u, 4u}), small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        unsigned om = it.get_group(0), on = it.get_group(1);
        if (it.get_group_range(0) >= 12u)
            swizzle_mn<4>(om, on, it.get_group_range(0), it.get_group_range(1), om, on);
        const unsigned m = (om * 2u + it.get_local_id(0)) * 16u;
        const unsigned n = (on * 4u + it.get_local_id(1)) * 32u;
        if (m >= active_rows) return;
        namespace xmx = sycl::ext::intel::esimd::xmx;
        using dt = xmx::dpas_argument_type;

        const unsigned n_panels = unsigned(N / 16);
        const unsigned np = n / 16u;
        simd<float, 128> fl[2]{0.0f, 0.0f}, fr[2]{0.0f, 0.0f};
        const int* a_hi = reinterpret_cast<const int*>(xq + size_t(m) * K);

        #pragma unroll 1
        for (unsigned g = 0; g < unsigned(K / 128); ++g) {
            simd<int32_t, 128> il[2]{0, 0}, ir[2]{0, 0};
            #pragma unroll
            for (unsigned b = 0; b < 4; ++b) {
                const unsigned kp = g * 4u + b;
                if (kp + 2 < unsigned(K / 32)) {
                    const size_t pf = (size_t(kp + 2) * n_panels + np) * 64;
                    es::prefetch<int, 64>(reinterpret_cast<const int*>(w + pf), cached);
                    es::prefetch<int, 64>(reinterpret_cast<const int*>(w + pf + 64), cached);
                }
                const size_t off = (size_t(kp) * n_panels + np) * 64;
                auto wl = es::block_load<int, 64>(reinterpret_cast<const int*>(w + off), cached_align64);
                auto wr = es::block_load<int, 64>(reinterpret_cast<const int*>(w + off + 64), cached_align64);
                auto x01 = es::load_2d<int, 8, 16>(a_hi, K - 1, 15, K - 1, kp * 8u, 0, cached);
                auto a0 = x01.template select<64, 1>(0).bit_cast_view<int8_t>().read();
                auto a1 = x01.template select<64, 1>(64).bit_cast_view<int8_t>().read();
                il[0] = xmx::dpas<8, 8, int, int, int, int8_t, dt::s4, dt::s8>(il[0], wl, a0);
                il[1] = xmx::dpas<8, 8, int, int, int, int8_t, dt::s4, dt::s8>(il[1], wl, a1);
                ir[0] = xmx::dpas<8, 8, int, int, int, int8_t, dt::s4, dt::s8>(ir[0], wr, a0);
                ir[1] = xmx::dpas<8, 8, int, int, int, int8_t, dt::s4, dt::s8>(ir[1], wr, a1);
            }
            auto wsl = es::block_load<float, 16>(wscale + size_t(g) * N + n, cached_align64);
            auto wsr = es::block_load<float, 16>(wscale + size_t(g) * N + n + 16u, cached_align64);
            auto rs = es::block_load<float, 16>(xscale + size_t(g) * m_pad + m, cached_align64);
            const auto rs0 = rs.select<8, 1>(0).read();
            const auto rs1 = rs.select<8, 1>(8).read();
            fl[0] = ee::fma(simd<float, 128>(il[0]), vit_s4_detail::expand_s4_scale(rs0, wsl), fl[0]);
            fl[1] = ee::fma(simd<float, 128>(il[1]), vit_s4_detail::expand_s4_scale(rs1, wsl), fl[1]);
            fr[0] = ee::fma(simd<float, 128>(ir[0]), vit_s4_detail::expand_s4_scale(rs0, wsr), fr[0]);
            fr[1] = ee::fma(simd<float, 128>(ir[1]), vit_s4_detail::expand_s4_scale(rs1, wsr), fr[1]);
        }

        const half hs = half(head_scale[(n % 1024u) / 32u]);
        #pragma unroll
        for (unsigned i = 0; i < 2; ++i) {
            if (m + 8u * i >= active_rows) continue;
            H128 left(fl[i]), right(fr[i]);
            norm32<true>(left, right, n / 1024u, hs);
            left = quant_e4m3(left);
            right = quant_e4m3(right);
            store_c<N>(qkv, m + 8u * i, n, left);
            store_c<N>(qkv, m + 8u * i, n + 16u, right);
        }
    });
}

template<int Kind, bool FuseOut = false> class VitDenseS8;
template<int Kind, bool FuseOut = false>
inline void vit_dense_s8(StageQueue& q, const int8_t* xq, const float* xscale,
                         const uint32_t* w, const float* wscale, const half* skip,
                         const half* gain_scale, half* out,
                         int8_t* q_out, float* q_out_scale,
                         unsigned active_rows, unsigned m_pad) {
    static_assert(Kind == 0 || Kind == 1 || Kind == 2);
    constexpr int K = (Kind == 1) ? 4096 : 1024;
    constexpr int N = (Kind == 0) ? 4096 : 1024;
    constexpr unsigned rows = 32;
    const auto range = FuseOut
        ? sycl::nd_range<2>({aligned_items(active_rows, rows, 2), unsigned(N / 16)}, {2u, 8u})
        : sycl::nd_range<2>({aligned_items(active_rows, rows, 3), unsigned(N / 16)}, {3u, 4u});
    q.parallel_for<VitDenseS8<Kind, FuseOut>>(range, small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        unsigned om = it.get_group(0), on = it.get_group(1);
        if (it.get_group_range(0) >= 8u)
            swizzle_mn<4>(om, on, it.get_group_range(0), it.get_group_range(1), om, on);
        const unsigned lm = it.get_local_id(0);
        const unsigned lt = it.get_local_id(1);
        const unsigned m = (om * (FuseOut ? 2u : 3u) + lm) * rows;
        const unsigned n = (on * (FuseOut ? 8u : 4u) + lt) * 16u;
        if constexpr (!FuseOut) {
            if (m >= active_rows) return;
        }
        namespace xmx = sycl::ext::intel::esimd::xmx;

        const unsigned n_panels = unsigned(N / 16);
        const unsigned np = n / 16u;
        simd<float, 128> fl[4]{0.0f, 0.0f, 0.0f, 0.0f};
        const int* a_hi = reinterpret_cast<const int*>(xq + size_t(m) * K);
        const int* a_lo = reinterpret_cast<const int*>(xq + size_t(m + 16u) * K);

        if (m < active_rows) {
            #pragma unroll 1
            for (unsigned g = 0; g < unsigned(K / 128); ++g) {
                simd<int32_t, 128> il[4]{0, 0, 0, 0};
                #pragma unroll
                for (unsigned b = 0; b < 4; ++b) {
                    const unsigned kp = g * 4u + b;
                    if (kp + 2 < unsigned(K / 32)) {
                        const size_t pf = (size_t(kp + 2) * n_panels + np) * 128;
                        es::prefetch<int, 64>(reinterpret_cast<const int*>(w + pf), weight_stream);
                        es::prefetch<int, 64>(reinterpret_cast<const int*>(w + pf + 64), weight_stream);
                    }
                    const size_t off = (size_t(kp) * n_panels + np) * 128;
                    auto w8 = es::block_load<int8_t, 512>(reinterpret_cast<const int8_t*>(w + off), weight_stream_align64);
                    {
                        auto x01 = es::load_2d<int, 8, 16>(a_hi, K - 1, 15, K - 1, kp * 8u, 0, cached);
                        il[0] = xmx::dpas<8, 8, int>(il[0], w8, x01.template select<64, 1>(0).bit_cast_view<int8_t>().read());
                        il[1] = xmx::dpas<8, 8, int>(il[1], w8, x01.template select<64, 1>(64).bit_cast_view<int8_t>().read());
                    }
                    {
                        auto x23 = es::load_2d<int, 8, 16>(a_lo, K - 1, 15, K - 1, kp * 8u, 0, cached);
                        il[2] = xmx::dpas<8, 8, int>(il[2], w8, x23.template select<64, 1>(0).bit_cast_view<int8_t>().read());
                        il[3] = xmx::dpas<8, 8, int>(il[3], w8, x23.template select<64, 1>(64).bit_cast_view<int8_t>().read());
                    }
                }
                auto ws = es::block_load<float, 16>(wscale + size_t(g) * N + n, cached_align64);
                auto rs = es::block_load<float, 32>(xscale + size_t(g) * m_pad + m, cached_align64);
                #pragma unroll
                for (int i = 0; i < 4; ++i)
                    fl[i] = ee::fma(simd<float, 128>(il[i]), vit_s4_detail::expand_s4_scale(rs.select<8, 1>(i * 8).read(), ws), fl[i]);
            }
        }

        if constexpr (FuseOut) {
            es::slm_init<2u * 8u * 32u * sizeof(float)>();
            const unsigned g = on;

            if (m < active_rows) {
                if constexpr (Kind == 0) {
                    #pragma unroll
                    for (int i = 0; i < 4; ++i) {
                        H128 h = cubic(H128(fl[i]));
                        fl[i] = h;
                    }
                } else {
                    const F128 gain = es::block_load<half, 16>(gain_scale + n, cached_scale).replicate_w<8, 16>(0);
                    #pragma unroll
                    for (int i = 0; i < 4; i += 2) {
                        if (m + 8u * i >= active_rows) continue;
                        if (m + 8u * i + 16u <= active_rows) {
                            H256 residual = load_skip<N>(skip, m + 8u * i, n);
                            const F128 top = residual.select<128, 1>(0).read();
                            const F128 bottom = residual.select<128, 1>(128).read();
                            fl[i] = ee::fma(gain, top, fl[i]);
                            fl[i + 1] = ee::fma(gain, bottom, fl[i + 1]);
                            H128 q0 = quant_e4m3(H128(fl[i]));
                            H128 q1 = quant_e4m3(H128(fl[i + 1]));
                            fl[i] = q0;
                            fl[i + 1] = q1;
                            store_c<N>(out, m + 8u * i, n, q0);
                            store_c<N>(out, m + 8u * (i + 1), n, q1);
                        } else {
                            H128 top_h = es::load_2d<half, 16, 8>(skip + size_t(m + 8u * i) * N, N * 2 - 1,
                                std::min(8u, active_rows - (m + 8u * i)) - 1u, N * 2 - 1, n, 0, cached);
                            fl[i] = ee::fma(gain, F128(top_h), fl[i]);
                            H128 q0 = quant_e4m3(H128(fl[i]));
                            fl[i] = q0;
                            store_c<N>(out, m + 8u * i, n, q0);
                        }
                    }
                }
            }

            simd<float, 32> amax_t(0.0f);
            if (m < active_rows) {
                #pragma unroll
                for (int i = 0; i < 4; ++i) {
                    simd<float, 128> af = es::abs(fl[i]);
                    auto a8x16 = af.bit_cast_view<float, 8, 16>();
                    simd<float, 64> a8 = es::max(a8x16.select<8, 1, 8, 1>(0, 0).read(), a8x16.select<8, 1, 8, 1>(0, 8).read());
                    auto a8x8 = a8.bit_cast_view<float, 8, 8>();
                    simd<float, 32> a4 = es::max(a8x8.select<8, 1, 4, 1>(0, 0).read(), a8x8.select<8, 1, 4, 1>(0, 4).read());
                    auto a8x4 = a4.bit_cast_view<float, 8, 4>();
                    simd<float, 16> a2 = es::max(a8x4.select<8, 1, 2, 1>(0, 0).read(), a8x4.select<8, 1, 2, 1>(0, 2).read());
                    amax_t.select<8, 1>(i * 8) = es::max(a2.select<8, 2>(0).read(), a2.select<8, 2>(1).read());
                }
            }
            es::slm_block_store<float, 32>((lm * 8u + lt) * 128u, amax_t);
            es::barrier();
            if (m >= active_rows) return;

            simd<float, 32> amax = es::slm_block_load<float, 32>(lm * 1024u);
            #pragma unroll
            for (unsigned j = 1; j < 8; ++j)
                amax = es::max(amax, es::slm_block_load<float, 32>((lm * 8u + j) * 128u));

            if (lt == 0u) {
                simd<float, 32> rscale = amax * (1.0f / 127.0f);
                es::block_store<float, 32>(q_out_scale + size_t(g) * m_pad + m, rscale);
            }

            simd<float, 32> rinv(0.0f);
            rinv.merge(127.0f / amax, amax > 1e-7f);
            #pragma unroll
            for (int i = 0; i < 4; ++i) {
                if (m + 8u * i >= active_rows) continue;
                auto f2d = fl[i].bit_cast_view<float, 8, 16>();
                #pragma unroll
                for (unsigned r = 0; r < 8; ++r) {
                    const float sc = rinv[i * 8 + int(r)];
                    f2d.select<1, 1, 16, 1>(r, 0) = f2d.select<1, 1, 16, 1>(r, 0).read() * sc;
                }
                fl[i].merge(-127.0f, fl[i] < -127.0f);
                fl[i].merge(127.0f, fl[i] > 127.0f);
                simd<int8_t, 128> q8 = es::rnde<int8_t>(fl[i]);
                simd<int, 32> q8i = q8.bit_cast_view<int>().read();
                es::store_2d<int, 4, 8>(reinterpret_cast<int*>(q_out + size_t(m + 8u * i) * N), N - 1, 7, N - 1, n / 4u, 0, q8i, stream_store);
            }
        } else if constexpr (Kind == 0) {
            #pragma unroll
            for (int i = 0; i < 4; ++i) {
                if (m + 8u * i < active_rows)
                    store_c<N>(out, m + 8u * i, n, quant_e4m3(cubic(H128(fl[i]))));
            }
        } else {
            const F128 gain = es::block_load<half, 16>(gain_scale + n, cached_scale).replicate_w<8, 16>(0);
            #pragma unroll
            for (int i = 0; i < 4; i += 2) {
                if (m + 8u * i >= active_rows) continue;
                if (m + 8u * i + 16u <= active_rows) {
                    H256 residual = load_skip<N>(skip, m + 8u * i, n);
                    const F128 top = residual.select<128, 1>(0).read();
                    const F128 bottom = residual.select<128, 1>(128).read();
                    store_c<N>(out, m + 8u * i, n, quant_e4m3(H128(ee::fma(gain, top, fl[i]))));
                    store_c<N>(out, m + 8u * (i + 1), n, quant_e4m3(H128(ee::fma(gain, bottom, fl[i + 1]))));
                } else {
                    H128 top_h = es::load_2d<half, 16, 8>(skip + size_t(m + 8u * i) * N, N * 2 - 1,
                        std::min(8u, active_rows - (m + 8u * i)) - 1u, N * 2 - 1, n, 0, cached);
                    store_c<N>(out, m + 8u * i, n, quant_e4m3(H128(ee::fma(gain, F128(top_h), fl[i]))));
                }
            }
        }
    });
}

class VitQkvS8;
inline void vit_qkv_s8(StageQueue& q, const int8_t* xq, const float* xscale,
                       const uint32_t* w, const float* wscale, const float* head_scale,
                       half* qkv, unsigned active_rows, unsigned m_pad) {
    constexpr int K = 1024, N = 3072;
    q.parallel_for<VitQkvS8>(sycl::nd_range<2>({aligned_items(active_rows, 16, 2), 96}, {2u, 4u}), small_grf,
      [=](sycl::nd_item<2> it) SYCL_ESIMD_KERNEL {
        unsigned om = it.get_group(0), on = it.get_group(1);
        if (it.get_group_range(0) >= 12u)
            swizzle_mn<4>(om, on, it.get_group_range(0), it.get_group_range(1), om, on);
        const unsigned m = (om * 2u + it.get_local_id(0)) * 16u;
        const unsigned n = (on * 4u + it.get_local_id(1)) * 32u;
        if (m >= active_rows) return;
        namespace xmx = sycl::ext::intel::esimd::xmx;

        const unsigned n_panels = unsigned(N / 16);
        const unsigned np = n / 16u;
        simd<float, 128> fl[2]{0.0f, 0.0f}, fr[2]{0.0f, 0.0f};
        const int* a_hi = reinterpret_cast<const int*>(xq + size_t(m) * K);

        #pragma unroll 1
        for (unsigned g = 0; g < unsigned(K / 128); ++g) {
            simd<int32_t, 128> il[2]{0, 0}, ir[2]{0, 0};
            #pragma unroll
            for (unsigned b = 0; b < 4; ++b) {
                const unsigned kp = g * 4u + b;
                if (kp + 2 < unsigned(K / 32)) {
                    const size_t pf = (size_t(kp + 2) * n_panels + np) * 128;
                    es::prefetch<int, 64>(reinterpret_cast<const int*>(w + pf), weight_stream);
                    es::prefetch<int, 64>(reinterpret_cast<const int*>(w + pf + 128), weight_stream);
                }
                const size_t off = (size_t(kp) * n_panels + np) * 128;
                auto x01 = es::load_2d<int, 8, 16>(a_hi, K - 1, 15, K - 1, kp * 8u, 0, cached);
                auto a0 = x01.template select<64, 1>(0).bit_cast_view<int8_t>().read();
                auto a1 = x01.template select<64, 1>(64).bit_cast_view<int8_t>().read();
                {
                    auto wl = es::block_load<int8_t, 512>(reinterpret_cast<const int8_t*>(w + off), weight_stream_align64);
                    il[0] = xmx::dpas<8, 8, int>(il[0], wl, a0);
                    il[1] = xmx::dpas<8, 8, int>(il[1], wl, a1);
                }
                {
                    auto wr = es::block_load<int8_t, 512>(reinterpret_cast<const int8_t*>(w + off + 128), weight_stream_align64);
                    ir[0] = xmx::dpas<8, 8, int>(ir[0], wr, a0);
                    ir[1] = xmx::dpas<8, 8, int>(ir[1], wr, a1);
                }
            }
            auto wsl = es::block_load<float, 16>(wscale + size_t(g) * N + n, cached_align64);
            auto wsr = es::block_load<float, 16>(wscale + size_t(g) * N + n + 16u, cached_align64);
            auto rs = es::block_load<float, 16>(xscale + size_t(g) * m_pad + m, cached_align64);
            const auto rs0 = rs.select<8, 1>(0).read();
            const auto rs1 = rs.select<8, 1>(8).read();
            fl[0] = ee::fma(simd<float, 128>(il[0]), vit_s4_detail::expand_s4_scale(rs0, wsl), fl[0]);
            fl[1] = ee::fma(simd<float, 128>(il[1]), vit_s4_detail::expand_s4_scale(rs1, wsl), fl[1]);
            fr[0] = ee::fma(simd<float, 128>(ir[0]), vit_s4_detail::expand_s4_scale(rs0, wsr), fr[0]);
            fr[1] = ee::fma(simd<float, 128>(ir[1]), vit_s4_detail::expand_s4_scale(rs1, wsr), fr[1]);
        }

        const half hs = half(head_scale[(n % 1024u) / 32u]);
        #pragma unroll
        for (unsigned i = 0; i < 2; ++i) {
            if (m + 8u * i >= active_rows) continue;
            H128 left(fl[i]), right(fr[i]);
            norm32<true>(left, right, n / 1024u, hs);
            left = quant_e4m3(left);
            right = quant_e4m3(right);
            store_c<N>(qkv, m + 8u * i, n, left);
            store_c<N>(qkv, m + 8u * i, n + 16u, right);
        }
    });
}
