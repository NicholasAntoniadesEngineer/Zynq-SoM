#include "circuit_internal.hpp"
#include "schgen/atomic_file.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace schgen {
namespace {

using namespace circuit_detail;
namespace fs = std::filesystem;

struct StringPool {
    std::vector<char> bytes;
    std::map<std::string, uint32_t> interned;

    StringPool() {
        bytes.push_back('\0');
        interned.emplace(std::string(), 0);
    }

    uint32_t intern(const std::string& text) {
        const auto it = interned.find(text);
        if (it != interned.end()) {
            return it->second;
        }
        const uint32_t offset = static_cast<uint32_t>(bytes.size());
        bytes.insert(bytes.end(), text.begin(), text.end());
        bytes.push_back('\0');
        interned.emplace(text, offset);
        return offset;
    }
};

struct CatalogLayout {
    uint32_t circuit_count = 0;
    uint32_t part_count = 0;
    uint32_t field_count = 0;
    uint32_t pinname_count = 0;
    uint32_t pinnum_count = 0;
    uint32_t net_count = 0;
    uint32_t netpin_count = 0;
    uint32_t nc_count = 0;
    uint32_t port_count = 0;
    uint32_t hint_count = 0;
    uint32_t load_count = 0;
    uint32_t waiver_count = 0;
    uint32_t hash_slots = 0;
    uint32_t circuit_off = 0;
    uint32_t part_off = 0;
    uint32_t field_off = 0;
    uint32_t pinname_off = 0;
    uint32_t pinnum_off = 0;
    uint32_t net_off = 0;
    uint32_t netpin_off = 0;
    uint32_t nc_off = 0;
    uint32_t port_off = 0;
    uint32_t hint_off = 0;
    uint32_t load_off = 0;
    uint32_t waiver_off = 0;
    uint32_t hash_off = 0;
    uint32_t pool_off = 0;
};

struct CatalogCursors {
    uint32_t part_i = 0;
    uint32_t field_i = 0;
    uint32_t pinname_i = 0;
    uint32_t pinnum_i = 0;
    uint32_t net_i = 0;
    uint32_t netpin_i = 0;
    uint32_t nc_i = 0;
    uint32_t port_i = 0;
    uint32_t hint_i = 0;
    uint32_t load_i = 0;
    uint32_t waiver_i = 0;
};

std::vector<fs::path> find_circuit_json(const fs::path& root) {
    if (!fs::exists(root) || !fs::is_directory(root)) {
        throw std::runtime_error("circuit: circuits dir missing: " + root.string());
    }
    std::vector<fs::path> paths;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_regular_file() && entry.path().filename() == "circuit.json") {
            paths.push_back(entry.path());
        }
    }
    std::sort(paths.begin(), paths.end());
    if (paths.empty()) {
        throw std::runtime_error("circuit: no circuit.json under " + root.string());
    }
    return paths;
}

std::vector<CircuitSheetIr> load_all_sheets(const std::string& circuits_dir) {
    const std::vector<fs::path> paths = find_circuit_json(fs::path(circuits_dir));
    std::vector<CircuitSheetIr> sheets;
    std::set<std::string> names;
    sheets.reserve(paths.size());
    for (const fs::path& path : paths) {
        CircuitSheetIr sheet = load_circuit_json(path);
        if (!names.insert(sheet.name).second) {
            throw std::runtime_error("circuit: duplicate sheet name '" + sheet.name + "'");
        }
        sheets.push_back(std::move(sheet));
    }
    return sheets;
}

