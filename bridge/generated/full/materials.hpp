#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Word = std::uint16_t;
using Words = std::vector<Word>;
constexpr int vit_rows = 288, split_rows = 1056;

template<class T> std::vector<T> read_exact(const fs::path& path, std::size_t elements) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    const auto bytes = static_cast<std::streamoff>(elements * sizeof(T));
    if (!stream || stream.tellg() != bytes)
        throw std::runtime_error("Missing or wrong-sized input: " + path.string());
    std::vector<T> result(elements);
    if (!stream.seekg(0).read(reinterpret_cast<char*>(result.data()), bytes))
        throw std::runtime_error("Read failed: " + path.string());
    return result;
}

enum class Layout { Tile16, Tile32, ColumnMajor };
struct Matrix {
    const char* name;
    std::size_t offset;
    int k, n;
    Layout layout;
};

constexpr std::array vit_matrices{
    Matrix{"expand", 0, 1024, 4096, Layout::Tile32},
    Matrix{"contract", 4194304, 4096, 1024, Layout::Tile32},
    Matrix{"qkv", 8388608, 1024, 3072, Layout::Tile32},
    Matrix{"proj", 11534336, 1024, 1024, Layout::Tile32},
};
constexpr std::array split_matrices{
    Matrix{"l0_input_projection", 0, 512, 512, Layout::Tile16},
    Matrix{"l0_expand", 262144, 64, 2048, Layout::Tile16},
    Matrix{"l0_contract", 393216, 256, 512, Layout::Tile16},
    Matrix{"l1", 524288, 512, 512, Layout::ColumnMajor},
    Matrix{"l2_qkv", 786944, 512, 1536, Layout::Tile16},
    Matrix{"l3", 1573376, 512, 512, Layout::Tile16},
};

inline std::size_t frozen_index(Matrix m, int k, int n) {
    if (m.layout == Layout::ColumnMajor)
        return m.offset + n * m.k + k;
    const int tile = m.layout == Layout::Tile32 ? 32 : 16;
    return m.offset + (n / tile) * (tile * m.k) + (k / 16) * (tile * 16)
                    + (n % tile) * 16 + k % 16;
}

// K slabs contain consecutive N16 tiles in the DPAS d16v register layout.
inline std::size_t packed_index(int width,int k,int n) {
    return (k/16)*16*width + (n/16)*256 + (k%16/2)*32 + (n%16)*2 + k%2;
}

inline Words unpack(const Words& packed, Matrix m) {
    Words frozen(packed.size());
    const int tile = m.layout == Layout::Tile32 ? 32 : 16;
    for (std::size_t i = 0; i < frozen.size(); ++i) {
        int k, n;
        if (m.layout == Layout::ColumnMajor) {
            n = static_cast<int>(i / m.k);
            k = static_cast<int>(i % m.k);
        } else {
            const int within = static_cast<int>(i % (tile * m.k));
            n = static_cast<int>(i / (tile * m.k)) * tile + within / 16 % tile;
            k = within / (tile * 16) * 16 + within % 16;
        }
        frozen[i] = packed[packed_index(m.n,k,n)];
    }
    return frozen;
}

inline Words pack(const Words& frozen, Matrix m, bool verify) {
    Words packed(std::size_t(m.k) * m.n);
    if (m.offset + packed.size() > frozen.size())
        throw std::runtime_error(std::string("Matrix exceeds asset: ") + m.name);
    for (int k = 0; k < m.k; ++k)
        for (int n = 0; n < m.n; ++n)
            packed[packed_index(m.n,k,n)] = frozen[frozen_index(m, k, n)];
    if (verify) {
        auto restored = unpack(packed, m);
        if (!std::equal(restored.begin(), restored.end(), frozen.begin() + m.offset))
            throw std::runtime_error(std::string("Weight permutation failed: ") + m.name);
        std::cout << "ROUNDTRIP " << m.name << " words=" << packed.size() << " PASS\n";
    }
    return packed;
}

constexpr const char* vit_weights[] = {
    "174bf5171d6f0f3876a8cbc226cbca97be5c07582445e0e835ce195878261ea5__vit_weights.fp16.bin",
    "f9fd532846ce826487e810429e8e97f85158affa87c8e7308a5231971fe3ced7__vit_weights.fp16.bin"
};
constexpr const char* vit_scales[] = {
    "7abe40e3c5743f47a29a8c33d85741dd5d9caef1f702ab250797a0437f4be968__vit_scales.fp32.bin",
    "9f92032ee16460dfcb7b49e8021e70819acdcae6a8fc1cf0929f8a9f3473ecd4__vit_scales.fp32.bin"
};
constexpr const char* split_weights =
    "dc46bfff4feb998bcbc318f8ab601c2e5ee9e4a9d50693c5c7518b60abfdb7b9__split16_b23_weights.fp16.bin";
constexpr const char* split_aux =
    "1dc2462076eadd13d6205bbbd237b8342b7a56d1856a1caca7fe27e78909fb73__split16_aux.bin";
constexpr std::size_t vit_weight_words = 12584960, split_weight_words = 1836032;

inline fs::path asset_root(const fs::path& project) {
    return project / "work/EXP-K6-BASELINE-20261118/K6/candidate/model/assets/cold";
}


