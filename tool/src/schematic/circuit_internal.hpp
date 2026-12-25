#pragma once

#include "schgen/circuit.hpp"
#include "schgen/json.hpp"

#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace schgen::circuit_detail {

inline constexpr uint32_t kCircuitMagic = 0x43524353;
inline constexpr uint32_t kCircuitVersion = 2;
inline constexpr uint32_t kHeaderBytes = 128;
inline constexpr uint32_t kCircuitRecBytes = 64;
inline constexpr uint32_t kPartRecBytes = 40;
inline constexpr uint32_t kFieldRecBytes = 8;
inline constexpr uint32_t kPinNameRecBytes = 8;
inline constexpr uint32_t kPinNumRecBytes = 4;
inline constexpr uint32_t kNetRecBytes = 16;
inline constexpr uint32_t kNetPinRecBytes = 8;
inline constexpr uint32_t kNcRecBytes = 8;
inline constexpr uint32_t kPortRecBytes = 48;
inline constexpr uint32_t kHintRecBytes = 8;
inline constexpr uint32_t kLoadRecBytes = 20;
inline constexpr uint32_t kLoadAtOffset = 16;
inline constexpr std::size_t kLoadFields = 2;
inline constexpr std::size_t kLoadFieldsAt = 3;
inline constexpr uint32_t kWaiverRecBytes = 12;
inline constexpr uint32_t kHashSlotBytes = 8;
inline constexpr uint32_t kEmptySlot = 0xFFFFFFFFu;
inline constexpr const char* kCircuitSchema = "schgen.circuit/1";

inline constexpr std::array<const char*, 8> kWaiverKinds = {
    "tp_waivers", "decap_waivers", "pull_waivers", "reset_waivers",
    "strap_waivers", "ep_waivers", "thermal_waivers", "part_rule_waivers"};

inline uint32_t fnv1a_32(std::string_view text) {
    uint32_t hash = 2166136261u;
    for (unsigned char ch : text) {
        hash ^= static_cast<uint32_t>(ch);
        hash *= 16777619u;
    }
    return hash;
}

inline uint32_t next_pow2(uint32_t value) {
    uint32_t slots = 1;
    while (slots < value) {
        slots <<= 1;
        if (slots == 0) {
            throw std::runtime_error("circuit: hash table overflow");
        }
    }
    return slots;
}

inline void poke_u32(std::vector<uint8_t>& buf, std::size_t offset, uint32_t value) {
    if (offset + 4 > buf.size()) {
        throw std::runtime_error("circuit: write past buffer end");
    }
    buf[offset] = static_cast<uint8_t>(value);
    buf[offset + 1] = static_cast<uint8_t>(value >> 8);
    buf[offset + 2] = static_cast<uint8_t>(value >> 16);
    buf[offset + 3] = static_cast<uint8_t>(value >> 24);
}

inline void poke_f64(std::vector<uint8_t>& buf, std::size_t offset, double value) {
    if (offset + 8 > buf.size()) {
        throw std::runtime_error("circuit: write past buffer end");
    }
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    for (int i = 0; i < 8; ++i) {
        buf[offset + static_cast<std::size_t>(i)] =
            static_cast<uint8_t>(bits >> (8 * i));
    }
}

inline uint32_t read_u32(const uint8_t* data, std::size_t offset, std::size_t size) {
    if (offset + 4 > size) {
        throw std::runtime_error("circuit: read past mapped file");
    }
    return static_cast<uint32_t>(data[offset])
           | (static_cast<uint32_t>(data[offset + 1]) << 8)
           | (static_cast<uint32_t>(data[offset + 2]) << 16)
           | (static_cast<uint32_t>(data[offset + 3]) << 24);
}

inline double read_f64(const uint8_t* data, std::size_t offset, std::size_t size) {
    if (offset + 8 > size) {
        throw std::runtime_error("circuit: read past mapped file");
    }
    uint64_t bits = 0;
    for (int i = 0; i < 8; ++i) {
        bits |= static_cast<uint64_t>(data[offset + static_cast<std::size_t>(i)])
                << (8 * i);
    }
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

inline const char* pool_string(const uint8_t* data, uint32_t pool_off,
                               uint32_t pool_bytes, uint32_t str_off) {
    if (str_off >= pool_bytes) {
        throw std::runtime_error("circuit: string offset out of pool");
    }
    const char* start = reinterpret_cast<const char*>(data + pool_off + str_off);
    const char* end = reinterpret_cast<const char*>(data + pool_off + pool_bytes);
    if (std::find(start, end, '\0') == end) {
        throw std::runtime_error("circuit: unterminated interned string");
    }
    return start;
}

void validate_ir_json(const JsonNode& node, const std::string& where);
CircuitSheetIr parse_sheet_ir(const JsonNode& root);
void validate_circuit_semantics(const CircuitSheetIr& sheet);

}
