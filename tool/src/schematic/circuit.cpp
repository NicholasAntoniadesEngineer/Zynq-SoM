#include "circuit_internal.hpp"

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace schgen {
namespace circuit_detail {
namespace {

using PinMap = std::map<std::string, std::set<std::string>>;

void check_pin_ref(const PinMap& pins_by_ref, const CircuitPinRefIr& pin) {
    const std::string spec = pin.ref + "." + pin.pin;
    const auto part = pins_by_ref.find(pin.ref);
    if (part == pins_by_ref.end()) {
        throw std::runtime_error(spec + ": unknown part '" + pin.ref + "'");
    }
    if (!part->second.empty() && part->second.count(pin.pin) == 0) {
        throw std::runtime_error(spec + ": pin does not exist on " + pin.ref);
    }
}

void validate_part_aliases(const CircuitSheetIr& sheet, const PinMap& pins_by_ref) {
    for (const auto& part : sheet.parts) {
        for (const auto& alias : part.pin_names) {
            if (alias.numbers.empty()) {
                throw std::runtime_error(part.ref + ": pin alias '" + alias.name
                                         + "' must target at least one pin");
            }
            for (const auto& number : alias.numbers) {
                if (pins_by_ref.at(part.ref).count(number) == 0) {
                    throw std::runtime_error(part.ref + ": pin alias '" + alias.name
                        + "' targets undeclared pin '" + number + "'");
                }
            }
        }
    }
}

std::map<std::string, std::string> validate_nets_and_nc(const CircuitSheetIr& sheet,
                                                        const PinMap& pins_by_ref) {
    std::map<std::pair<std::string, std::string>, std::string> owners;
    std::map<std::string, std::string> net_classes;
    for (const auto& net : sheet.nets) {
        net_classes.emplace(net.name, net.net_class);
        for (const auto& pin : net.pins) {
            check_pin_ref(pins_by_ref, pin);
            const auto inserted = owners.emplace(std::make_pair(pin.ref, pin.pin), net.name);
            if (!inserted.second && inserted.first->second != net.name) {
                throw std::runtime_error(pin.ref + "." + pin.pin + " already on net '"
                    + inserted.first->second + "', cannot also join '" + net.name + "'");
            }
        }
    }
    for (const auto& pin : sheet.nc) {
        check_pin_ref(pins_by_ref, pin);
        if (owners.count({pin.ref, pin.pin}) != 0) {
            throw std::runtime_error(pin.ref + "." + pin.pin + " carries a net, cannot be NC");
        }
    }
    return net_classes;
}

void validate_loads(const CircuitSheetIr& sheet, const PinMap& pins_by_ref) {
    for (const auto& load : sheet.loads) {
        if (!load.at) continue;
        const std::string where = "loads('" + load.rail + "'): the draw stands at '" + *load.at + "'";
        if (pins_by_ref.count(*load.at) == 0) {
            throw std::runtime_error(where + ", which is not a part of the circuit");
        }
        const auto rail = std::find_if(sheet.nets.begin(), sheet.nets.end(),
            [&](const CircuitNetIr& net) { return net.name == load.rail; });
        if (rail == sheet.nets.end() || std::none_of(rail->pins.begin(), rail->pins.end(),
                [&](const CircuitPinRefIr& pin) { return pin.ref == *load.at; })) {
            throw std::runtime_error(where + ", which has no pin on that rail");
        }
    }
}

void validate_reciprocal_pairs(const CircuitSheetIr& sheet,
                               const std::map<std::string, const CircuitPortIr*>& port_types) {
    for (const auto& port : sheet.port_types) {
        if (!port.has_pair_with) continue;
        const auto found = port_types.find(port.pair_with);
        if (found == port_types.end()) {
            throw std::runtime_error("port_type('" + port.net
                + "'): expanded pair needs reciprocal port_type for '"
                + port.pair_with + "'");
        }
        const auto& other = *found->second;
        if (!other.has_pair_with || other.pair_with != port.net
            || other.kind != port.kind || other.impedance != port.impedance
            || other.has_bus != port.has_bus || other.bus != port.bus
            || other.has_expect != port.has_expect || other.expect != port.expect) {
            throw std::runtime_error("port_type('" + port.net
                + "'): conflicting reciprocal pair metadata for '"
                + port.pair_with + "'");
        }
    }
}

void validate_port_types(const CircuitSheetIr& sheet,
                         const std::map<std::string, std::string>& net_classes) {
    const std::set<std::string> kinds = {
        "single", "diff_pair", "usb_hs_pair", "tmds_pair", "i2c", "sd_bus"};
    auto is_port = [&](const std::string& name) {
        const auto found = net_classes.find(name);
        return found != net_classes.end() && found->second == "port";
    };
    std::map<std::string, const CircuitPortIr*> port_types;
    for (const auto& port : sheet.port_types) {
        port_types.emplace(port.net, &port);
        const std::string where = "port_type('" + port.net + "'): ";
        if (kinds.count(port.kind) == 0) {
            throw std::runtime_error(where + "unknown kind '" + port.kind + "'");
        }
        if (!is_port(port.net)) {
            throw std::runtime_error(where + "not a declared PORT net");
        }
        const bool pair = port.kind == "diff_pair" || port.kind == "usb_hs_pair"
                          || port.kind == "tmds_pair";
        if (pair) {
            if (!port.has_pair_with) {
                throw std::runtime_error(where + port.kind + " needs pair_with=");
            }
            if (!is_port(port.pair_with)) {
                throw std::runtime_error(where + "pair_with '" + port.pair_with
                                         + "' is not a declared PORT net");
            }
            if (port.pair_with == port.net) {
                throw std::runtime_error(where + "cannot pair with itself");
            }
            if (!port.has_impedance) {
                throw std::runtime_error(where + "expanded pair needs impedance=");
            }
        } else if (port.has_pair_with) {
            throw std::runtime_error(where + "pair_with only valid for pair kinds");
        }
        if (port.kind == "i2c") {
            if (!port.has_role || (port.role != "scl" && port.role != "sda")) {
                throw std::runtime_error(where + "i2c needs role='scl' or 'sda'");
            }
        } else if (port.has_role) {
            throw std::runtime_error(where + "role only valid for i2c");
        }
        if (port.kind == "sd_bus" && !port.has_level_v) {
            throw std::runtime_error(where + "sd_bus needs level_v=");
        }
    }
    validate_reciprocal_pairs(sheet, port_types);
}

}

void validate_circuit_semantics(const CircuitSheetIr& sheet) {
    PinMap pins_by_ref;
    for (const auto& part : sheet.parts) {
        pins_by_ref.emplace(part.ref, std::set<std::string>(
            part.pin_numbers.begin(), part.pin_numbers.end()));
    }
    validate_part_aliases(sheet, pins_by_ref);
    const auto net_classes = validate_nets_and_nc(sheet, pins_by_ref);
    validate_loads(sheet, pins_by_ref);
    validate_port_types(sheet, net_classes);
}

}

CircuitSheetIr parse_circuit_ir(const JsonNode& root) {
    auto sheet = decode_intermediate_circuit_ir(root);
    circuit_detail::validate_circuit_semantics(sheet);
    return sheet;
}

CircuitSheetIr decode_intermediate_circuit_ir(const JsonNode& root) {
    circuit_detail::validate_ir_json(root, "circuit IR");
    return circuit_detail::parse_sheet_ir(root);
}

CircuitSheetIr load_circuit_json(const std::filesystem::path& path) {
    try {
        if (!std::filesystem::is_regular_file(path)) {
            throw std::runtime_error("canonical circuit.json missing or not a regular file");
        }
        return parse_circuit_ir(parse_json_file(path.string()));
    } catch (const std::exception& error) {
        throw std::runtime_error("circuit " + path.string() + ": " + error.what());
    }
}

static std::size_t title_glyphs(const std::string& text) {
    return static_cast<std::size_t>(std::count_if(text.begin(), text.end(),
        [](char ch) { return (static_cast<unsigned char>(ch) & kUtf8LeadMask) != kUtf8ContinuationTag; }));
}

std::vector<std::string> title_block_rows(const std::string& title) {
    if (const auto at = title.find(kTitleBreak); at != std::string::npos)
        return {title.substr(0, at), title.substr(at + kTitleBreak.size())};
    std::vector<std::string> lines;
    std::string remaining = title;
    while (!remaining.empty()) {
        const std::size_t budget = lines.empty() ? kTitleFieldGlyphs : kTitleContinuationGlyphs;
        std::size_t end = 0, glyphs = 0, space = std::string::npos;
        while (end < remaining.size() && glyphs < budget) {
            if (remaining[end] == ' ') space = end;
            ++end;
            while (end < remaining.size() &&
                   (static_cast<unsigned char>(remaining[end]) & kUtf8LeadMask) == kUtf8ContinuationTag) ++end;
            ++glyphs;
        }
        if (end < remaining.size() && space != std::string::npos && space != 0) end = space;
        lines.push_back(remaining.substr(0, end));
        remaining.erase(0, end);
        if (!remaining.empty() && remaining.front() == ' ') remaining.erase(0, 1);
    }
    return lines;
}

void require_title_fits(const std::string& sheet, const std::string& title) {
    const std::string room = std::to_string(kTitleFieldGlyphs) + " glyphs in the title field, then one row of " +
        std::to_string(kTitleContinuationGlyphs);
    const auto fail = [&](const std::string& what) {
        throw std::runtime_error("sheet " + sheet + ": " + what + " (" + room + "): \"" + title + "\"");
    };
    const auto rows = title_block_rows(title);
    if (title.find(kTitleBreak) == std::string::npos) {
        if (rows.size() > kTitleRowLimit)
            fail("title needs " + std::to_string(rows.size()) + " title-block rows; the limit is " + std::to_string(kTitleRowLimit));
        return;
    }
    if (rows.back().find(kTitleBreak) != std::string::npos) fail("title states more than one break");
    if (rows.front().empty() || rows.back().empty()) fail("title has nothing on one side of its break");
    if (title_glyphs(rows.front()) > kTitleFieldGlyphs)
        fail("the name before the break is " + std::to_string(title_glyphs(rows.front())) + " glyphs");
    if (title_glyphs(rows.back()) > kTitleContinuationGlyphs)
        fail("the detail after the break is " + std::to_string(title_glyphs(rows.back())) + " glyphs");
}

}
