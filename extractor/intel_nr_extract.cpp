// intel_nr_extract: Offline zero-Python B580 FP16/FP32 weight extractor from NVIDIA nvngx_dlssnr.dll.
//
// CLI:
//   intel_nr_extract.exe --dll <path-to-nvngx_dlssnr.dll> --out <cache-root> --profile <full|small|both>
//
// Strictly read-only on nvngx_dlssnr.dll (never LoadLibrary or execute).
// Verifies 100% of extracted cold buffers byte-for-byte against embedded SHA-256 tables
// before atomically committing <out>/<profile>/assets/cold/*.fp16.bin|*.bin.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "expected_cold_tables.hpp"

namespace fs = std::filesystem;
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i64 = std::int64_t;

namespace {

static const char* kDll3109 = "2bc19bc09a7b89dd44f73e2ac0108fcc586e2154bdd0830f242f4f040e28789f";
static const char* kDll3108A = "8270b350cd82de5ce89806872cdd6b6a9249b80836b91bbeb3573470744cc206";
static const char* kDll3108B = "e16bcf15e16e13f527491cdf7845b2fe6521a738d8f7c9c721866a8496e1fc8e";

struct FormatError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

template <class... A>
std::string fmt(const char* f, A... a) {
    char buf[512];
    std::snprintf(buf, sizeof buf, f, a...);
    return buf;
}

// ---- SHA-256 ------------------------------------------------------------------------

class Sha256 {
public:
    Sha256() { reset(); }
    void reset() {
        static const u32 init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        std::memcpy(h_, init, sizeof h_);
        total_ = 0;
        fill_ = 0;
    }
    void update(const u8* p, size_t n) {
        total_ += n;
        if (fill_) {
            size_t k = std::min(n, size_t(64) - fill_);
            std::memcpy(buf_ + fill_, p, k);
            fill_ += k;
            p += k;
            n -= k;
            if (fill_ < 64) return;
            block(buf_);
            fill_ = 0;
        }
        for (; n >= 64; p += 64, n -= 64) block(p);
        if (n) {
            std::memcpy(buf_, p, n);
            fill_ = n;
        }
    }
    std::string hex() {
        u64 bits = total_ * 8;
        u8 pad[72] = {0x80};
        size_t padn = (fill_ < 56 ? 56 : 120) - fill_;
        for (int i = 0; i < 8; ++i) pad[padn + i] = u8(bits >> (56 - 8 * i));
        update(pad, padn + 8);
        std::string s;
        s.reserve(64);
        for (u32 v : h_) s += fmt("%08x", v);
        reset();
        return s;
    }
    static std::string of(const u8* p, size_t n) {
        Sha256 s;
        s.update(p, n);
        return s.hex();
    }
    static std::string of(const std::vector<u8>& v) { return of(v.data(), v.size()); }

private:
    static u32 ror(u32 x, int r) { return (x >> r) | (x << (32 - r)); }
    void block(const u8* p) {
        static const u32 k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        u32 w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = u32(p[4 * i]) << 24 | u32(p[4 * i + 1]) << 16 | u32(p[4 * i + 2]) << 8 | p[4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            u32 s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
            u32 s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        u32 a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; ++i) {
            u32 t1 = h + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            u32 t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
        }
        h_[0] += a, h_[1] += b, h_[2] += c, h_[3] += d, h_[4] += e, h_[5] += f, h_[6] += g, h_[7] += h;
    }
    u32 h_[8];
    u8 buf_[64];
    u64 total_;
    size_t fill_;
};

// ---- Bounds-checked LE helpers ------------------------------------------------------

struct Span {
    const u8* p = nullptr;
    u64 n = 0;
};

Span checked(Span d, u64 off, u64 size) {
    if (off > d.n || size > d.n - off)
        throw FormatError(fmt("out of bounds: offset=%#llx, size=%llu, buffer=%llu",
                              (unsigned long long)off, (unsigned long long)size,
                              (unsigned long long)d.n));
    return {d.p + off, size};
}
u64 le(Span d, u64 off, int bytes) {
    Span s = checked(d, off, u64(bytes));
    u64 v = 0;
    for (int i = bytes - 1; i >= 0; --i) v = v << 8 | s.p[i];
    return v;
}
u16 rd16(Span d, u64 off) { return u16(le(d, off, 2)); }
u32 rd32(Span d, u64 off) { return u32(le(d, off, 4)); }
u64 rd64(Span d, u64 off) { return le(d, off, 8); }
u64 add(u64 a, u64 b) {
    if (a > ~u64(0) - b) throw FormatError("out of bounds: offset overflow");
    return a + b;
}

inline u16 load_u16(const u8* p) {
    u16 v;
    std::memcpy(&v, p, 2);
    return v;
}
inline void store_u16(u8* p, u16 v) { std::memcpy(p, &v, 2); }
inline void store_u32(u8* p, u32 v) { std::memcpy(p, &v, 4); }

// ---- PE32+ resource extraction ------------------------------------------------------

struct Section {
    u32 rva, file_offset, file_size;
};

struct Pe {
    Span data;
    std::vector<Section> sections;
    u32 resource_rva = 0, resource_size = 0;

    explicit Pe(Span d) : data(d) {
        Span mz = checked(d, 0, 2);
        if (mz.p[0] != 'M' || mz.p[1] != 'Z') throw FormatError("not a PE file");
        u32 pe = rd32(d, 0x3c);
        if (std::memcmp(checked(d, pe, 4).p, "PE\0\0", 4) != 0) throw FormatError("missing PE signature");
        u16 count = rd16(d, u64(pe) + 6);
        u64 opt = u64(pe) + 24;
        u16 opt_size = rd16(d, u64(pe) + 20);
        u16 magic = rd16(d, opt);
        if (magic != 0x20b || opt_size < 144) throw FormatError("expected PE32+ optional header");
        resource_rva = rd32(d, opt + 128);
        resource_size = rd32(d, opt + 132);
        for (u32 i = 0; i < count; ++i) {
            u64 o = opt + opt_size + 40ull * i;
            checked(d, o, 8);
            u32 va = rd32(d, o + 12), size = rd32(d, o + 16), raw = rd32(d, o + 20);
            checked(d, raw, size);
            sections.push_back({va, raw, size});
        }
    }

    u64 offset(u64 rva, u64 size) const {
        for (const Section& s : sections) {
            i64 delta = i64(rva) - i64(s.rva);
            if (delta >= 0 && u64(delta) + size <= s.file_size) return s.file_offset + u64(delta);
        }
        throw FormatError(fmt("RVA not backed by file: %#llx, size=%llu",
                              (unsigned long long)rva, (unsigned long long)size));
    }

