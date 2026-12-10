#pragma once

template<int N>
ESIMD_INLINE simd<half,N> rounded_half(simd<half,N> value) {
    // Expose the rounded half bits before the consumer can fuse the product.
    // Restoring the sign also preserves either representation of zero.
    const auto bits=value.template bit_cast_view<Word>().read();
    simd<Word,N> magnitude=bits & Word(0x7fff);
    simd<half,N> rounded=magnitude.template bit_cast_view<half>().read();
    rounded.merge(-rounded,(bits & Word(0x8000)) != Word(0));
    return rounded;
}