CatalogLayout compute_catalog_layout(const std::vector<CircuitSheetIr>& sheets) {
    CatalogLayout l;
    for (const CircuitSheetIr& sheet : sheets) {
        l.part_count += static_cast<uint32_t>(sheet.parts.size());
        l.net_count += static_cast<uint32_t>(sheet.nets.size());
        l.nc_count += static_cast<uint32_t>(sheet.nc.size());
        l.port_count += static_cast<uint32_t>(sheet.port_types.size());
        l.hint_count += static_cast<uint32_t>(sheet.hints.size());
        l.load_count += static_cast<uint32_t>(sheet.loads.size());
        l.waiver_count += static_cast<uint32_t>(sheet.waivers.size());
        for (const CircuitPartIr& part : sheet.parts) {
            l.field_count += static_cast<uint32_t>(part.fields.size());
            l.pinnum_count += static_cast<uint32_t>(part.pin_numbers.size());
            for (const CircuitPinNameIr& pin_name : part.pin_names) {
                l.pinname_count += static_cast<uint32_t>(pin_name.numbers.size());
            }
        }
        for (const CircuitNetIr& net : sheet.nets) {
            l.netpin_count += static_cast<uint32_t>(net.pins.size());
        }
    }
    l.circuit_count = static_cast<uint32_t>(sheets.size());
    l.hash_slots = next_pow2(std::max(4u, l.circuit_count * 2));
    l.circuit_off = kHeaderBytes;
    l.part_off = l.circuit_off + l.circuit_count * kCircuitRecBytes;
    l.field_off = l.part_off + l.part_count * kPartRecBytes;
    l.pinname_off = l.field_off + l.field_count * kFieldRecBytes;
    l.pinnum_off = l.pinname_off + l.pinname_count * kPinNameRecBytes;
    l.net_off = l.pinnum_off + l.pinnum_count * kPinNumRecBytes;
    l.netpin_off = l.net_off + l.net_count * kNetRecBytes;
    l.nc_off = l.netpin_off + l.netpin_count * kNetPinRecBytes;
    l.port_off = l.nc_off + l.nc_count * kNcRecBytes;
    l.hint_off = l.port_off + l.port_count * kPortRecBytes;
    l.load_off = l.hint_off + l.hint_count * kHintRecBytes;
    l.waiver_off = l.load_off + l.load_count * kLoadRecBytes;
    l.hash_off = l.waiver_off + l.waiver_count * kWaiverRecBytes;
    l.pool_off = l.hash_off + l.hash_slots * kHashSlotBytes;
    return l;
}

void write_catalog_header(std::vector<uint8_t>& buf, const CatalogLayout& l) {
    poke_u32(buf, 0, kCircuitMagic);
    poke_u32(buf, 4, kCircuitVersion);
    poke_u32(buf, 8, kHeaderBytes);
    poke_u32(buf, 12, l.circuit_count);
    poke_u32(buf, 16, l.part_count);
    poke_u32(buf, 20, l.field_count);
    poke_u32(buf, 24, l.pinname_count);
    poke_u32(buf, 28, l.pinnum_count);
    poke_u32(buf, 32, l.net_count);
    poke_u32(buf, 36, l.netpin_count);
    poke_u32(buf, 40, l.nc_count);
    poke_u32(buf, 44, l.port_count);
    poke_u32(buf, 48, l.hint_count);
    poke_u32(buf, 52, l.load_count);
    poke_u32(buf, 56, l.waiver_count);
    poke_u32(buf, 60, l.hash_slots);
    poke_u32(buf, 68, l.circuit_off);
    poke_u32(buf, 72, l.part_off);
    poke_u32(buf, 76, l.field_off);
    poke_u32(buf, 80, l.pinname_off);
    poke_u32(buf, 84, l.pinnum_off);
    poke_u32(buf, 88, l.net_off);
    poke_u32(buf, 92, l.netpin_off);
    poke_u32(buf, 96, l.nc_off);
    poke_u32(buf, 100, l.port_off);
    poke_u32(buf, 104, l.hint_off);
    poke_u32(buf, 108, l.load_off);
    poke_u32(buf, 112, l.waiver_off);
    poke_u32(buf, 116, l.hash_off);
    poke_u32(buf, 120, l.pool_off);
    poke_u32(buf, 124, 0);
}

void write_part_records(std::vector<uint8_t>& buf, const CatalogLayout& l,
                        CatalogCursors& cur, StringPool& pool,
                        const std::vector<CircuitPartIr>& parts) {
    for (const CircuitPartIr& part : parts) {
        const uint32_t prec = l.part_off + cur.part_i * kPartRecBytes;
        poke_u32(buf, prec + 0, pool.intern(part.ref));
        poke_u32(buf, prec + 4, pool.intern(part.lib_id));
        poke_u32(buf, prec + 8, pool.intern(part.value));
        poke_u32(buf, prec + 12, pool.intern(part.footprint));
        poke_u32(buf, prec + 16, cur.field_i);
        poke_u32(buf, prec + 20, static_cast<uint32_t>(part.fields.size()));
        uint32_t name_rows = 0;
        for (const CircuitPinNameIr& pin_name : part.pin_names) {
            name_rows += static_cast<uint32_t>(pin_name.numbers.size());
        }
        poke_u32(buf, prec + 24, cur.pinname_i);
        poke_u32(buf, prec + 28, name_rows);
        poke_u32(buf, prec + 32, cur.pinnum_i);
        poke_u32(buf, prec + 36, static_cast<uint32_t>(part.pin_numbers.size()));
        for (const CircuitFieldIr& field : part.fields) {
            const uint32_t foff = l.field_off + cur.field_i * kFieldRecBytes;
            poke_u32(buf, foff + 0, pool.intern(field.key));
            poke_u32(buf, foff + 4, pool.intern(field.value));
            ++cur.field_i;
        }
        for (const CircuitPinNameIr& pin_name : part.pin_names) {
            for (const std::string& number : pin_name.numbers) {
                const uint32_t noff = l.pinname_off + cur.pinname_i * kPinNameRecBytes;
                poke_u32(buf, noff + 0, pool.intern(pin_name.name));
                poke_u32(buf, noff + 4, pool.intern(number));
                ++cur.pinname_i;
            }
        }
        for (const std::string& number : part.pin_numbers) {
            poke_u32(buf, l.pinnum_off + cur.pinnum_i * kPinNumRecBytes, pool.intern(number));
            ++cur.pinnum_i;
        }
        ++cur.part_i;
    }
}