    std::vector<Span> find_resource(const char* target_ascii) const {
        std::vector<Span> out;
        if (!resource_rva) return out;
        u64 root = offset(resource_rva, resource_size);
        Span tree = checked(data, root, resource_size);
        std::set<u64> active;
        walk(tree, 0, 0, false, target_ascii, std::strlen(target_ascii), active, out);
        return out;
    }

private:
    void walk(Span tree, u64 rel, int depth, bool matched, const char* want, size_t want_len,
              std::set<u64>& active, std::vector<Span>& out) const {
        if (active.count(rel) || depth > 8) throw FormatError("cyclic or excessively deep resource tree");
        active.insert(rel);
        u32 n = u32(rd16(tree, rel + 12)) + rd16(tree, rel + 14);
        for (u32 i = 0; i < n; ++i) {
            u32 name = rd32(tree, rel + 16 + 8ull * i), child = rd32(tree, rel + 20 + 8ull * i);
            bool is_match = false;
            if (name & 0x80000000u) {
                u64 o = name & 0x7fffffffu;
                u16 len = rd16(tree, o);
                Span label = checked(tree, o + 2, u64(len) * 2);
                is_match = (len == want_len);
                for (size_t j = 0; is_match && j < want_len; ++j)
                    is_match = (label.p[2 * j] == u8(want[j]) && label.p[2 * j + 1] == 0);
            }
            if (child & 0x80000000u) {
                walk(tree, child & 0x7fffffffu, depth + 1, matched || is_match, want, want_len, active, out);
            } else {
                u32 rva = rd32(tree, child), size = rd32(tree, u64(child) + 4);
                rd32(tree, u64(child) + 12);
                u64 off = offset(rva, size);
                if (matched || is_match) out.push_back({data.p + off, size});
            }
        }
        active.erase(rel);
    }
};

// ---- Weight record map --------------------------------------------------------------

using RecordMap = std::map<std::string, Span>;

RecordMap parse_weights(Span data) {
    u64 total = rd64(data, 0);
    if (total != data.n)
        throw FormatError(fmt("weight map size mismatch: %llu != %llu",
                              (unsigned long long)total, (unsigned long long)data.n));
    u64 p = 8;
    RecordMap records;
    while (p < total) {
        u64 name_size = rd64(data, p);
        p += 8;
        if (!(0 < name_size && name_size <= 4096)) throw FormatError("invalid weight name length");
        Span nb = checked(data, p, name_size);
        std::string name(reinterpret_cast<const char*>(nb.p), size_t(nb.n));
        if (records.count(name)) throw FormatError("duplicate weight name: " + name);
        p += name_size;
        u64 outer_size = rd64(data, p);
        p += 8;
        Span body = checked(data, p, outer_size);
        u64 inner_size = rd64(body, 0), raw_size = rd64(body, 8);
        u32 device = rd32(body, 16);
        if (inner_size != outer_size) throw FormatError(name + ": inner/outer sizes differ");
        if (!raw_size || device > 1)
            throw FormatError(fmt("%s: empty data or non-host device %u", name.c_str(), device));
        Span payload = checked(body, 20, raw_size);
        u64 ndim = rd64(body, add(28, raw_size));
        if (ndim > 32) throw FormatError(fmt("%s: implausible ndim %llu", name.c_str(), (unsigned long long)ndim));
        checked(body, add(36, raw_size), 4 * ndim);
        if (36 + raw_size + 4 * ndim != inner_size) throw FormatError(name + ": trailing metadata mismatch");
        records[name] = payload;
        p += outer_size;
    }
    if (p != total) throw FormatError("weight map did not end at resource boundary");
    return records;
}

Span require_record(const RecordMap& rec, const std::string& name, u64 min_bytes = 0) {
    auto it = rec.find(name);
    if (it == rec.end()) throw Failure("missing weight record: " + name);
    if (it->second.n < min_bytes)
        throw Failure(fmt("%s: record too small (%llu < %llu)",
                          name.c_str(), (unsigned long long)it->second.n, (unsigned long long)min_bytes));
    return it->second;
}

// ---- Exact FP8 E4M3 -> FP16 LUT & FP16 -> FP32 -------------------------------------

std::array<u16, 256> build_e4m3_lut() {
    std::array<u16, 256> lut{};
    static const u16 sub_exp[8] = {0, 6, 7, 7, 8, 8, 8, 8};
    static const u16 sub_mant[8] = {0, 0, 0, 512, 0, 256, 512, 768};
    for (int code = 0; code < 256; ++code) {
        u16 e = u16((code >> 3) & 15);
        u16 m = u16(code & 7);
        u16 s = u16((code >> 7) & 1);
        if (e == 15 && m == 7) {
            lut[code] = 0x7E00;  // matches pack_b580_weights.py
        } else if (e == 0 && m == 0) {
            lut[code] = u16(s << 15);
        } else if (e == 0) {
            lut[code] = u16((s << 15) | (sub_exp[m] << 10) | sub_mant[m]);
        } else {
            lut[code] = u16((s << 15) | ((e + 8) << 10) | (m << 7));
        }
    }
    return lut;
}
static const std::array<u16, 256> kE4m3Lut = build_e4m3_lut();

u32 fp16_to_fp32_bits(u16 h) {
    u32 s = (u32(h) & 0x8000u) << 16;
    u32 e = (h >> 10) & 0x1Fu;
    u32 m = h & 0x3FFu;
    if (e == 0) {
        if (m == 0) return s;
        e = 113;
        while ((m & 0x400u) == 0) {
            m <<= 1;
            --e;
        }
        m &= 0x3FFu;
        return s | (e << 23) | (m << 13);
    }
    if (e == 31) return s | 0x7F800000u | (m << 13);
    return s | ((e + 112) << 23) | (m << 13);
}

// ---- Deswizzle & layout transforms --------------------------------------------------

std::vector<u8> deswizzle_swin_to_fp16(const u8* region, int N, int K, int inner) {
    std::vector<u8> out(size_t(N) * size_t(K) * 2);
    for (int n = 0; n < N; ++n) {
        int t = n / 16;
        int n_in = t % inner;
        int n_out = t / inner;
        int half = (n % 16) / 8;
        int n8 = n % 8;
        for (int k = 0; k < K; ++k) {
            int k32 = k / 32;
            int kmod32 = k % 32;
            int kmod8 = k % 8;
            size_t si = size_t(n_in) * 512 + size_t(k32) * 512 * inner + size_t(n_out) * 512 * inner * (K / 32) +
                        size_t(4 * n8 + kmod8 / 2) * 16 + size_t(half) * 8 + size_t(2 * (kmod32 / 8) + (k & 1));
            store_u16(out.data() + (size_t(n) * K + k) * 2, kE4m3Lut[region[si]]);
        }
    }
    return out;
}

struct TileRange {
    size_t start, end;
    int N, K;
};

void apply_tile_ranges(std::vector<u8>& blob, const std::vector<TileRange>& ranges) {
    for (const auto& r : ranges) {
        if (r.end > blob.size() || (r.end - r.start) != size_t(r.N) * size_t(r.K) * 2)
            throw Failure("tile_transform range mismatch");
        std::vector<u8> tmp(r.end - r.start);
        const int k_tiles = r.K / 16;
        const u8* src = blob.data() + r.start;
        for (int n = 0; n < r.N; ++n) {
            for (int k = 0; k < r.K; ++k) {
                size_t dst_idx = (size_t(n / 16) * k_tiles + size_t(k / 16)) * 256 + size_t(n % 16) * 16 + size_t(k % 16);
                size_t src_idx = size_t(n) * r.K + k;
                tmp[dst_idx * 2] = src[src_idx * 2];
                tmp[dst_idx * 2 + 1] = src[src_idx * 2 + 1];
            }
        }
        std::memcpy(blob.data() + r.start, tmp.data(), tmp.size());
    }
}

void align_append(std::vector<u8>& dst, const u8* p, size_t n) {
    size_t off = (dst.size() + 255) & ~size_t(255);
    dst.resize(off, 0);
    dst.insert(dst.end(), p, p + n);
}

void align_append(std::vector<u8>& dst, const std::vector<u8>& v) {
    align_append(dst, v.data(), v.size());
}

std::vector<u8> canonical_attn_pos_bias_f32(const u8* bias_fp16, int heads) {
    std::vector<u8> out(size_t(heads) * 4096 * 4);
    for (int h = 0; h < heads; ++h) {
        const u8* hb = bias_fp16 + size_t(h) * 4096 * 2;
        for (int i = 0; i < 64; ++i) {
            for (int j = 0; j < 64; ++j) {
                int si = (4 * (i / 16) + j / 16) * 256 + (4 * (i % 8) + (j % 8) / 2) * 8 + (j & 1) +
                         ((i % 16) / 8) * 2 + ((j % 16) / 8) * 4;
                u16 hv = load_u16(hb + size_t(si) * 2);
                u32 fv = fp16_to_fp32_bits(hv);
                store_u32(out.data() + (size_t(h) * 4096 + size_t(i) * 64 + j) * 4, fv);
            }
        }
    }
    return out;
}

void apply_transpose16(std::vector<u8>& buf, size_t word_off, size_t word_count) {
    if ((word_off + word_count) * 2 > buf.size() || word_count % 256 != 0)
        throw Failure("invalid transpose16 bounds");
    u8* base = buf.data() + word_off * 2;
    size_t blocks = word_count / 256;
    u8 tmp[512];
    for (size_t b = 0; b < blocks; ++b) {
        u8* blk = base + b * 512;
        for (int r = 0; r < 16; ++r) {
            for (int c = 0; c < 16; ++c) {
                size_t s = size_t(c) * 16 + r;
                size_t d = size_t(r) * 16 + c;
                tmp[d * 2] = blk[s * 2];
                tmp[d * 2 + 1] = blk[s * 2 + 1];
            }
        }
        std::memcpy(blk, tmp, 512);
    }
}

void apply_tile256(std::vector<u8>& buf, size_t word_off, size_t word_count) {
    if (word_count != 65536 || (word_off + word_count) * 2 > buf.size())
        throw Failure("invalid tile256 bounds");
    const u8* src = buf.data() + word_off * 2;
    std::vector<u8> tmp(65536 * 2);
    for (int a = 0; a < 16; ++a) {
        for (int b = 0; b < 16; ++b) {
            for (int c = 0; c < 16; ++c) {
                for (int d = 0; d < 16; ++d) {
                    size_t si = ((size_t(a) * 16 + b) * 16 + c) * 16 + d;
                    size_t di = ((size_t(a) * 16 + c) * 16 + b) * 16 + d;
                    tmp[di * 2] = src[si * 2];
                    tmp[di * 2 + 1] = src[si * 2 + 1];
                }
            }
        }
    }
    std::memcpy(buf.data() + word_off * 2, tmp.data(), tmp.size());
}

void apply_ioport_0_transpose(std::vector<u8>& buf) {
    static const std::pair<size_t, size_t> regions[] = {
        {0, 4096}, {4096, 4096}, {8832, 3072}, {16128, 1024}, {8192, 512}};
    for (auto [off, cnt] : regions) apply_transpose16(buf, off, cnt);
}

void apply_swin_edge_transpose(std::vector<u8>& buf) {
    static const std::pair<size_t, size_t> regions[] = {
        {9344, 4096}, {5248, 4096}, {13440, 3072}, {0, 1024}};
    for (auto [off, cnt] : regions) apply_transpose16(buf, off, cnt);
}

void append_tail_mma(std::vector<u8>& buf) {
    if (buf.size() != 35456) throw Failure(fmt("unexpected ioport post size for tail_mma: %zu", buf.size()));
    std::vector<u8> tail(1024, 0);
    for (int t = 0; t < 2; ++t) {
        for (int n = 0; n < 4; ++n) {
            for (int k = 0; k < 16; ++k) {
                size_t si = 17024 + size_t(n) * 32 + size_t(t) * 16 + k;
                size_t di = size_t(t) * 256 + size_t(n) * 16 + k;
                tail[di * 2] = buf[si * 2];
                tail[di * 2 + 1] = buf[si * 2 + 1];
            }
        }
    }
    buf.insert(buf.end(), tail.begin(), tail.end());
}

// ---- Swin / Ioport region descriptions ----------------------------------------------

enum class RegKind { Matrix, Raw, InputLift, OutProject };
struct RegionDesc {
    std::string role;
    size_t start, end;
    int N, K, inner;
    RegKind kind;
};

std::vector<RegionDesc> swin_regions(int C, int heads, int c_in, int c_out) {
    int H = 4 * C;
    std::vector<RegionDesc> out;
    size_t off = 0;
    auto add = [&](const char* name, size_t sz, int N, int K, int inner, RegKind k) {
        out.push_back({name, off, off + sz, N, K, inner, k});
        off += sz;
    };
    if (heads == 1) {
        add("mlp_expand", size_t(C) * H, H, C, H / 16, RegKind::Matrix);
        add("mlp_contract", size_t(C) * H, C, H, C / 16, RegKind::Matrix);
    } else {
        add("mlp_expand", size_t(C) * H, H, C, (H / heads) / 16, RegKind::Matrix);
        add("mlp_mid", size_t(C) * H / heads, C, H / heads, (C / heads) / 16, RegKind::Matrix);
        add("mlp_contract", size_t(C) * C, C, C, C / 16, RegKind::Matrix);
    }
    size_t resample = (c_in != 0 && c_in != c_out) ? size_t(c_in) * size_t(c_out) : 0;
    bool up = (resample > 0) && (c_out < c_in);
    if (up) add("resample", resample, c_out, c_in, c_out / 16, RegKind::Matrix);
    add("residual_scale", size_t(2 * C + 32), 0, 0, 0, RegKind::Raw);
    if (up) add("upsample_gain", size_t(C == 32 ? 2 * C : 2 * C - 32), 0, 0, 0, RegKind::Raw);
    add("qkv", size_t(3) * C * C, 3 * C, C, (3 * C) / 16, RegKind::Matrix);
    add("attn_pos_bias", size_t(heads) * 8192, 0, 0, 0, RegKind::Raw);
    add("scalars_b", size_t(std::max(16, 4 * heads)), 0, 0, 0, RegKind::Raw);
    add("attn_out_proj", size_t(C) * C, C, C, C / 16, RegKind::Matrix);
    if (resample > 0 && !up) {
        add("attn_residual_scale", size_t(2 * C), 0, 0, 0, RegKind::Raw);
        add("resample", resample, c_out, c_in, c_out / 16, RegKind::Matrix);
        if (C == 32) add("tail", 16, 0, 0, 0, RegKind::Raw);
    } else {
        add("attn_residual_scale", size_t(2 * C + 16), 0, 0, 0, RegKind::Raw);
    }
    return out;
}

std::vector<RegionDesc> pre_regions() {
    return {
        {"mlp_expand", 0, 4096, 128, 32, 8, RegKind::Matrix},
        {"mlp_contract", 4096, 8192, 32, 128, 2, RegKind::Matrix},
        {"input_lift", 8208, 9232, 32, 16, 0, RegKind::InputLift},
        {"residual_scale", 9232, 9312, 0, 0, 0, RegKind::Raw},
        {"qkv", 9312, 12384, 96, 32, 6, RegKind::Matrix},
        {"attn_pos_bias", 12384, 20576, 0, 0, 0, RegKind::Raw},
        {"scalars_b", 20576, 20592, 0, 0, 0, RegKind::Raw},
        {"attn_out_proj", 20592, 21616, 32, 32, 2, RegKind::Matrix},
        {"attn_residual_scale", 21616, 21696, 0, 0, 0, RegKind::Raw},
    };
}

std::vector<RegionDesc> post_regions() {
    return {
        {"mlp_expand", 0, 4096, 128, 32, 8, RegKind::Matrix},
        {"mlp_contract", 4096, 8192, 32, 128, 2, RegKind::Matrix},
        {"residual_scale", 8208, 8272, 0, 0, 0, RegKind::Raw},
        {"main_gain", 8272, 8336, 0, 0, 0, RegKind::Raw},
        {"skip_gain", 8336, 8400, 0, 0, 0, RegKind::Raw},
        {"qkv", 8400, 11472, 96, 32, 6, RegKind::Matrix},
        {"attn_pos_bias", 11472, 19664, 0, 0, 0, RegKind::Raw},
        {"scalars_b", 19664, 19680, 0, 0, 0, RegKind::Raw},
        {"attn_out_proj", 19680, 20704, 32, 32, 2, RegKind::Matrix},
        {"attn_residual_scale", 20704, 20784, 0, 0, 0, RegKind::Raw},
        {"out_project", 20784, 21808, 16, 32, 0, RegKind::OutProject},
    };
}

// ---- Profile configuration ----------------------------------------------------------

struct ModelProfile {
    bool is_full;
    const char* resource_name;
    int post_block;
    int split_last;
    int ds_c128_block;
    int ds_c256_block;
    std::vector<std::pair<int, int>> ioport_shapes;
    std::vector<std::pair<int, int>> swin_blocks;
    std::vector<int> split_blocks;
    std::vector<int> vit_blocks;
    std::set<int> ds_set;
    std::set<int> us_set;
    std::set<int> lcol_set;
    std::set<int> edge_t16_set;
    std::set<int> finaltile_set;
    const ExpectedColdFile* expected;
    size_t expected_count;
};

ModelProfile make_full_profile() {
    ModelProfile p;
    p.is_full = true;
    p.resource_name = "WEIGHTS_HT";
    p.post_block = 70;
    p.split_last = 30;
    p.ds_c128_block = 14;
    p.ds_c256_block = 22;
    p.ds_set = {4, 8, 14, 22};
    p.us_set = {48, 56, 62, 66};
    p.ioport_shapes = {{0, 0}, {4, 2}, {8, 4}, {14, 6}, {22, 8}, {39, 19}, {48, 22}, {56, 24}, {62, 26}, {66, 28}, {70, 30}};
    for (int b = 1; b <= 4; ++b) p.swin_blocks.push_back({b, 32});
    for (int b = 5; b <= 8; ++b) p.swin_blocks.push_back({b, 64});
    for (int b = 9; b <= 14; ++b) p.swin_blocks.push_back({b, 128});
    for (int b = 15; b <= 22; ++b) p.swin_blocks.push_back({b, 256});
    for (int b = 48; b <= 55; ++b) p.swin_blocks.push_back({b, 256});
    for (int b = 56; b <= 61; ++b) p.swin_blocks.push_back({b, 128});
    for (int b = 62; b <= 65; ++b) p.swin_blocks.push_back({b, 64});
    for (int b = 66; b <= 69; ++b) p.swin_blocks.push_back({b, 32});
    for (int b = 23; b <= 30; ++b) p.split_blocks.push_back(b);
    for (int b = 40; b <= 47; ++b) p.split_blocks.push_back(b);
    for (int b = 31; b <= 38; ++b) p.vit_blocks.push_back(b);
    p.lcol_set = {1, 2, 3, 67, 68, 69};
    p.edge_t16_set = {4, 66};
    p.finaltile_set = {15, 16, 17, 18, 19, 20, 21, 48, 49, 50, 51, 52, 53, 54, 55};
    p.expected = kExpectedFull;
    p.expected_count = kExpectedFullCount;
    return p;
}

ModelProfile make_small_profile() {
    ModelProfile p;
    p.is_full = false;
    p.resource_name = "WEIGHTS_CC_SMALL_FP8";
    p.post_block = 30;
    p.split_last = 10;
    p.ds_c128_block = 6;
    p.ds_c256_block = 8;
    p.ds_set = {2, 4, 6, 8};
    p.us_set = {22, 24, 26, 28};
    p.ioport_shapes = {{0, 0}, {2, 2}, {4, 4}, {6, 6}, {8, 8}, {19, 19}, {22, 22}, {24, 24}, {26, 26}, {28, 28}, {30, 30}};
    p.swin_blocks = {{1, 32}, {2, 32}, {3, 64}, {4, 64}, {5, 128}, {6, 128}, {7, 256}, {8, 256},
                     {22, 256}, {23, 256}, {24, 128}, {25, 128}, {26, 64}, {27, 64}, {28, 32}, {29, 32}};
    p.split_blocks = {9, 10, 20, 21};
    for (int b = 11; b <= 18; ++b) p.vit_blocks.push_back(b);
    p.lcol_set = {1, 29};
    p.edge_t16_set = {2, 28};
    p.finaltile_set = {7, 22, 23};
    p.expected = kExpectedSmall;
    p.expected_count = kExpectedSmallCount;
    return p;
}

int shape_width(int shape_block) {
    switch (shape_block) {
    case 0: case 2: case 28: case 30: return 32;
    case 4: case 26: return 64;
    case 6: case 24: return 128;
    case 8: case 22: return 256;
    case 19: return 512;
    default: throw Failure("unknown shape_block");
    }
}

// ---- Family packers -----------------------------------------------------------------

std::pair<std::vector<u8>, std::vector<u8>> pack_ioport(const RecordMap& rec, int block, int shape_block) {
    int C = shape_width(shape_block);
    Span payload = require_record(rec, fmt("block%d.layer0.layer", block));

    std::vector<RegionDesc> regs;
    if (shape_block == 0) {
        regs = pre_regions();
    } else if (shape_block == 30) {
        regs = post_regions();
    } else if (shape_block == 19) {
        regs = {{"weight", 0, 524288, 512, 1024, 32, RegKind::Matrix},
                {"skip_weight", 524288, 525312, 0, 0, 0, RegKind::Raw}};
    } else {
        int ci = (shape_block == 2 || shape_block == 4 || shape_block == 6 || shape_block == 8) ? C : 2 * C;
        int co = (shape_block == 2 || shape_block == 4 || shape_block == 6 || shape_block == 8) ? 2 * C : C;
        regs = swin_regions(C, C / 32, ci, co);
    }

    std::vector<u8> blob;
    std::map<std::string, std::vector<u8>> parts;

    for (const auto& r : regs) {
        if (r.role == "tail") continue;
        if (r.end > payload.n) throw Failure(fmt("block%d.layer0.%s past record end", block, r.role.c_str()));
        const u8* src = payload.p + r.start;
        size_t len = r.end - r.start;
        std::vector<u8> data;
        if (r.kind == RegKind::Matrix) {
            data = deswizzle_swin_to_fp16(src, r.N, r.K, r.inner);
        } else if (r.kind == RegKind::OutProject) {
            data.resize(16 * 32 * 2);
            for (int n = 0; n < 16; ++n) {
                for (int k = 0; k < 32; ++k) {
                    int si = (k / 16) * 256 + 32 * (n % 8) + 8 * ((k % 8) / 2) + 4 * (n / 8) + (k % 2) +
                             2 * ((k % 16) / 8);
                    store_u16(data.data() + (size_t(n) * 32 + k) * 2, load_u16(src + size_t(si) * 2));
                }
            }
        } else if (r.kind == RegKind::InputLift) {
            data.resize(32 * 16 * 2);
            for (int n = 0; n < 32; ++n) {
                for (int k = 0; k < 16; ++k) {
                    int si = (n / 16) * 256 + 32 * (n % 8) + 8 * ((k % 8) / 2) + 4 * ((n / 8) % 2) + (k % 2) +
                             2 * (k / 8);
                    store_u16(data.data() + (size_t(n) * 16 + k) * 2, load_u16(src + size_t(si) * 2));
                }
            }
        } else {
            data.assign(src, src + len);
        }
        align_append(blob, data);
        parts[r.role] = std::move(data);
    }

    std::vector<u8> aux;
    if (shape_block != 19) {
        const auto& rs = parts.at("residual_scale");
        bool prefix_zero = true;
        for (int i = 0; i < 8; ++i)
            if (load_u16(rs.data() + i * 2) != 0) prefix_zero = false;
        size_t rbase = prefix_zero ? 8 : 0;

        if (shape_block == 0 || shape_block == 30) {
            std::vector<u8> norm(16 + size_t(C) * 2 + 16, 0);
            std::memcpy(norm.data() + 16, rs.data() + rbase * 2, size_t(C) * 2);
            align_append(blob, norm);
        }
        if (shape_block == 22 || shape_block == 24 || shape_block == 26 || shape_block == 28) {
            const auto& ug = parts.at("upsample_gain");
            std::vector<u8> gain;
            if (C > 32) gain.insert(gain.end(), rs.begin() + size_t(C) * 2, rs.begin() + size_t(C + 16) * 2);
            gain.insert(gain.end(), ug.begin(), ug.end());
            if (gain.size() != size_t(C) * 2) throw Failure("upsample blend_gain size mismatch");
            align_append(blob, gain);
        }
        if (shape_block == 30) {
            const auto& sg = parts.at("skip_gain");
            const auto& mg = parts.at("main_gain");
            std::vector<u8> bg;
            bg.insert(bg.end(), sg.begin(), sg.end());
            bg.insert(bg.end(), mg.begin(), mg.end());
            align_append(blob, bg);
        }

        const auto& bias = parts.at("attn_pos_bias");
        const auto& sc = parts.at("scalars_b");
        aux = canonical_attn_pos_bias_f32(bias.data(), C / 32);
        aux.insert(aux.end(), sc.begin(), sc.end());
    }

    std::vector<TileRange> ranges;
    switch (shape_block) {
    case 0: ranges = {{0, 8192, 128, 32}, {8192, 16384, 32, 128}, {17664, 23808, 96, 32}, {32256, 34304, 32, 32}}; break;
    case 30: ranges = {{0, 8192, 128, 32}, {8192, 16384, 32, 128}, {17152, 23296, 96, 32}, {31744, 33792, 32, 32}}; break;
    case 19: ranges = {{0, 1048576, 512, 1024}}; break;
    case 2: ranges = {{33536, 37632, 64, 32}}; break;
    case 4: ranges = {{107264, 123648, 128, 64}}; break;
    case 6: ranges = {{361472, 427008, 256, 128}}; break;
    case 8: ranges = {{1312256, 1574400, 512, 256}}; break;
    case 22: ranges = {{720896, 983040, 256, 512}}; break;
    case 24: ranges = {{196608, 262144, 128, 256}}; break;
    case 26: ranges = {{57344, 73728, 64, 128}}; break;
    case 28: ranges = {{16384, 20480, 32, 64}}; break;
    }
    apply_tile_ranges(blob, ranges);
    if (aux.empty()) aux.assign(4, 0);
    return {std::move(blob), std::move(aux)};
}

std::pair<std::vector<u8>, std::vector<u8>> pack_swin(const RecordMap& rec, const ModelProfile& prof, int block, int c) {
    int ci = c, co = c;
    if (prof.ds_set.count(block)) {
        co = 2 * c;
    } else if (prof.us_set.count(block)) {
        ci = 2 * c;
    }
    Span raw = require_record(rec, fmt("block%d.layer0.layer", block));
    auto regs = swin_regions(c, c / 32, ci, co);
    std::map<std::string, RegionDesc> by_role;
    for (const auto& r : regs) by_role[r.role] = r;

    static const char* const roles[] = {
        "attn_out_proj", "attn_pos_bias", "attn_residual_scale", "mlp_contract",
        "mlp_expand",    "mlp_mid",       "qkv",                 "residual_scale", "scalars_b"};

    std::vector<u8> pack;
    std::vector<u8> pos_bias, scalars_b;
    for (const char* role : roles) {
        if (c == 32 && std::strcmp(role, "mlp_mid") == 0) continue;
        const auto& r = by_role.at(role);
        if (r.end > raw.n) throw Failure(fmt("swin block%d role %s past record", block, role));
        std::vector<u8> data;
        if (r.kind == RegKind::Matrix) {
            data = deswizzle_swin_to_fp16(raw.p + r.start, r.N, r.K, r.inner);
        } else {
            data.assign(raw.p + r.start, raw.p + r.end);
            if (std::strcmp(role, "attn_pos_bias") == 0) pos_bias = data;
            if (std::strcmp(role, "scalars_b") == 0) scalars_b = data;
        }
        align_append(pack, data);
    }

    std::vector<u8> aux = canonical_attn_pos_bias_f32(pos_bias.data(), c / 32);
    aux.insert(aux.end(), scalars_b.begin(), scalars_b.end());

    std::vector<TileRange> ranges;
    if (c == 32) {
        ranges = {{0, 2048, 32, 32}, {10496, 18688, 32, 128}, {18688, 26880, 128, 32}, {26880, 33024, 96, 32}};
    } else if (c == 64) {
        ranges = {{0, 8192, 64, 64}, {24832, 33024, 64, 64}, {33024, 65792, 256, 64}, {82176, 106752, 192, 64}};
    } else if (c == 128 && block == prof.ds_c128_block) {
        ranges = {{0, 32768, 128, 128}, {65792, 98560, 128, 128}, {98560, 229632, 512, 128}, {262400, 360704, 384, 128}};
    } else if (c == 128) {
        ranges = {{0, 32768, 128, 128}, {66048, 98816, 128, 128}, {98816, 229888, 512, 128}, {262656, 360960, 384, 128}};
    } else if (c == 256 && block == prof.ds_c256_block) {
        ranges = {{197120, 328192, 256, 256}, {328192, 852480, 1024, 256}};
    } else if (c == 256) {
        ranges = {{197376, 328448, 256, 256}, {328448, 852736, 1024, 256}};
    } else {
        throw Failure("unsupported swin width");
    }
    apply_tile_ranges(pack, ranges);
    return {std::move(pack), std::move(aux)};
}

inline size_t bits_field(size_t x, const int* pos, size_t npos) {
    size_t v = 0;
    for (size_t b = 0; b < npos; ++b) v |= ((x >> b) & 1u) << pos[b];
    return v;
}

std::vector<u8> deswizzle_matrix_map_fp16(Span raw, int N, int K) {
    u64 need = u64(N) * u64(K);
    if (raw.n < need) throw Failure("matrix_map past record");
    std::vector<u8> out(size_t(need) * 2);
    const int n_tiles = N / 16;
    for (int n = 0; n < N; ++n) {
        int lane_n = 4 * (n % 8);
        int half_bit = ((n % 16) / 8) * 8;
        int n16 = n / 16;
        for (int k = 0; k < K; ++k) {
            int lane = lane_n + (k % 8) / 2;
            int byte = 2 * ((k % 32) / 8) + (k & 1);
            size_t si = size_t((k / 32) * n_tiles + n16) * 512 + size_t(lane) * 16 + size_t(half_bit) + size_t(byte);
            store_u16(out.data() + (size_t(n) * K + k) * 2, kE4m3Lut[raw.p[si]]);
        }
    }
    return out;
}

std::pair<std::vector<u8>, std::vector<u8>> pack_split16(const RecordMap& rec, const ModelProfile& prof, int block) {
    std::vector<u8> packed;
    Span raw0 = require_record(rec, fmt("block%d.layer0.layer", block), 524288);

    // amap: [8][64][512] -> 262144 u16 (524288 B)
    static const int p_ga[] = {11, 12, 13};
    static const int p_ra[] = {3, 6, 7, 8, 9, 10};
    static const int p_ka[] = {0, 4, 5, 1, 2, 14, 15, 16, 17};
    std::vector<u8> a(8ull * 64 * 512 * 2);
    for (int g = 0; g < 8; ++g) {
        size_t gb = bits_field(g, p_ga, 3);
        for (int r = 0; r < 64; ++r) {
            size_t grb = gb | bits_field(r, p_ra, 6);
            for (int k = 0; k < 512; ++k) {
                size_t si = grb | bits_field(k, p_ka, 9);
                size_t di = (size_t(g) * 64 + r) * 512 + k;
                store_u16(a.data() + di * 2, kE4m3Lut[raw0.p[si]]);
            }
        }
    }
    align_append(packed, a);

    // q0: [8][256][64] -> 131072 u16 (262144 B)
    static const int p_r2[] = {1, 0, 4, 5, 2, 13};
    static const int p_j[] = {6, 3, 9, 7, 8, 10, 11, 12};
    std::vector<u8> q0(8ull * 256 * 64 * 2);
    for (int g = 0; g < 8; ++g) {
        size_t base = 262144 + size_t(g) * 16384;
        for (int j = 0; j < 256; ++j) {
            size_t jb = bits_field(j, p_j, 8);
            for (int r2 = 0; r2 < 64; ++r2) {
                size_t si = base + (jb | bits_field(r2, p_r2, 6));
                size_t di = (size_t(g) * 256 + j) * 64 + r2;
                store_u16(q0.data() + di * 2, kE4m3Lut[raw0.p[si]]);
            }
        }
    }
    align_append(packed, q0);

    // q2: [8][64][256] -> 131072 u16 (262144 B)
    static const int p_j2[] = {0, 1, 2, 4, 5, 11, 12, 13};
    static const int p_n[] = {6, 7, 8, 3, 9, 10};
    std::vector<u8> q2(8ull * 64 * 256 * 2);
    for (int g = 0; g < 8; ++g) {
        size_t base = 393216 + size_t(g) * 16384;
        for (int n = 0; n < 64; ++n) {
            size_t nb = bits_field(n, p_n, 6);
            for (int j2 = 0; j2 < 256; ++j2) {
                size_t si = base + (nb | bits_field(j2, p_j2, 8));
                size_t di = (size_t(g) * 64 + n) * 256 + j2;
                store_u16(q2.data() + di * 2, kE4m3Lut[raw0.p[si]]);
            }
        }
    }
    align_append(packed, q2);

    std::vector<u8> auxiliary;
    const std::pair<int, int> layers[3] = {{1, 512}, {2, 1536}, {3, 512}};
    for (auto [layer, N] : layers) {
        Span raw = require_record(rec, fmt("block%d.layer%d.layer", block, layer));
        align_append(packed, deswizzle_matrix_map_fp16(raw, N, 512));
        if (layer != 2) {
            if (u64(N) * 512 + 1024 > raw.n) throw Failure("split16 skip_weight out of bounds");
            align_append(packed, raw.p + size_t(N) * 512, 1024);
        } else {
            if (raw.n < 917568) throw Failure("split16 qkv attn record too small");
            const u8* raw_bias = raw.p + 786432;
            const u8* raw_tail = raw.p + 917504;
            auxiliary.resize(size_t(16) * 64 * 64 * 4 + 64);
            for (int h = 0; h < 16; ++h) {
                for (int i = 0; i < 64; ++i) {
                    for (int j = 0; j < 64; ++j) {
                        int lane = 4 * (i % 8) + (j % 8) / 2;
                        int sl = (j % 2) | (((i % 16) / 8) << 1) | (((j % 16) / 8) << 2);
                        size_t idx = size_t(h) * 4096 + size_t(4 * (i / 16) + j / 16) * 256 + size_t(lane) * 8 + sl;
                        u16 hv = load_u16(raw_bias + idx * 2);
                        u32 fv = fp16_to_fp32_bits(hv);
                        size_t dst = (size_t(h) * 64 + i) * 64 + j;
                        store_u32(auxiliary.data() + dst * 4, fv);
                    }
                }
            }
            std::memcpy(auxiliary.data() + size_t(16) * 64 * 64 * 4, raw_tail, 64);
        }
    }

    if (block == prof.split_last) {
        Span raw4 = require_record(rec, fmt("block%d.layer4.layer", block), 1024 * 512);
        align_append(packed, deswizzle_matrix_map_fp16(raw4, 1024, 512));
    }

    std::vector<TileRange> ranges = {
        {0, 524288, 512, 512},
        {524288, 786432, 2048, 64},
        {786432, 1048576, 512, 256},
        {1573888, 3146752, 1536, 512},
    };
    if (block != prof.split_last) ranges.push_back({3146752, 3671040, 512, 512});
    apply_tile_ranges(packed, ranges);
    return {std::move(packed), std::move(auxiliary)};
}

std::pair<std::vector<u8>, std::vector<u8>> pack_vit(const RecordMap& rec, int block) {
    Span recs[5];
    for (int l = 0; l < 5; ++l) recs[l] = require_record(rec, fmt("block%d.layer%d.layer", block, l));

    struct VitSpec {
        int layer, N, K;
        bool qkv;
    };
    const VitSpec specs[4] = {{0, 4096, 1024, false}, {1, 1024, 4096, false}, {2, 3072, 1024, true}, {4, 1024, 1024, false}};

    std::vector<u8> pack;
    for (const auto& sp : specs) {
        const Span& raw = recs[sp.layer];
        // physical shape: (N/32, K/16, 32, 16) of u16
        std::vector<u8> part(size_t(sp.N) * size_t(sp.K) * 2);
        const int k_tiles = sp.K / 16;
        for (int r = 0; r < sp.N; ++r) {
            for (int c = 0; c < sp.K; ++c) {
                size_t si = 0;
                if (sp.qkv) {
                    int which = r / 1024;
                    int rr = r % 1024;
                    int b = (c & 1) | ((c >> 1 & 1) << 4) | ((c >> 2 & 1) << 5) | ((c >> 3 & 1) << 1) |
                            ((c >> 4 & 1) << 2) | ((rr & 1) << 6) | ((rr >> 1 & 1) << 7) | ((rr >> 2 & 1) << 8) |
                            ((rr >> 3 & 1) << 3) | ((rr >> 4 & 1) << 9);
                    int tile = (rr >> 5) | ((c >> 5) << 5);
                    si = 128 + size_t(3 * tile + which) * 1024 + size_t(b);
                } else {
                    si = size_t(c / 32) * (sp.N / 16) * 512 + size_t(r / 16) * 512 +
                         size_t(4 * (r % 8) + (c % 8) / 2) * 16 + size_t((r % 16) / 8) * 8 +
                         size_t(2 * ((c % 32) / 8) + (c & 1));
                }
                if (si >= raw.n) throw Failure("vit matrix index out of bounds");
                size_t di = (size_t(r / 32) * k_tiles + size_t(c / 16)) * 512 + size_t(r % 32) * 16 + size_t(c % 16);
                store_u16(part.data() + di * 2, kE4m3Lut[raw.p[si]]);
            }
        }
        pack.insert(pack.end(), part.begin(), part.end());
    }

    auto append_tail_skip = [&](int layer, size_t matrix_bytes) {
        const Span& r = recs[layer];
        if (r.n != matrix_bytes + 2048) throw Failure("vit skip_weight size mismatch");
        pack.insert(pack.end(), r.p + matrix_bytes, r.p + matrix_bytes + 2048);
    };
    append_tail_skip(1, size_t(1024) * 4096);
    append_tail_skip(4, size_t(1024) * 1024);

    if (recs[2].n < 128) throw Failure("vit scales missing");
    std::vector<u8> scales(recs[2].p, recs[2].p + 128);
    return {std::move(pack), std::move(scales)};
}

// ---- Profile extraction + verification + atomic commit ------------------------------

void extract_profile(Span dll_span, const ModelProfile& prof, const fs::path& out_root, const char* label) {
    Pe pe(dll_span);
    auto matches = pe.find_resource(prof.resource_name);
    if (matches.size() != 1)
        throw Failure(fmt("expected exactly one %s resource (found %zu)", prof.resource_name, matches.size()));
    RecordMap rec = parse_weights(matches[0]);

    struct EmittedFile {
        std::string filename;
        std::vector<u8> bytes;
        std::string sha256;
    };
    std::map<std::string, EmittedFile> produced;

    auto emit = [&](const std::string& suffix, std::vector<u8>&& data) {
        std::string digest = Sha256::of(data);
        std::string fn = digest + "__" + suffix;
        EmittedFile ef;
        ef.filename = fn;
        ef.bytes = std::move(data);
        ef.sha256 = digest;
        auto [it, inserted] = produced.emplace(fn, std::move(ef));
        if (!inserted) {
            if (it->second.bytes.size() != it->second.bytes.size())
                throw Failure("duplicate cold filename collision: " + fn);
        }
    };

    for (auto [block, shape] : prof.ioport_shapes) {
        auto [w, aux] = pack_ioport(rec, block, shape);
        if (block == 0) {
            apply_ioport_0_transpose(w);
            emit("ioport_0_ioport_pack.fp16.bin", std::move(w));
        } else if (block == prof.post_block) {
            append_tail_mma(w);
            emit(fmt("ioport_%d_ioport_pack_tail_mma.fp16.bin", block), std::move(w));
        } else {
            emit(fmt("ioport_%d_ioport_pack.fp16.bin", block), std::move(w));
        }
        if (block == 0 || block == prof.post_block) {
            emit("ioport_aux.f32.bin", std::move(aux));
        }
    }

    for (auto [block, c] : prof.swin_blocks) {
        auto [w, aux] = pack_swin(rec, prof, block, c);
        if (prof.lcol_set.count(block)) {
            emit(fmt("swin_%d_weights_k3_all48_lcol.fp16.bin", block), std::move(w));
        } else if (prof.edge_t16_set.count(block)) {
            apply_swin_edge_transpose(w);
            emit(fmt("swin_%d_weights.fp16.bin", block), std::move(w));
        } else if (prof.finaltile_set.count(block)) {
            apply_tile256(w, 0, 65536);
            emit(fmt("swin_%d_weights_finaltile.fp16.bin", block), std::move(w));
        } else {
            emit(fmt("swin_%d_weights.fp16.bin", block), std::move(w));
        }
        emit(fmt("c%d_aux.bin", c), std::move(aux));
    }

    for (int block : prof.split_blocks) {
        auto [w, aux] = pack_split16(rec, prof, block);
        emit(fmt("split16_b%d_weights.fp16.bin", block), std::move(w));
        emit("split16_aux.bin", std::move(aux));
    }

    for (int block : prof.vit_blocks) {
        auto [w, scales] = pack_vit(rec, block);
        emit("vit_weights.fp16.bin", std::move(w));
        emit("vit_scales.fp32.bin", std::move(scales));
    }

    Span blend = require_record(rec, fmt("block%d.layer0.blend_scale", prof.post_block));
    if (blend.n != 2) throw Failure("blend_scale size != 2");
    std::vector<u8> blend4 = {blend.p[0], blend.p[1], 0, 0};
    emit("ioport_blend_scale.fp16.bin", std::move(blend4));

    if (produced.size() != prof.expected_count) {
        throw Failure(fmt("[%s] file count mismatch: produced %zu, expected %zu",
                          label, produced.size(), prof.expected_count));
    }

    for (size_t i = 0; i < prof.expected_count; ++i) {
        const auto& exp = prof.expected[i];
        auto it = produced.find(exp.filename);
        if (it == produced.end()) {
            throw Failure(fmt("[%s] verification failed: missing %s", label, exp.filename));
        }
        if (it->second.bytes.size() != exp.bytes || it->second.sha256 != exp.sha256) {
            throw Failure(fmt("[%s] hash/size mismatch on %s (got %zu B, %s)",
                              label, exp.filename, it->second.bytes.size(), it->second.sha256.c_str()));
        }
    }

    fs::path assets_dir = out_root / label / "assets";
    fs::path cold_dir = assets_dir / "cold";
    fs::path tmp_dir = assets_dir / "cold.tmp";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir);

