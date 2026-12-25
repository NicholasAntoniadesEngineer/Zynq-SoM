#include "circuit_internal.hpp"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace schgen {
namespace {

using namespace circuit_detail;

struct CatalogFile {
    int file_desc = -1;
    uint8_t* map_base = nullptr;
    std::size_t map_size = 0;
    std::string file_path;

    bool release() {
        if (map_base != nullptr) {
            if (munmap(map_base, map_size) != 0) {
                throw std::runtime_error(
                    std::string("circuit: munmap failed: ") + std::strerror(errno));
            }
            map_base = nullptr;
        }
        if (file_desc >= 0) {
            if (close(file_desc) != 0) {
                throw std::runtime_error(
                    std::string("circuit: close failed: ") + std::strerror(errno));
            }
            file_desc = -1;
        }
        map_size = 0;
        file_path.clear();
        return true;
    }
};

CatalogFile g_circuits;

struct CatalogView {
    const uint8_t* data = nullptr;
    std::size_t size = 0;
    uint32_t circuit_count = 0;
    uint32_t hash_slots = 0;
    uint32_t string_bytes = 0;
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

    std::string interned(uint32_t off) const {
        return std::string(pool_string(data, pool_off, string_bytes, off));
    }
};

CatalogView make_catalog_view(const uint8_t* data, std::size_t size) {
    CatalogView v;
    v.data = data;
    v.size = size;
    v.circuit_count = read_u32(data, 12, size);
    v.hash_slots = read_u32(data, 60, size);
    v.string_bytes = read_u32(data, 64, size);
    v.circuit_off = read_u32(data, 68, size);
    v.part_off = read_u32(data, 72, size);
    v.field_off = read_u32(data, 76, size);
    v.pinname_off = read_u32(data, 80, size);
    v.pinnum_off = read_u32(data, 84, size);
    v.net_off = read_u32(data, 88, size);
    v.netpin_off = read_u32(data, 92, size);
    v.nc_off = read_u32(data, 96, size);
    v.port_off = read_u32(data, 100, size);
    v.hint_off = read_u32(data, 104, size);
    v.load_off = read_u32(data, 108, size);
    v.waiver_off = read_u32(data, 112, size);
    v.hash_off = read_u32(data, 116, size);
    v.pool_off = read_u32(data, 120, size);
    return v;
}

void validate_header_tables(const uint8_t* data, std::size_t size,
                            uint32_t (&counts)[13], uint32_t (&offsets)[13],
                            uint32_t& pool_off, uint32_t& pool_bytes) {
    if (size < kHeaderBytes) {
        throw std::runtime_error("circuit: file shorter than header");
    }
    if (read_u32(data, 0, size) != kCircuitMagic) {
        throw std::runtime_error("circuit: bad magic");
    }
    if (read_u32(data, 4, size) != kCircuitVersion) {
        throw std::runtime_error("circuit: unsupported version");
    }
    if (read_u32(data, 8, size) != kHeaderBytes) {
        throw std::runtime_error("circuit: header size mismatch");
    }
    const uint32_t widths[] = {kCircuitRecBytes, kPartRecBytes, kFieldRecBytes,
        kPinNameRecBytes, kPinNumRecBytes, kNetRecBytes, kNetPinRecBytes,
        kNcRecBytes, kPortRecBytes, kHintRecBytes, kLoadRecBytes,
        kWaiverRecBytes, kHashSlotBytes};
    uint64_t end = kHeaderBytes;
    for (std::size_t table = 0; table < 13; ++table) {
        counts[table] = read_u32(data, 12 + table * 4, size);
        offsets[table] = read_u32(data, 68 + table * 4, size);
        if (offsets[table] != end) {
            throw std::runtime_error("circuit: inconsistent table layout");
        }
        end += static_cast<uint64_t>(counts[table]) * widths[table];
        if (end > size) throw std::runtime_error("circuit: table overruns file");
    }
    const uint32_t slots = counts[12];
    if (slots == 0 || (slots & (slots - 1)) != 0) {
        throw std::runtime_error("circuit: hash_slots must be a power of two");
    }
    pool_off = read_u32(data, 120, size);
    pool_bytes = read_u32(data, 64, size);
    if (pool_off != end || pool_bytes == 0 || end + pool_bytes > size) {
        throw std::runtime_error("circuit: invalid string pool span");
    }
}

void validate_header_ranges(const uint8_t* data, std::size_t size,
                            const uint32_t (&counts)[13], const uint32_t (&offsets)[13],
                            uint32_t pool_off, uint32_t pool_bytes) {
    auto range = [&](std::size_t record, std::size_t field, std::size_t table) {
        const uint32_t first = read_u32(data, record + field, size);
        const uint32_t count = read_u32(data, record + field + 4, size);
        if (first > counts[table] || count > counts[table] - first) {
            throw std::runtime_error("circuit: record range exceeds table");
        }
    };
    const std::size_t children[] = {1, 5, 7, 8, 9, 10, 11};
    for (std::size_t i = 0; i < counts[0]; ++i) {
        for (std::size_t j = 0; j < 7; ++j) {
            range(offsets[0] + i * kCircuitRecBytes, 8 + j * 8, children[j]);
        }
    }
    for (std::size_t i = 0; i < counts[1]; ++i) {
        for (std::size_t j = 0; j < 3; ++j) {
            range(offsets[1] + i * kPartRecBytes, 16 + j * 8, 2 + j);
        }
    }
    for (std::size_t i = 0; i < counts[5]; ++i) {
        range(offsets[5] + i * kNetRecBytes, 8, 6);
    }
    const uint32_t slots = counts[12];
    for (std::size_t i = 0; i < slots; ++i) {
        const auto record = offsets[12] + i * kHashSlotBytes;
        const auto name = read_u32(data, record, size);
        if (name == kEmptySlot) continue;
        pool_string(data, pool_off, pool_bytes, name);
        if (read_u32(data, record + 4, size) >= counts[0]) {
            throw std::runtime_error("circuit: hash index exceeds circuit table");
        }
    }
}

void validate_header(const uint8_t* data, std::size_t size) {
    uint32_t counts[13], offsets[13];
    uint32_t pool_off = 0, pool_bytes = 0;
    validate_header_tables(data, size, counts, offsets, pool_off, pool_bytes);
    validate_header_ranges(data, size, counts, offsets, pool_off, pool_bytes);
}

uint32_t lookup_sheet_index(const CatalogView& v, const std::string& name) {
    uint32_t slot = fnv1a_32(name) & (v.hash_slots - 1);
    uint32_t sheet_index = kEmptySlot;
    for (uint32_t probe = 0; probe < v.hash_slots; ++probe) {
        const uint32_t name_off = read_u32(
            v.data, v.hash_off + slot * kHashSlotBytes + 0, v.size);
        if (name_off == kEmptySlot) {
            break;
        }
        if (name == pool_string(v.data, v.pool_off, v.string_bytes, name_off)) {
            sheet_index = read_u32(v.data, v.hash_off + slot * kHashSlotBytes + 4, v.size);
            break;
        }
        slot = (slot + 1) & (v.hash_slots - 1);
    }
    if (sheet_index == kEmptySlot || sheet_index >= v.circuit_count) {
        throw std::runtime_error("unknown circuit '" + name + "'");
    }
    return sheet_index;
}

std::vector<CircuitPartIr> read_sheet_parts(const CatalogView& v, uint32_t part_index, uint32_t part_n) {
    std::vector<CircuitPartIr> parts;
    parts.reserve(part_n);
    for (uint32_t i = 0; i < part_n; ++i) {
        const uint32_t prec = v.part_off + (part_index + i) * kPartRecBytes;
        CircuitPartIr part;
        part.ref = v.interned(read_u32(v.data, prec + 0, v.size));
        part.lib_id = v.interned(read_u32(v.data, prec + 4, v.size));
        part.value = v.interned(read_u32(v.data, prec + 8, v.size));
        part.footprint = v.interned(read_u32(v.data, prec + 12, v.size));
        const uint32_t field_index = read_u32(v.data, prec + 16, v.size);
        const uint32_t field_n = read_u32(v.data, prec + 20, v.size);
        const uint32_t pinname_index = read_u32(v.data, prec + 24, v.size);
        const uint32_t pinname_n = read_u32(v.data, prec + 28, v.size);
        const uint32_t pinnum_index = read_u32(v.data, prec + 32, v.size);
        const uint32_t pinnum_n = read_u32(v.data, prec + 36, v.size);
        for (uint32_t fi = 0; fi < field_n; ++fi) {
            const uint32_t foff = v.field_off + (field_index + fi) * kFieldRecBytes;
            CircuitFieldIr field;
            field.key = v.interned(read_u32(v.data, foff + 0, v.size));
            field.value = v.interned(read_u32(v.data, foff + 4, v.size));
            part.fields.push_back(std::move(field));
        }
        for (uint32_t ni = 0; ni < pinname_n; ++ni) {
            const uint32_t noff = v.pinname_off + (pinname_index + ni) * kPinNameRecBytes;
            const std::string pname = v.interned(read_u32(v.data, noff + 0, v.size));
            const std::string pnum = v.interned(read_u32(v.data, noff + 4, v.size));
            if (part.pin_names.empty() || part.pin_names.back().name != pname) {
                CircuitPinNameIr rec;
                rec.name = pname;
                rec.numbers.push_back(pnum);
                part.pin_names.push_back(std::move(rec));
            } else {
                part.pin_names.back().numbers.push_back(pnum);
            }
        }
        for (uint32_t ni = 0; ni < pinnum_n; ++ni) {
            part.pin_numbers.push_back(v.interned(read_u32(
                v.data, v.pinnum_off + (pinnum_index + ni) * kPinNumRecBytes, v.size)));
        }
        parts.push_back(std::move(part));
    }
    return parts;
}

std::vector<CircuitNetIr> read_sheet_nets(const CatalogView& v, uint32_t net_index, uint32_t net_n) {
    std::vector<CircuitNetIr> nets;
    nets.reserve(net_n);
    for (uint32_t i = 0; i < net_n; ++i) {
        const uint32_t noff = v.net_off + (net_index + i) * kNetRecBytes;
        CircuitNetIr net;
        net.name = v.interned(read_u32(v.data, noff + 0, v.size));
        net.net_class = v.interned(read_u32(v.data, noff + 4, v.size));
        const uint32_t pin_index = read_u32(v.data, noff + 8, v.size);
        const uint32_t pin_n = read_u32(v.data, noff + 12, v.size);
        for (uint32_t pi = 0; pi < pin_n; ++pi) {
            const uint32_t poff = v.netpin_off + (pin_index + pi) * kNetPinRecBytes;
            CircuitPinRefIr pin;
            pin.ref = v.interned(read_u32(v.data, poff + 0, v.size));
            pin.pin = v.interned(read_u32(v.data, poff + 4, v.size));
            net.pins.push_back(std::move(pin));
        }
        nets.push_back(std::move(net));
    }
    return nets;
}

std::vector<CircuitPortIr> read_sheet_ports(const CatalogView& v, uint32_t port_index, uint32_t port_n) {
    std::vector<CircuitPortIr> ports;
    ports.reserve(port_n);
    for (uint32_t i = 0; i < port_n; ++i) {
        const uint32_t poff = v.port_off + (port_index + i) * kPortRecBytes;
        CircuitPortIr port;
        port.net = v.interned(read_u32(v.data, poff + 0, v.size));
        port.kind = v.interned(read_u32(v.data, poff + 4, v.size));
        port.pair_with = v.interned(read_u32(v.data, poff + 8, v.size));
        port.role = v.interned(read_u32(v.data, poff + 12, v.size));
        port.bus = v.interned(read_u32(v.data, poff + 16, v.size));
        port.expect = v.interned(read_u32(v.data, poff + 20, v.size));
        const uint32_t flags = read_u32(v.data, poff + 24, v.size);
        port.has_pair_with = (flags & 1u) != 0;
        port.has_impedance = (flags & 2u) != 0;
        port.has_role = (flags & 4u) != 0;
        port.has_bus = (flags & 8u) != 0;
        port.has_speed_hz = (flags & 16u) != 0;
        port.has_level_v = (flags & 32u) != 0;
        port.has_expect = (flags & 64u) != 0;
        port.impedance = static_cast<int32_t>(read_u32(v.data, poff + 28, v.size));
        port.speed_hz = static_cast<int32_t>(read_u32(v.data, poff + 32, v.size));
        port.level_v = read_f64(v.data, poff + 36, v.size);
        ports.push_back(std::move(port));
    }
    return ports;
}

void read_sheet_misc(const CatalogView& v, uint32_t rec, CircuitSheetIr& sheet) {
    const uint32_t nc_index = read_u32(v.data, rec + 24, v.size);
    const uint32_t nc_n = read_u32(v.data, rec + 28, v.size);
    const uint32_t hint_index = read_u32(v.data, rec + 40, v.size);
    const uint32_t hint_n = read_u32(v.data, rec + 44, v.size);
    const uint32_t load_index = read_u32(v.data, rec + 48, v.size);
    const uint32_t load_n = read_u32(v.data, rec + 52, v.size);
    const uint32_t waiver_index = read_u32(v.data, rec + 56, v.size);
    const uint32_t waiver_n = read_u32(v.data, rec + 60, v.size);
    sheet.nc.reserve(nc_n);
    for (uint32_t i = 0; i < nc_n; ++i) {
        const uint32_t noff = v.nc_off + (nc_index + i) * kNcRecBytes;
        sheet.nc.push_back({v.interned(read_u32(v.data, noff + 0, v.size)),
                            v.interned(read_u32(v.data, noff + 4, v.size))});
    }
    sheet.hints.reserve(hint_n);
    for (uint32_t i = 0; i < hint_n; ++i) {
        const uint32_t hoff = v.hint_off + (hint_index + i) * kHintRecBytes;
        sheet.hints.push_back({v.interned(read_u32(v.data, hoff + 0, v.size)),
                               v.interned(read_u32(v.data, hoff + 4, v.size))});
    }
    sheet.loads.reserve(load_n);
    for (uint32_t i = 0; i < load_n; ++i) {
        const uint32_t loff = v.load_off + (load_index + i) * kLoadRecBytes;
        CircuitLoadIr load;
        load.rail = v.interned(read_u32(v.data, loff + 0, v.size));
        load.note = v.interned(read_u32(v.data, loff + 4, v.size));
        load.amps = read_f64(v.data, loff + 8, v.size);
        std::string at = v.interned(read_u32(v.data, loff + kLoadAtOffset, v.size));
        if (!at.empty()) load.at = std::move(at);
        sheet.loads.push_back(std::move(load));
    }
    sheet.waivers.reserve(waiver_n);
    for (uint32_t i = 0; i < waiver_n; ++i) {
        const uint32_t woff = v.waiver_off + (waiver_index + i) * kWaiverRecBytes;
        sheet.waivers.push_back({v.interned(read_u32(v.data, woff + 0, v.size)),
                                 v.interned(read_u32(v.data, woff + 4, v.size)),
                                 v.interned(read_u32(v.data, woff + 8, v.size))});
    }
}

}