void write_net_and_nc_records(std::vector<uint8_t>& buf, const CatalogLayout& l,
                              CatalogCursors& cur, StringPool& pool,
                              const CircuitSheetIr& sheet) {
    for (const CircuitNetIr& net : sheet.nets) {
        const uint32_t noff = l.net_off + cur.net_i * kNetRecBytes;
        poke_u32(buf, noff + 0, pool.intern(net.name));
        poke_u32(buf, noff + 4, pool.intern(net.net_class));
        poke_u32(buf, noff + 8, cur.netpin_i);
        poke_u32(buf, noff + 12, static_cast<uint32_t>(net.pins.size()));
        for (const CircuitPinRefIr& pin : net.pins) {
            const uint32_t poff = l.netpin_off + cur.netpin_i * kNetPinRecBytes;
            poke_u32(buf, poff + 0, pool.intern(pin.ref));
            poke_u32(buf, poff + 4, pool.intern(pin.pin));
            ++cur.netpin_i;
        }
        ++cur.net_i;
    }
    for (const CircuitPinRefIr& pin : sheet.nc) {
        const uint32_t noff = l.nc_off + cur.nc_i * kNcRecBytes;
        poke_u32(buf, noff + 0, pool.intern(pin.ref));
        poke_u32(buf, noff + 4, pool.intern(pin.pin));
        ++cur.nc_i;
    }
}

void write_port_records(std::vector<uint8_t>& buf, const CatalogLayout& l,
                        CatalogCursors& cur, StringPool& pool,
                        const std::vector<CircuitPortIr>& ports) {
    for (const CircuitPortIr& port : ports) {
        const uint32_t poff = l.port_off + cur.port_i * kPortRecBytes;
        uint32_t flags = 0;
        if (port.has_pair_with) flags |= 1u;
        if (port.has_impedance) flags |= 2u;
        if (port.has_role) flags |= 4u;
        if (port.has_bus) flags |= 8u;
        if (port.has_speed_hz) flags |= 16u;
        if (port.has_level_v) flags |= 32u;
        if (port.has_expect) flags |= 64u;
        poke_u32(buf, poff + 0, pool.intern(port.net));
        poke_u32(buf, poff + 4, pool.intern(port.kind));
        poke_u32(buf, poff + 8, pool.intern(port.has_pair_with ? port.pair_with : ""));
        poke_u32(buf, poff + 12, pool.intern(port.has_role ? port.role : ""));
        poke_u32(buf, poff + 16, pool.intern(port.has_bus ? port.bus : ""));
        poke_u32(buf, poff + 20, pool.intern(port.has_expect ? port.expect : ""));
        poke_u32(buf, poff + 24, flags);
        poke_u32(buf, poff + 28, static_cast<uint32_t>(port.impedance));
        poke_u32(buf, poff + 32, static_cast<uint32_t>(port.speed_hz));
        poke_f64(buf, poff + 36, port.level_v);
        poke_u32(buf, poff + 44, 0);
        ++cur.port_i;
    }
}

void write_misc_records(std::vector<uint8_t>& buf, const CatalogLayout& l,
                        CatalogCursors& cur, StringPool& pool,
                        const CircuitSheetIr& sheet) {
    for (const CircuitHintIr& hint : sheet.hints) {
        const uint32_t hoff = l.hint_off + cur.hint_i * kHintRecBytes;
        poke_u32(buf, hoff + 0, pool.intern(hint.net));
        poke_u32(buf, hoff + 4, pool.intern(hint.style));
        ++cur.hint_i;
    }
    for (const CircuitLoadIr& load : sheet.loads) {
        const uint32_t loff = l.load_off + cur.load_i * kLoadRecBytes;
        poke_u32(buf, loff + 0, pool.intern(load.rail));
        poke_u32(buf, loff + 4, pool.intern(load.note));
        poke_f64(buf, loff + 8, load.amps);
        poke_u32(buf, loff + kLoadAtOffset, pool.intern(load.at ? *load.at : std::string()));
        ++cur.load_i;
    }
    for (const CircuitWaiverIr& waiver : sheet.waivers) {
        const uint32_t woff = l.waiver_off + cur.waiver_i * kWaiverRecBytes;
        poke_u32(buf, woff + 0, pool.intern(waiver.kind));
        poke_u32(buf, woff + 4, pool.intern(waiver.key));
        poke_u32(buf, woff + 8, pool.intern(waiver.reason));
        ++cur.waiver_i;
    }
}