    for (const auto& [fn, ef] : produced) {
        fs::path fp = tmp_dir / fn;
        std::ofstream os(fp, std::ios::binary | std::ios::trunc);
        if (!os) throw Failure("cannot write " + fp.string());
        if (!ef.bytes.empty() &&
            !os.write(reinterpret_cast<const char*>(ef.bytes.data()), std::streamsize(ef.bytes.size()))) {
            throw Failure("write failed: " + fp.string());
        }
    }

    fs::remove_all(cold_dir, ec);
    fs::rename(tmp_dir, cold_dir);
    std::printf("Verified and wrote %zu %s cold buffers to %s\n",
                produced.size(), label, cold_dir.string().c_str());
}

std::vector<u8> read_dll(const fs::path& path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) throw Failure("DLL not found: " + path.string());
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) throw Failure("cannot open " + path.string());
    std::streamoff n = f.tellg();
    if (n <= 0 || n > (std::streamoff(1) << 30)) throw Failure("invalid DLL file size");
    std::vector<u8> data(static_cast<size_t>(n));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(data.data()), n)) throw Failure("cannot read " + path.string());
    return data;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        fs::path dll_path;
        fs::path out_root;
        std::wstring profile = L"both";
        for (int i = 1; i < argc; ++i) {
            std::wstring a = argv[i];
            if (a == L"--dll" && i + 1 < argc) {
                dll_path = argv[++i];
            } else if (a == L"--out" && i + 1 < argc) {
                out_root = argv[++i];
            } else if (a == L"--profile" && i + 1 < argc) {
                profile = argv[++i];
            } else {
                std::fprintf(stderr, "Usage: intel_nr_extract.exe --dll <nvngx_dlssnr.dll> --out <dir> --profile <full|small|both>\n");
                return 2;
            }
        }
        if (dll_path.empty() || out_root.empty() ||
            (profile != L"full" && profile != L"small" && profile != L"both")) {
            std::fprintf(stderr, "Usage: intel_nr_extract.exe --dll <nvngx_dlssnr.dll> --out <dir> --profile <full|small|both>\n");
            return 2;
        }

        std::vector<u8> dll = read_dll(dll_path);
        std::string sha = Sha256::of(dll);
        bool is_3109 = (sha == kDll3109);
        bool is_3108 = (sha == kDll3108A || sha == kDll3108B);
        if (!is_3109 && !is_3108) {
            std::fprintf(stderr, "ERROR: Unsupported nvngx_dlssnr.dll SHA-256: %s\n", sha.c_str());
            return 1;
        }
        if (!is_3109 && (profile == L"small" || profile == L"both")) {
            std::fprintf(stderr, "ERROR: DLL %s (310.8.0.0) only contains Full weights; nvngx_dlssnr.dll 310.9.16.0 is required for Small.\n", sha.c_str());
            return 1;
        }

        Span dll_span{dll.data(), dll.size()};
        if (profile == L"full" || profile == L"both") {
            extract_profile(dll_span, make_full_profile(), out_root, "full");
        }
        if (profile == L"small" || profile == L"both") {
            extract_profile(dll_span, make_small_profile(), out_root, "small");
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "ERROR: %s\n", e.what());
        return 1;
    }
}