bool open_circuit_catalog(const std::string& catalog_path) {
    try {
        if (g_circuits.map_base != nullptr && g_circuits.file_path == catalog_path) {
            return true;
        }
        if (g_circuits.map_base != nullptr) {
            g_circuits.release();
        }
        const int fd = open(catalog_path.c_str(), O_RDONLY);
        if (fd < 0) {
            throw std::runtime_error(std::string("open failed: ") + std::strerror(errno)
                                     + " (" + catalog_path + ")");
        }
        struct stat st {};
        if (fstat(fd, &st) != 0) {
            close(fd);
            throw std::runtime_error(std::string("fstat failed: ") + std::strerror(errno));
        }
        if (st.st_size <= 0) {
            close(fd);
            throw std::runtime_error("empty circuit catalog file");
        }
        void* mapped = mmap(nullptr, static_cast<std::size_t>(st.st_size), PROT_READ,
                            MAP_PRIVATE, fd, 0);
        if (mapped == MAP_FAILED) {
            close(fd);
            throw std::runtime_error(std::string("mmap failed: ") + std::strerror(errno));
        }
        g_circuits.file_desc = fd;
        g_circuits.map_base = static_cast<uint8_t*>(mapped);
        g_circuits.map_size = static_cast<std::size_t>(st.st_size);
        g_circuits.file_path = catalog_path;
        validate_header(g_circuits.map_base, g_circuits.map_size);
        return true;
    } catch (const std::exception& exc) {
        try {
            g_circuits.release();
        } catch (...) {
            std::abort();
        }
        throw std::runtime_error(std::string("circuit open failed: ") + exc.what());
    }
}

