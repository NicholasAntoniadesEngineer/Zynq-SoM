#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace schgen {

struct SearchConstant {
    const char* name;
    std::uint64_t value;
    const char* basis;
};

inline constexpr SearchConstant splitmix_gamma{"splitmix_gamma", 0x9e3779b97f4a7c15ULL, "SplitMix64 increment (Steele, Lea, Flood 2014, the golden-ratio odd constant)"};
inline constexpr SearchConstant splitmix_first{"splitmix_first", 0xbf58476d1ce4e5b9ULL, "SplitMix64 first finaliser multiplier (Stafford variant 13)"};
inline constexpr SearchConstant splitmix_second{"splitmix_second", 0x94d049bb133111ebULL, "SplitMix64 second finaliser multiplier (Stafford variant 13)"};
inline constexpr SearchConstant splitmix_shift_a{"splitmix_shift_a", 30, "SplitMix64 first xor-shift (Stafford variant 13)"};
inline constexpr SearchConstant splitmix_shift_b{"splitmix_shift_b", 27, "SplitMix64 second xor-shift (Stafford variant 13)"};
inline constexpr SearchConstant splitmix_shift_c{"splitmix_shift_c", 31, "SplitMix64 final xor-shift (Stafford variant 13)"};
inline constexpr std::array splitmix_registry{splitmix_gamma, splitmix_first, splitmix_second, splitmix_shift_a, splitmix_shift_b, splitmix_shift_c};

inline std::uint64_t splitmix(std::uint64_t x) {
    x += splitmix_gamma.value;
    x = (x ^ (x >> splitmix_shift_a.value)) * splitmix_first.value;
    x = (x ^ (x >> splitmix_shift_b.value)) * splitmix_second.value;
    return x ^ (x >> splitmix_shift_c.value);
}

inline std::uint64_t seed_draw(std::uint64_t seed, std::uint64_t axis, std::uint64_t index) { return splitmix(splitmix(splitmix(seed) ^ axis) ^ index); }

inline double seed_fraction(std::uint64_t seed, std::uint64_t axis, std::uint64_t index) {
    constexpr int kept = std::numeric_limits<double>::digits;
    constexpr int word = std::numeric_limits<std::uint64_t>::digits;
    return std::ldexp(static_cast<double>(seed_draw(seed, axis, index) >> (word - kept)), -kept);
}

template <typename Item>
void seed_shuffle(std::vector<Item>& items, std::uint64_t seed, std::uint64_t axis, std::uint64_t stream) {
    if (seed == 0) return;
    const std::uint64_t mixed = seed_draw(seed, axis, stream);
    for (std::size_t at = items.size(); at > 1; --at) std::swap(items[at - 1], items[static_cast<std::size_t>(splitmix(mixed ^ at) % at)]);
}

}
