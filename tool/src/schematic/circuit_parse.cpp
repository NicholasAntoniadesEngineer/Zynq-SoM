#include "circuit_internal.hpp"

#include <cmath>
#include <cstdint>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace schgen::circuit_detail {
namespace {

std::string opt_string_field(const JsonNode& node, const std::string& key,
                             bool* present, const std::string& prefix) {
    const JsonNode* field = object_field(node, key);
    if (field == nullptr) {
        throw std::runtime_error(prefix + ": missing required field '" + key + "'");
    }
    if (field->kind == JsonKind::Null) {
        *present = false;
        return std::string();
    }
    if (field->kind != JsonKind::String) {
        throw std::runtime_error(prefix + ": field '" + key + "' must be a string or null");
    }
    *present = true;
    return field->string_value;
}

int32_t opt_int32_field(const JsonNode& node, const std::string& key,
                        bool* present, const std::string& prefix) {
    const JsonNode* field = object_field(node, key);
    if (field == nullptr) {
        throw std::runtime_error(prefix + ": missing required field '" + key + "'");
    }
    if (field->kind == JsonKind::Null) {
        *present = false;
        return 0;
    }
    if (field->kind != JsonKind::Number) {
        throw std::runtime_error(prefix + ": field '" + key + "' must be a number or null");
    }
    if (!std::isfinite(field->number_value)
        || std::trunc(field->number_value) != field->number_value
        || field->number_value < std::numeric_limits<int32_t>::min()
        || field->number_value > std::numeric_limits<int32_t>::max()) {
        throw std::runtime_error(prefix + ": field '" + key + "' must be a signed 32-bit integer or null");
    }
    *present = true;
    return static_cast<int32_t>(field->number_value);
}

double opt_f64_field(const JsonNode& node, const std::string& key,
                     bool* present, const std::string& prefix) {
    const JsonNode* field = object_field(node, key);
    if (field == nullptr) {
        throw std::runtime_error(prefix + ": missing required field '" + key + "'");
    }
    if (field->kind == JsonKind::Null) {
        *present = false;
        return 0.0;
    }
    if (field->kind != JsonKind::Number) {
        throw std::runtime_error(prefix + ": field '" + key + "' must be a number or null");
    }
    if (!std::isfinite(field->number_value)) {
        throw std::runtime_error(prefix + ": field '" + key + "' must be finite");
    }
    *present = true;
    return field->number_value;
}

CircuitPinRefIr parse_pin_spec(const std::string& spec, const std::string& where) {
    const std::size_t dot = spec.find('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= spec.size()) {
        throw std::runtime_error(where + ": bad pin spec '" + spec + "'");
    }
    CircuitPinRefIr pin;
    pin.ref = spec.substr(0, dot);
    pin.pin = spec.substr(dot + 1);
    return pin;
}

std::vector<std::string> require_string_array(const JsonNode& node,
                                              const std::string& key,
                                              const std::string& prefix) {
    const JsonNode* field = object_field(node, key);
    if (field == nullptr) {
        throw std::runtime_error(prefix + ": missing required field '" + key + "'");
    }
    if (field->kind != JsonKind::Array) {
        throw std::runtime_error(prefix + ": field '" + key + "' must be an array");
    }
    std::vector<std::string> out;
    for (const JsonNode& item : field->array_value) {
        if (item.kind != JsonKind::String || item.string_value.empty()) {
            throw std::runtime_error(prefix + ": " + key + " entries must be non-empty strings");
        }
        out.push_back(item.string_value);
    }
    return out;
}

std::vector<CircuitFieldIr> parse_fields(const JsonNode& node, const std::string& prefix) {
    const JsonNode* field = object_field(node, "fields");
    if (field == nullptr) {
        throw std::runtime_error(prefix + ": missing required field 'fields'");
    }
    if (field->kind != JsonKind::Object) {
        throw std::runtime_error(prefix + ": field 'fields' must be an object");
    }
    std::vector<CircuitFieldIr> out;
    for (const auto& kv : field->object_value) {
        if (kv.first.empty()) {
            throw std::runtime_error(prefix + ": fields keys must be non-empty strings");
        }
        if (kv.second.kind != JsonKind::String) {
            throw std::runtime_error(prefix + ": fields values must be strings");
        }
        CircuitFieldIr rec;
        rec.key = kv.first;
        rec.value = kv.second.string_value;
        out.push_back(std::move(rec));
    }
    return out;
}

std::vector<CircuitPinNameIr> parse_pin_names(const JsonNode& node,
                                              const std::string& prefix) {
    const JsonNode* field = object_field(node, "pin_names");
    if (field == nullptr) {
        throw std::runtime_error(prefix + ": missing required field 'pin_names'");
    }
    if (field->kind != JsonKind::Object) {
        throw std::runtime_error(prefix + ": field 'pin_names' must be an object");
    }
    std::vector<CircuitPinNameIr> out;
    for (const auto& kv : field->object_value) {
        if (kv.first.empty()) {
            throw std::runtime_error(prefix + ": pin_names keys must be non-empty strings");
        }
        if (kv.second.kind != JsonKind::Array) {
            throw std::runtime_error(prefix + ": pin_names values must be arrays");
        }
        CircuitPinNameIr rec;
        rec.name = kv.first;
        for (const JsonNode& item : kv.second.array_value) {
            if (item.kind != JsonKind::String || item.string_value.empty()) {
                throw std::runtime_error(
                    prefix + ": pin_names entries must be non-empty strings");
            }
            rec.numbers.push_back(item.string_value);
        }
        out.push_back(std::move(rec));
    }
    return out;
}

std::vector<CircuitHintIr> parse_hints(const JsonNode& node, const std::string& prefix) {
    const JsonNode* field = object_field(node, "hints");
    if (field == nullptr) {
        throw std::runtime_error(prefix + ": missing required field 'hints'");
    }
    if (field->kind != JsonKind::Object) {
        throw std::runtime_error(prefix + ": field 'hints' must be an object");
    }
    std::vector<CircuitHintIr> out;
    for (const auto& kv : field->object_value) {
        if (kv.first.empty() || kv.second.kind != JsonKind::String) {
            throw std::runtime_error(prefix + ": hints must map strings to strings");
        }
        CircuitHintIr rec;
        rec.net = kv.first;
        rec.style = kv.second.string_value;
        out.push_back(std::move(rec));
    }
    return out;
}

std::vector<CircuitLoadIr> parse_loads(const JsonNode& node, const std::string& prefix) {
    const JsonNode* field = object_field(node, "loads");
    if (field == nullptr) {
        throw std::runtime_error(prefix + ": missing required field 'loads'");
    }
    if (field->kind != JsonKind::Object) {
        throw std::runtime_error(prefix + ": field 'loads' must be an object");
    }
    std::vector<CircuitLoadIr> out;
    for (const auto& kv : field->object_value) {
        if (kv.first.empty() || kv.second.kind != JsonKind::Array
            || kv.second.array_value.empty()) {
            throw std::runtime_error(prefix + ": loads must map rails to non-empty arrays");
        }
        for (const JsonNode& row : kv.second.array_value) {
            if (row.kind != JsonKind::Array
                || (row.array_value.size() != kLoadFields && row.array_value.size() != kLoadFieldsAt)
                || row.array_value[0].kind != JsonKind::Number
                || row.array_value[1].kind != JsonKind::String) {
                throw std::runtime_error(prefix + ": loads entries must be [amps, note] or [amps, note, part]");
            }
            if (row.array_value.size() == kLoadFieldsAt
                && (row.array_value[kLoadFields].kind != JsonKind::String
                    || row.array_value[kLoadFields].string_value.empty())) {
                throw std::runtime_error(prefix + ": the part a load stands at must be a non-empty name");
            }
            CircuitLoadIr rec;
            rec.rail = kv.first;
            if (!std::isfinite(row.array_value[0].number_value)) {
                throw std::runtime_error(prefix + ": loads amps must be finite");
            }
            rec.amps = row.array_value[0].number_value;
            rec.note = row.array_value[1].string_value;
            if (row.array_value.size() == kLoadFieldsAt) rec.at = row.array_value[kLoadFields].string_value;
            out.push_back(std::move(rec));
        }
    }
    return out;
}

std::vector<CircuitWaiverIr> parse_waivers(const JsonNode& node,
                                           const std::string& prefix) {
    std::vector<CircuitWaiverIr> out;
    for (const char* kind_cstr : kWaiverKinds) {
        const std::string kind(kind_cstr);
        const JsonNode* field = object_field(node, kind);
        if (field == nullptr) {
            throw std::runtime_error(prefix + ": missing required field '" + kind + "'");
        }
        if (field->kind != JsonKind::Object) {
            throw std::runtime_error(prefix + ": field '" + kind + "' must be an object");
        }
        for (const auto& kv : field->object_value) {
            if (kv.first.empty() || kv.second.kind != JsonKind::String) {
                throw std::runtime_error(prefix + ": " + kind + " must map strings to strings");
            }
            CircuitWaiverIr rec;
            rec.kind = kind;
            rec.key = kv.first;
            rec.reason = kv.second.string_value;
            out.push_back(std::move(rec));
        }
    }
    return out;
}

int parse_part_unit(const JsonNode& node, const std::string& prefix) {
    const JsonNode* field = object_field(node, "unit");
    if (field == nullptr) return 1;
    if (field->kind != JsonKind::Number || !std::isfinite(field->number_value)
        || std::trunc(field->number_value) != field->number_value
        || field->number_value < 1.0
        || field->number_value > static_cast<double>(std::numeric_limits<int>::max())) {
        throw std::runtime_error(prefix + ": field 'unit' must be a positive integer");
    }
    return static_cast<int>(field->number_value);
}

std::vector<CircuitPartIr> parse_parts_ir(const JsonNode& root, const std::string& sheet_name) {
    const JsonNode* parts = object_field(root, "parts");
    if (parts == nullptr || parts->kind != JsonKind::Array) {
        throw std::runtime_error("circuit: field 'parts' must be an array");
    }
    static const std::set<std::string> part_keys = {
        "ref", "lib_id", "value", "footprint", "fields", "pin_names", "pin_numbers", "unit"};
    std::vector<CircuitPartIr> out;
    std::set<std::string> seen_refs;
    for (std::size_t i = 0; i < parts->array_value.size(); ++i) {
        const JsonNode& prec = parts->array_value[i];
        const std::string where = "circuit " + sheet_name + " parts[" + std::to_string(i) + "]";
        reject_unknown_keys(prec, part_keys, where);
        CircuitPartIr part;
        part.ref = require_string(prec, "ref", false, "circuit");
        if (!seen_refs.insert(part.ref).second) {
            throw std::runtime_error(where + ": duplicate reference '" + part.ref + "'");
        }
        part.lib_id = require_string(prec, "lib_id", false, "circuit");
        part.value = require_string(prec, "value", false, "circuit");
        part.footprint = require_string(prec, "footprint", true, "circuit");
        part.fields = parse_fields(prec, where);
        part.pin_names = parse_pin_names(prec, where);
        part.pin_numbers = require_string_array(prec, "pin_numbers", where);
        part.unit = parse_part_unit(prec, where);
        out.push_back(std::move(part));
    }
    return out;
}

std::vector<CircuitNetIr> parse_nets_ir(const JsonNode& root, const std::string& sheet_name) {
    const JsonNode* nets = object_field(root, "nets");
    if (nets == nullptr || nets->kind != JsonKind::Array) {
        throw std::runtime_error("circuit: field 'nets' must be an array");
    }
    static const std::set<std::string> net_keys = {"name", "net_class", "pins"};
    std::vector<CircuitNetIr> out;
    std::set<std::string> seen_nets;
    for (std::size_t i = 0; i < nets->array_value.size(); ++i) {
        const JsonNode& nrec = nets->array_value[i];
        const std::string where = "circuit " + sheet_name + " nets[" + std::to_string(i) + "]";
        reject_unknown_keys(nrec, net_keys, where);
        CircuitNetIr net;
        net.name = require_string(nrec, "name", false, "circuit");
        if (!seen_nets.insert(net.name).second) {
            throw std::runtime_error(where + ": duplicate net '" + net.name + "'");
        }
        net.net_class = require_string(nrec, "net_class", false, "circuit");
        if (net.net_class != "power" && net.net_class != "ground"
            && net.net_class != "signal" && net.net_class != "port") {
            throw std::runtime_error(where + ": unknown net_class '" + net.net_class + "'");
        }
        for (const std::string& spec : require_string_array(nrec, "pins", where)) {
            net.pins.push_back(parse_pin_spec(spec, where));
        }
        out.push_back(std::move(net));
    }
    return out;
}

std::vector<CircuitPortIr> parse_port_types_ir(const JsonNode& root, const std::string& sheet_name) {
    const JsonNode* ports = object_field(root, "port_types");
    if (ports == nullptr || ports->kind != JsonKind::Object) {
        throw std::runtime_error("circuit: field 'port_types' must be an object");
    }
    static const std::set<std::string> port_keys = {
        "kind", "pair_with", "impedance", "role", "bus", "speed_hz", "level_v", "expect"};
    std::vector<CircuitPortIr> out;
    for (const auto& kv : ports->object_value) {
        if (kv.first.empty()) {
            throw std::runtime_error("circuit: port_types keys must be non-empty strings");
        }
        const std::string where = "circuit " + sheet_name + " port_types[" + kv.first + "]";
        reject_unknown_keys(kv.second, port_keys, where);
        CircuitPortIr port;
        port.net = kv.first;
        port.kind = require_string(kv.second, "kind", false, "circuit");
        port.pair_with = opt_string_field(kv.second, "pair_with", &port.has_pair_with, where);
        port.impedance = opt_int32_field(kv.second, "impedance", &port.has_impedance, where);
        port.role = opt_string_field(kv.second, "role", &port.has_role, where);
        port.bus = opt_string_field(kv.second, "bus", &port.has_bus, where);
        port.speed_hz = opt_int32_field(kv.second, "speed_hz", &port.has_speed_hz, where);
        port.level_v = opt_f64_field(kv.second, "level_v", &port.has_level_v, where);
        port.expect = opt_string_field(kv.second, "expect", &port.has_expect, where);
        out.push_back(std::move(port));
    }
    return out;
}

}