bool close_circuit_catalog() {
    try {
        return g_circuits.release();
    } catch (const std::exception& exc) {
        throw std::runtime_error(std::string("circuit close failed: ") + exc.what());
    }
}

CircuitSheetIr lookup_circuit_catalog(const std::string& name) {
    try {
        if (g_circuits.map_base == nullptr) {
            throw std::runtime_error("circuit catalog is not open");
        }
        if (name.empty()) {
            throw std::runtime_error("circuit name must not be empty");
        }
        const CatalogView v = make_catalog_view(g_circuits.map_base, g_circuits.map_size);
        const uint32_t sheet_index = lookup_sheet_index(v, name);
        const uint32_t rec = v.circuit_off + sheet_index * kCircuitRecBytes;
        CircuitSheetIr sheet;
        sheet.schema = kCircuitSchema;
        sheet.name = v.interned(read_u32(v.data, rec + 0, v.size));
        sheet.title = v.interned(read_u32(v.data, rec + 4, v.size));
        sheet.parts = read_sheet_parts(v, read_u32(v.data, rec + 8, v.size), read_u32(v.data, rec + 12, v.size));
        sheet.nets = read_sheet_nets(v, read_u32(v.data, rec + 16, v.size), read_u32(v.data, rec + 20, v.size));
        sheet.port_types = read_sheet_ports(v, read_u32(v.data, rec + 32, v.size), read_u32(v.data, rec + 36, v.size));
        read_sheet_misc(v, rec, sheet);
        return sheet;
    } catch (const std::exception& exc) {
        throw std::runtime_error(std::string("circuit lookup failed: ") + exc.what());
    }
}

std::size_t circuit_catalog_count() {
    try {
        if (g_circuits.map_base == nullptr) {
            throw std::runtime_error("circuit catalog is not open");
        }
        return read_u32(g_circuits.map_base, 12, g_circuits.map_size);
    } catch (const std::exception& exc) {
        throw std::runtime_error(std::string("circuit count failed: ") + exc.what());
    }
}

}