void insert_hash_slot(const std::string& name, uint32_t sheet_i, uint32_t hash_slots,
                      StringPool& pool, std::vector<uint32_t>& hash_name,
                      std::vector<uint32_t>& hash_index) {
    uint32_t slot = fnv1a_32(name) & (hash_slots - 1);
    for (uint32_t probe = 0; probe < hash_slots; ++probe) {
        if (hash_name[slot] == kEmptySlot) {
            hash_name[slot] = pool.intern(name);
            hash_index[slot] = sheet_i;
            return;
        }
        slot = (slot + 1) & (hash_slots - 1);
    }
    throw std::runtime_error("circuit: hash insert failed for " + name);
}

void write_sheet_record(std::vector<uint8_t>& buf, const CatalogLayout& l,
                        CatalogCursors& cur, StringPool& pool,
                        const CircuitSheetIr& sheet, uint32_t sheet_i,
                        std::vector<uint32_t>& hash_name, std::vector<uint32_t>& hash_index) {
    const uint32_t rec = l.circuit_off + sheet_i * kCircuitRecBytes;
    poke_u32(buf, rec + 0, pool.intern(sheet.name));
    poke_u32(buf, rec + 4, pool.intern(sheet.title));
    poke_u32(buf, rec + 8, cur.part_i);
    poke_u32(buf, rec + 12, static_cast<uint32_t>(sheet.parts.size()));
    poke_u32(buf, rec + 16, cur.net_i);
    poke_u32(buf, rec + 20, static_cast<uint32_t>(sheet.nets.size()));
    poke_u32(buf, rec + 24, cur.nc_i);
    poke_u32(buf, rec + 28, static_cast<uint32_t>(sheet.nc.size()));
    poke_u32(buf, rec + 32, cur.port_i);
    poke_u32(buf, rec + 36, static_cast<uint32_t>(sheet.port_types.size()));
    poke_u32(buf, rec + 40, cur.hint_i);
    poke_u32(buf, rec + 44, static_cast<uint32_t>(sheet.hints.size()));
    poke_u32(buf, rec + 48, cur.load_i);
    poke_u32(buf, rec + 52, static_cast<uint32_t>(sheet.loads.size()));
    poke_u32(buf, rec + 56, cur.waiver_i);
    poke_u32(buf, rec + 60, static_cast<uint32_t>(sheet.waivers.size()));
    write_part_records(buf, l, cur, pool, sheet.parts);
    write_net_and_nc_records(buf, l, cur, pool, sheet);
    write_port_records(buf, l, cur, pool, sheet.port_types);
    write_misc_records(buf, l, cur, pool, sheet);
    insert_hash_slot(sheet.name, sheet_i, l.hash_slots, pool, hash_name, hash_index);
}

}

bool compile_circuit_catalog(const std::string& circuits_dir,
                             const std::string& catalog_path) {
    try {
        const std::vector<CircuitSheetIr> sheets = load_all_sheets(circuits_dir);
        const CatalogLayout layout = compute_catalog_layout(sheets);
        std::vector<uint8_t> buf(layout.pool_off, 0);
        StringPool pool;
        write_catalog_header(buf, layout);
        CatalogCursors cur;
        std::vector<uint32_t> hash_name(layout.hash_slots, kEmptySlot);
        std::vector<uint32_t> hash_index(layout.hash_slots, kEmptySlot);
        for (uint32_t sheet_i = 0; sheet_i < layout.circuit_count; ++sheet_i) {
            write_sheet_record(buf, layout, cur, pool, sheets[sheet_i], sheet_i, hash_name, hash_index);
        }
        for (uint32_t slot = 0; slot < layout.hash_slots; ++slot) {
            poke_u32(buf, layout.hash_off + slot * kHashSlotBytes + 0, hash_name[slot]);
            poke_u32(buf, layout.hash_off + slot * kHashSlotBytes + 4, hash_index[slot]);
        }
        poke_u32(buf, 64, static_cast<uint32_t>(pool.bytes.size()));
        buf.insert(buf.end(), pool.bytes.begin(), pool.bytes.end());
        write_atomic_file(catalog_path, buf);
        return true;
    } catch (const std::exception& exc) {
        throw std::runtime_error(std::string("circuit compile failed: ") + exc.what());
    }
}

}