void validate_ir_json(const JsonNode& node, const std::string& where) {
    if (node.kind == JsonKind::Object) {
        std::set<std::string> keys;
        for (const auto& item : node.object_value) {
            if (!keys.insert(item.first).second) {
                throw std::runtime_error(where + ": duplicate key '" + item.first + "'");
            }
            validate_ir_json(item.second, where + "." + item.first);
        }
    } else if (node.kind == JsonKind::Array) {
        for (std::size_t i = 0; i < node.array_value.size(); ++i) {
            validate_ir_json(node.array_value[i], where + "[" + std::to_string(i) + "]");
        }
    } else if (node.kind == JsonKind::Number && !std::isfinite(node.number_value)) {
        throw std::runtime_error(where + ": number must be finite");
    }
}

CircuitSheetIr parse_sheet_ir(const JsonNode& root) {
    static const std::set<std::string> allowed = {
        "schema", "name", "title", "parts", "nets", "nc", "port_types",
        "hints", "loads", "tp_waivers", "decap_waivers", "pull_waivers",
        "reset_waivers", "strap_waivers", "ep_waivers", "thermal_waivers",
        "part_rule_waivers"};
    reject_unknown_keys(root, allowed, "circuit");
    CircuitSheetIr sheet;
    sheet.schema = require_string(root, "schema", false, "circuit");
    if (sheet.schema != kCircuitSchema) {
        throw std::runtime_error("circuit: schema must be " + std::string(kCircuitSchema));
    }
    sheet.name = require_string(root, "name", false, "circuit");
    sheet.title = require_string(root, "title", true, "circuit");
    sheet.parts = parse_parts_ir(root, sheet.name);
    sheet.nets = parse_nets_ir(root, sheet.name);
    for (const std::string& spec : require_string_array(root, "nc", "circuit")) {
        sheet.nc.push_back(parse_pin_spec(spec, "circuit nc"));
    }
    sheet.port_types = parse_port_types_ir(root, sheet.name);
    sheet.hints = parse_hints(root, "circuit");
    sheet.loads = parse_loads(root, "circuit");
    sheet.waivers = parse_waivers(root, "circuit");
    return sheet;
}

}
