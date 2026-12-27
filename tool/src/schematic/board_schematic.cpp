#include "schgen/board_schematic.hpp"
#include "schgen/board_files.hpp"

#include "schgen/atomic_file.hpp"
#include "schgen/named_constant.hpp"
#include "schgen/pack.hpp"
#include "schgen/pcb_checks.hpp"
#include "schgen/quantize.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <thread>
#include <unistd.h>
#include <unordered_map>

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace schgen {
namespace {
namespace fs = std::filesystem;
using Pin = std::pair<std::string, std::string>;
using Point = std::pair<double, double>;
constexpr std::int64_t stride = 1000;
constexpr double gap = 12.7, pitch = 2.54, stub = 12.7, top = 25.4;
constexpr NamedConstant schematic_build_workers{
    "schematic_build_workers", 8, "threads", "policy",
    "maximum worker threads executing parallel unprepared sheet placement and routing"};
constexpr NamedConstant root_text_size_mm{
    "root_text_size_mm", 1.27, "mm", "definition",
    "schematic text size used on board hierarchy root sheet symbols and labels"};
constexpr NamedConstant root_line_height{
    "root_line_height", 1.6, "ratio", "definition",
    "line height multiplier for root sheet title, filename, and port label bounding boxes"};
constexpr NamedConstant root_sheetname_gap_mm{
    "root_sheetname_gap_mm", 0.7116, "mm", "definition",
    "vertical offset above a sheet symbol rectangle where Sheetname text baseline sits"};
constexpr NamedConstant root_sheetfile_gap_mm{
    "root_sheetfile_gap_mm", 0.5846, "mm", "definition",
    "vertical offset below a sheet symbol rectangle where Sheetfile text top sits"};
constexpr NamedConstant root_label_pad_len{
    "root_label_pad_len", 2.0, "chars", "definition",
    "horizontal padding factor of hierarchical labels on the root sheet"};
constexpr NamedConstant root_label_inset_mm{
    "root_label_inset_mm", 0.254, "mm", "definition",
    "horizontal inset of hierarchical label body from its pin anchor on the root sheet"};
constexpr NamedConstant root_paper_a3_w_mm{
    "root_paper_a3_w_mm", 420.0, "mm", "definition",
    "ISO A3 landscape width used for board hierarchy root sheets"};
constexpr NamedConstant root_paper_a3_h_mm{
    "root_paper_a3_h_mm", 297.0, "mm", "definition",
    "ISO A3 landscape height used for board hierarchy root sheets"};
constexpr NamedConstant root_paper_a2_w_mm{
    "root_paper_a2_w_mm", 594.0, "mm", "definition",
    "ISO A2 landscape width used for board hierarchy root sheets"};
constexpr NamedConstant root_paper_a2_h_mm{
    "root_paper_a2_h_mm", 420.0, "mm", "definition",
    "ISO A2 landscape height used for board hierarchy root sheets"};
constexpr NamedConstant root_paper_a1_w_mm{
    "root_paper_a1_w_mm", 841.0, "mm", "definition",
    "ISO A1 landscape width used for board hierarchy root sheets"};
constexpr NamedConstant root_paper_a1_h_mm{
    "root_paper_a1_h_mm", 594.0, "mm", "definition",
    "ISO A1 landscape height used for board hierarchy root sheets"};
constexpr NamedConstant root_margin_x_mm{
    "root_margin_x_mm", 10.16, "mm", "policy",
    "left and right page margin reserved on board hierarchy root sheets"};
constexpr NamedConstant root_margin_bottom_mm{
    "root_margin_bottom_mm", 25.4, "mm", "policy",
    "bottom page margin reserved on board hierarchy root sheets"};
constexpr NamedConstant root_min_label_width_mm{
    "root_min_label_width_mm", 10.0, "mm", "policy",
    "minimum label column width reserved on board hierarchy root sheets with zero-port columns"};
constexpr NamedConstant root_port_rotation_deg{
    "root_port_rotation_deg", 180, "degrees", "definition",
    "rotation of left-edge hierarchical sheet pins and labels on the root sheet"};
[[maybe_unused]] constexpr std::array board_schematic_registry{
    schematic_build_workers, root_text_size_mm, root_line_height,
    root_sheetname_gap_mm, root_sheetfile_gap_mm, root_label_pad_len,
    root_label_inset_mm, root_paper_a3_w_mm, root_paper_a3_h_mm,
    root_paper_a2_w_mm, root_paper_a2_h_mm, root_paper_a1_w_mm,
    root_paper_a1_h_mm, root_margin_x_mm, root_margin_bottom_mm,
    root_min_label_width_mm, root_port_rotation_deg};
bool starts(const std::string& s, const std::string& p) { return s.rfind(p, 0) == 0; }
bool rail(const CircuitNetIr& n) { return n.net_class == "power" || n.net_class == "ground"; }
std::string repr(const std::string& s) {
    const char quote = s.find('\'') != std::string::npos && s.find('"') == std::string::npos ? '"' : '\'';
    std::string out(1, quote);
    constexpr char hex[] = "0123456789abcdef";
    for (const unsigned char ch : s) {
        if (ch == quote || ch == '\\') out += '\\';
        if (ch == '\n') out += "\\n";
        else if (ch == '\r') out += "\\r";
        else if (ch == '\t') out += "\\t";
        else if (ch < 32 || ch == 127) { out += "\\x"; out += hex[ch >> 4]; out += hex[ch & 15]; }
        else out += static_cast<char>(ch);
    }
    return out + quote;
}
template<class Range> std::string list_repr(const Range& values) {
    std::string out = "[";
    for (const auto& s : values) { if (out.size() > 1) out += ", "; out += repr(s); }
    return out + "]";
}
std::string join(const std::vector<std::string>& xs, const std::string& separator) {
    std::string out;
    for (std::size_t i = 0; i < xs.size(); ++i) { if (i) out += separator; out += xs[i]; }
    return out;
}
std::string norm(const std::string& s) {
    const auto first = s.find_first_not_of('/'); return first == std::string::npos ? "" : s.substr(first);
}
const CircuitNetIr* find_net(const CircuitSheetIr& c, const std::string& name) {
    const auto it = std::find_if(c.nets.begin(), c.nets.end(), [&](const auto& n) { return n.name == name; });
    return it == c.nets.end() ? nullptr : &*it;
}
void safe_leaf(const std::string& name, const std::string& kind) {
    if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\") != std::string::npos ||
        std::any_of(name.begin(), name.end(), [](unsigned char ch) { return ch < 32 || ch == 127; }))
        throw BoardSchematicError("invalid " + kind + " name " + repr(name));
}
void safe_subdir(const std::string& name) {
    if (name.empty()) return;
    if (fs::path(name).is_absolute() || name.find('\\') != std::string::npos)
        throw BoardSchematicError("invalid board sheet subdirectory " + repr(name));
    for (const auto& part : fs::path(name)) safe_leaf(part.string(), "sheet subdirectory");
}
void write(const fs::path& path, const std::string& value) {
    write_atomic_file(path.string(), {value.begin(), value.end()});
}
struct Scratch {
    fs::path path;
    Scratch() {
        auto pattern = (fs::temp_directory_path() / "schgen_board_check_XXXXXX").string();
        if (!::mkdtemp(pattern.data())) throw BoardSchematicError("cannot create board scratch directory: " + std::string(std::strerror(errno)));
        path = pattern;
    }
    ~Scratch() { std::error_code ignored; fs::remove_all(path, ignored); }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
};
double width(const std::string& s) { return text_wh(s, 1.27, default_engine_config.char_w, 1.6).first; }
double up(double v, QuantizationCounts* counts) {
    if (counts) checked_quantization_add(*counts, "gceil");
    return gceil(v, symbol_grid);
}
SchematicSymbolResolver resolver(SymbolLibrary& lib) {
    return [&lib](const std::string& id) -> const SymbolDef& { return lib.get(id); };
}

// json.dumps(indent=2, ensure_ascii=True), preserving insertion order. JsonNode
// stores numbers as doubles; integral values use integer spelling (as project
// config integers do). Nonfinite numbers cannot enter a KiCad project file.
std::string json_string(const std::string& s) {
    std::string out = "\"";
    constexpr char hex[] = "0123456789abcdef";
    const auto unit = [&](std::uint32_t c) { out += "\\u"; for (int k = 12; k >= 0; k -= 4) out += hex[(c >> k) & 15]; };
    for (std::size_t i = 0; i < s.size();) {
        const auto first = static_cast<unsigned char>(s[i++]);
        if (first == '"' || first == '\\') { out += '\\'; out += static_cast<char>(first); }
        else if (first == '\b') out += "\\b";
        else if (first == '\f') out += "\\f";
        else if (first == '\n') out += "\\n";
        else if (first == '\r') out += "\\r";
        else if (first == '\t') out += "\\t";
        else if (first < 32 || first == 127) unit(first);
        else if (first < 128) out += static_cast<char>(first);
        else {
            const int count = first >= 0xf0 ? 3 : first >= 0xe0 ? 2 : 1;
            if (first < 0xc2 || first > 0xf4) throw BoardSchematicError("invalid UTF-8 in board project JSON");
            std::uint32_t c = first & (count == 3 ? 7 : count == 2 ? 15 : 31);
            for (int k = 0; k < count; ++k) {
                if (i == s.size() || (static_cast<unsigned char>(s[i]) & 0xc0) != 0x80)
                    throw BoardSchematicError("invalid UTF-8 in board project JSON");
                c = (c << 6) | (static_cast<unsigned char>(s[i++]) & 63);
            }
            if ((count == 1 && c < 0x80) || (count == 2 && c < 0x800) ||
                (count == 3 && c < 0x10000) || c > 0x10ffff)
                throw BoardSchematicError("invalid UTF-8 in board project JSON");
            if (c > 0xffff) { c -= 0x10000; unit(0xd800 + (c >> 10)); unit(0xdc00 + (c & 1023)); }
            else unit(c);
        }
    }
    return out + '"';
}
std::string dump(const JsonNode& j, std::size_t indent = 0) {
    if (j.kind == JsonKind::Null) return "null";
    if (j.kind == JsonKind::Bool) return j.bool_value ? "true" : "false";
    if (j.kind == JsonKind::String) return json_string(j.string_value);
    if (j.kind == JsonKind::Number) {
        if (!std::isfinite(j.number_value)) throw BoardSchematicError("nonfinite board project JSON number");
        char buffer[128];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), j.number_value);
        if (result.ec != std::errc{}) throw BoardSchematicError("cannot format board project number");
        return {buffer, result.ptr};
    }
    const bool object = j.kind == JsonKind::Object;
    const std::size_t count = object ? j.object_value.size() : j.array_value.size();
    if (!count) return object ? "{}" : "[]";
    std::string out = object ? "{\n" : "[\n";
    for (std::size_t i = 0; i < count; ++i) {
        out += std::string(indent + 2, ' ');
        if (object) out += json_string(j.object_value[i].first) + ": " + dump(j.object_value[i].second, indent + 2);
        else out += dump(j.array_value[i], indent + 2);
        out += i + 1 == count ? "\n" : ",\n";
    }
    return out + std::string(indent, ' ') + (object ? '}' : ']');
}
void renumber_page_powers(SchematicDesign& d, std::map<std::string, std::int64_t>& used) {
    static const std::regex pattern("^(#?[A-Za-z_]+?)0*([0-9]+)$");
    std::map<std::string, std::int64_t> highest;
    for (auto& p : d.powers) {
        std::smatch match;
        if (!std::regex_match(p.ref, match, pattern)) throw BoardSchematicError("cannot number power reference " + repr(p.ref) + " on page " + repr(d.circuit.name));
        const auto prefix = match[1].str();
        const auto number = std::stoll(match[2].str()) + used[prefix];
        p.ref = prefix + std::to_string(number);
        highest[prefix] = std::max(highest[prefix], number);
    }
    for (const auto& [prefix, number] : highest) used[prefix] = std::max(used[prefix], number);
}
JsonNode object(std::vector<std::pair<std::string, JsonNode>> values = {}) { JsonNode n; n.kind = JsonKind::Object; n.object_value = std::move(values); return n; }
JsonNode string(const std::string& s) { JsonNode n; n.kind = JsonKind::String; n.string_value = s; return n; }
JsonNode number(double v) { JsonNode n; n.kind = JsonKind::Number; n.number_value = v; return n; }
void put(JsonNode& j, const std::string& key, JsonNode value) {
    for (auto& [k, old] : j.object_value) if (k == key) { old = std::move(value); return; }
    j.object_value.emplace_back(key, std::move(value));
}
void append_u64(std::string& buf, std::uint64_t value) {
    const char* raw = reinterpret_cast<const char*>(&value);
    buf.append(raw, sizeof(value));
}
void append_double(std::string& buf, double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    append_u64(buf, bits);
}
void append_str(std::string& buf, const std::string& value) {
    append_u64(buf, static_cast<std::uint64_t>(value.size()));
    buf.append(value);
}
std::string electrical_fingerprint(const CircuitSheetIr& circuit, SymbolLibrary& library) {
    std::string buf;
    append_str(buf, circuit.name);
    append_u64(buf, static_cast<std::uint64_t>(circuit.parts.size()));
    for (const auto& part : circuit.parts) {
        append_str(buf, part.ref);
        append_str(buf, part.lib_id);
        append_u64(buf, static_cast<std::uint64_t>(part.unit));
        try {
            const auto& sym = library.get(part.lib_id);
            const auto& pins = symbol_unit_pins(sym, part.unit);
            append_u64(buf, static_cast<std::uint64_t>(pins.size()));
            for (const auto& pin : pins) {
                append_str(buf, pin.number);
                append_str(buf, pin.etype);
            }
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception&) {
            return {};
        }
    }
    append_u64(buf, static_cast<std::uint64_t>(circuit.nets.size()));
    for (const auto& net : circuit.nets) {
        append_str(buf, net.name);
        append_str(buf, net.net_class);
        append_u64(buf, static_cast<std::uint64_t>(net.pins.size()));
        for (const auto& pin : net.pins) {
            append_str(buf, pin.ref);
            append_str(buf, pin.pin);
        }
    }
    append_u64(buf, static_cast<std::uint64_t>(circuit.nc.size()));
    for (const auto& pin : circuit.nc) {
        append_str(buf, pin.ref);
        append_str(buf, pin.pin);
    }
    return pcb_sha256(buf);
}
std::string visual_fingerprint(const std::vector<VisualBox>& boxes,
                               const std::vector<VisualSegment>& wires,
                               const std::vector<VisualJunction>& junctions) {
    std::string buf;
    append_u64(buf, static_cast<std::uint64_t>(boxes.size()));
    for (const auto& box : boxes) {
        append_double(buf, box.x0);
        append_double(buf, box.y0);
        append_double(buf, box.x1);
        append_double(buf, box.y1);
        append_str(buf, box.kind);
        append_str(buf, box.owner);
        append_str(buf, box.rail);
        append_u64(buf, static_cast<std::uint64_t>(box.turn));
    }
    append_u64(buf, static_cast<std::uint64_t>(wires.size()));
    for (const auto& wire : wires) {
        append_double(buf, wire.x0);
        append_double(buf, wire.y0);
        append_double(buf, wire.x1);
        append_double(buf, wire.y1);
        append_str(buf, wire.net);
    }
    append_u64(buf, static_cast<std::uint64_t>(junctions.size()));
    for (const auto& junc : junctions) {
        append_double(buf, junc.x);
        append_double(buf, junc.y);
    }
    return pcb_sha256(buf);
}
struct VerifiedSheetCache {
    std::mutex mu;
    std::unordered_map<std::string, ElectricalValidationResult> electrical;
    std::unordered_map<std::string, VisualResult> visual;
};
VerifiedSheetCache& verified_sheet_cache() {
    static VerifiedSheetCache cache;
    return cache;
}
std::optional<ElectricalValidationResult> lookup_verified_electrical(const std::string& key) {
    if (key.empty()) return std::nullopt;
    auto& cache = verified_sheet_cache();
    std::lock_guard<std::mutex> lock(cache.mu);
    const auto it = cache.electrical.find(key);
    return it == cache.electrical.end() ? std::nullopt : std::optional<ElectricalValidationResult>(it->second);
}
std::optional<VisualResult> lookup_verified_visual(const std::string& key) {
    if (key.empty()) return std::nullopt;
    auto& cache = verified_sheet_cache();
    std::lock_guard<std::mutex> lock(cache.mu);
    const auto it = cache.visual.find(key);
    return it == cache.visual.end() ? std::nullopt : std::optional<VisualResult>(it->second);
}
void preload_sheet_symbols(const std::vector<BoardSheetInput>& inputs, SymbolLibrary& library) {
    for (const auto& in : inputs) {
        for (const auto& part : in.circuit.parts) {
            try { (void)library.get(part.lib_id); }
            catch (const std::bad_alloc&) { throw; }
            catch (const std::exception&) {}
        }
    }
}
std::size_t resolve_sheet_workers(std::size_t work_count, const BoardSchematicOptions& options) {
    const std::size_t hw = std::max<std::size_t>(1, std::thread::hardware_concurrency());
    const std::size_t cap = static_cast<std::size_t>(schematic_build_workers.value);
    const std::size_t limit = options.netlist_workers ? std::min(options.netlist_workers, cap) : std::min(hw, cap);
    return std::min(work_count, std::max<std::size_t>(1, limit));
}
struct SheetBuildSlot {
    std::vector<BoardSheetDesign> designs;
    std::vector<BoardSheetGateResult> gates;
    std::vector<std::pair<std::string, std::string>> drawn_entries;
    QuantizationCounts counts;
    std::exception_ptr error;
};
void build_prepared_slot(const BoardSheetInput& in, SymbolLibrary& local_lib, SheetBuildSlot& slot) {
    const std::string ekey = electrical_fingerprint(in.circuit, local_lib);
    auto cached_e = lookup_verified_electrical(ekey);
    ElectricalValidationResult whole = cached_e ? std::move(*cached_e) : check_circuit_electrical(in.circuit, local_lib);
    if (!whole.completeness_errors.empty()) throw BoardSchematicError(whole.completeness_summary());
    if (!cached_e && whole.ok() && !ekey.empty()) {
        auto& cache = verified_sheet_cache();
        std::lock_guard<std::mutex> lock(cache.mu);
        cache.electrical.emplace(ekey, whole);
    }
    const std::string vkey = visual_fingerprint(in.prepared->placement.boxes, in.prepared->routed.segs, in.prepared->routed.junctions);
    auto cached_v = lookup_verified_visual(vkey);
    VisualResult visual = cached_v ? std::move(*cached_v) : check_visual_geometry(schematic_route_geometry(in.prepared->placement, in.prepared->routed));
    if (!cached_v && visual.ok && !vkey.empty()) {
        auto& cache = verified_sheet_cache();
        std::lock_guard<std::mutex> lock(cache.mu);
        cache.visual.emplace(vkey, visual);
    }
    BoardSheetGateResult gate;
    gate.name = in.circuit.name;
    gate.electrical = std::move(whole);
    gate.visual = std::move(visual);
    const auto& p = in.prepared->placement;
    SchematicDesign d;
    d.circuit = in.circuit;
    d.parts = p.parts; d.powers = p.powers; d.hlabels = p.hlabels;
    d.llabels = p.llabels; d.no_connects = p.no_connects; d.paper = p.paper;
    apply_schematic_route(d, in.prepared->routed);
    slot.drawn_entries.emplace_back(in.page_of ? *in.page_of : in.circuit.name, in.circuit.name);
    slot.designs.push_back({std::move(d), in.reference_band, in.page_of});
    slot.gates.push_back(std::move(gate));
}
void build_unprepared_slot(const BoardSheetInput& in, const BoardSchematicOptions& options,
                           SymbolLibrary& local_lib, SheetBuildSlot& slot) {
    const auto whole = check_circuit_electrical(in.circuit, local_lib);
    if (!whole.completeness_errors.empty()) throw BoardSchematicError(whole.completeness_summary());
    auto page_of = in.page_of;
    QuantizationCounts* local_counts = options.counts ? &slot.counts : nullptr;
    auto split = in.page_of ? SchematicPages{}
                            : place_schematic_pages(in.circuit, local_lib, {}, placement_attempts, local_counts);
    if (in.page_of) {
        split.pages.push_back(place_and_route_schematic(in.circuit, local_lib, {}, placement_attempts, local_counts));
    }
    if (split.paged()) page_of = in.circuit.name;
    const std::size_t page_count = split.pages.size();
    for (std::size_t k = 0; k < page_count; ++k) {
        auto& page = split.pages[k];
        BoardSheetGateResult gate;
        gate.name = page.circuit.name;
        gate.electrical = page_count == 1 ? whole : check_circuit_electrical(page.circuit, local_lib);
        gate.visual = check_visual_geometry(schematic_route_geometry(page.placement, page.routed));
        const auto& p = page.placement;
        SchematicDesign d;
        d.circuit = page.circuit;
        d.parts = p.parts; d.powers = p.powers; d.hlabels = p.hlabels;
        d.llabels = p.llabels; d.no_connects = p.no_connects; d.paper = p.paper;
        apply_schematic_route(d, page.routed);
        slot.drawn_entries.emplace_back(page_of ? *page_of : page.circuit.name, page.circuit.name);
        slot.designs.push_back({std::move(d), in.reference_band, page_of});
        slot.gates.push_back(std::move(gate));
    }
}
std::vector<SheetBuildSlot> build_all_input_slots(const std::vector<BoardSheetInput>& inputs, SymbolLibrary& library,
                                                  const BoardSchematicOptions& options) {
    std::vector<SheetBuildSlot> slots(inputs.size());
    if (inputs.empty()) return slots;
    preload_sheet_symbols(inputs, library);
    std::atomic<std::size_t> next{0};
    const std::size_t worker_count = resolve_sheet_workers(inputs.size(), options);
    std::vector<std::future<void>> workers;
    workers.reserve(worker_count);
    for (std::size_t w = 0; w < worker_count; ++w) {
        workers.push_back(std::async(std::launch::async, [&] {
            SymbolLibrary local_lib = library;
            for (;;) {
                const std::size_t idx = next.fetch_add(1);
                if (idx >= inputs.size()) return;
                try {
                    if (inputs[idx].prepared) build_prepared_slot(inputs[idx], local_lib, slots[idx]);
                    else build_unprepared_slot(inputs[idx], options, local_lib, slots[idx]);
                } catch (const std::bad_alloc&) {
                    throw;
                } catch (...) {
                    slots[idx].error = std::current_exception();
                }
            }
        }));
    }
    std::exception_ptr fatal;
    for (auto& worker : workers) {
        try { worker.get(); }
        catch (...) { if (!fatal) fatal = std::current_exception(); }
    }
    if (fatal) std::rethrow_exception(fatal);
    return slots;
}
void run_uniquified_netlist_checks(const BoardHierarchy& hierarchy, const std::vector<fs::path>& checks,
                                   const BoardSchematicOptions& options, BoardSchematicResult& out) {
    std::vector<std::exception_ptr> exceptions(checks.size());
    std::atomic<std::size_t> next{0};
    const std::size_t count = resolve_sheet_workers(checks.size(), options);
    std::vector<std::future<void>> workers;
    workers.reserve(count);
    for (std::size_t w = 0; w < count; ++w) {
        workers.push_back(std::async(std::launch::async, [&] {
            for (;;) {
                const auto i = next.fetch_add(1);
                if (i >= checks.size()) return;
                try { out.per_sheet[i].netlist = check_netlist(hierarchy.sheets[i].design.circuit, checks[i], options.extraction); }
                catch (...) { exceptions[i] = std::current_exception(); }
            }
        }));
    }
    for (auto& worker : workers) worker.get();
    for (const auto& error : exceptions) if (error) std::rethrow_exception(error);
    for (std::size_t i = 0; i < hierarchy.sheets.size(); ++i) {
        const auto& sheet = hierarchy.sheets[i];
        if (!out.per_sheet[i].netlist.ok) {
            const auto summary = out.per_sheet[i].netlist.summary();
            const auto lf = summary.find('\n');
            std::string first = lf == std::string::npos ? "" : summary.substr(lf + 1, summary.find('\n', lf + 1) - lf - 1);
            const auto nonspace = first.find_first_not_of(" \t\r\n");
            first = nonspace == std::string::npos ? "" : first.substr(nonspace);
            out.per_sheet_failures.push_back(sheet.name + (first.empty() ? "" : ": " + first));
        }
    }
}
std::string format_board_schematic_report(const BoardHierarchy& hierarchy, const BoardSchematicResult& out) {
    std::vector<std::string> messages;
    for (const auto& sheet : out.per_sheet) {
        if (!sheet.electrical.ok()) {
            messages.push_back("BOARD: electrical gate FAIL on " + sheet.name + ":");
            for (const auto& failure : sheet.electrical.completeness_errors) messages.push_back("  " + failure);
            for (const auto& failure : sheet.electrical.input_driver_errors) messages.push_back("  " + failure);
        }
        if (!sheet.visual.ok) {
            messages.push_back("BOARD: visual gate FAIL on " + sheet.name + ":");
            for (const auto& failure : sheet.visual.findings) messages.push_back("  " + failure);
        }
    }
    if (!out.per_sheet_failures.empty()) {
        messages.push_back("BOARD: per-sheet netlist gate FAIL on uniquified circuit:");
        for (const auto& failure : out.per_sheet_failures) messages.push_back("  " + failure);
    }
    messages.push_back("board: emitted " + out.root_path.string() + " (+" + std::to_string(hierarchy.sheets.size()) +
        " sub-sheets, root labels bind ports by canonical name)");
    messages.push_back(out.board.summary());
    return join(messages, "\n");
}
}  // namespace

std::string board_renamed_ref(const std::string& ref, std::int64_t band, const std::string& sheet) {
    static const std::regex pattern("^(#?[A-Za-z_]+?)0*([0-9]+)$");
    std::smatch match;
    if (!std::regex_match(ref, match, pattern)) throw BoardSchematicError("cannot uniquify reference " + repr(ref));
    std::string digits = match[2].str();
    const auto nonzero = digits.find_first_not_of('0'); digits = nonzero == std::string::npos ? "0" : digits.substr(nonzero);
    const std::string prefix = match[1].str();
    if (digits.size() > 3) throw BoardSchematicError("uniquify: reference " + repr(ref) +
        (sheet.empty() ? "" : " on sheet " + repr(sheet)) + " has number " + digits + " >= 1000 (or a sheet has 1000+ '" +
        prefix + "' parts) — the index*1000+num stride would collide into sheet " +
        (band == std::numeric_limits<std::int64_t>::max() ? "9223372036854775808" : std::to_string(band + 1)) +
        "'s band; widen _UNIQ_STRIDE before this many parts exist");
    const auto num = std::stoll(digits);
    if (band < 0 || band > (std::numeric_limits<std::int64_t>::max() - num) / stride)
        throw BoardSchematicError("invalid board reference band " + std::to_string(band));
    return prefix + std::to_string(band * stride + num);
}

std::string BoardPhysicalPackages::ref_of(const std::string& sheet, const std::string& part_ref,
                                          const std::string& fallback) const {
    const auto found = canonical_ref.find({sheet, part_ref});
    return found == canonical_ref.end() ? fallback : found->second;
}

std::string BoardPhysicalPackages::canonical_of_raw(const std::string& raw_ref) const {
    const auto found = raw_to_canonical.find(raw_ref);
    return found == raw_to_canonical.end() ? raw_ref : found->second;
}

bool BoardPhysicalPackages::is_secondary(const std::string& sheet, const std::string& part_ref) const {
    return secondary_units.count({sheet, part_ref}) != 0;
}

bool BoardPhysicalPackages::owns_or_merges_sheet(const std::string& ref, const std::string& sheet) const {
    const auto found = merged_sheets.find(ref);
    return found != merged_sheets.end() && found->second.count(sheet) != 0;
}

namespace {
struct PackageMemberEntry {
    std::int64_t band = 0;
    bool has_band = false;
    std::string sheet;
    std::size_t part_index = 0;
    const CircuitPartIr* part = nullptr;
};

std::string member_raw_ref(const PackageMemberEntry& item) {
    return item.has_band ? board_renamed_ref(item.part->ref, item.band, item.sheet) : item.part->ref;
}

void assign_multi_unit_group(const std::vector<PackageMemberEntry>& members, BoardPhysicalPackages& out) {
    const bool has_secondary_unit = std::any_of(members.begin(), members.end(), [](const PackageMemberEntry& item) {
        return item.part->unit > 1;
    });
    if (!has_secondary_unit) {
        for (const PackageMemberEntry& item : members) {
            const std::string raw = member_raw_ref(item);
            out.canonical_ref.emplace(std::make_pair(item.sheet, item.part->ref), raw);
            out.raw_to_canonical.emplace(raw, raw);
            out.merged_sheets[raw].insert(item.sheet);
        }
        return;
    }
    std::vector<PackageMemberEntry> ordered = members;
    std::sort(ordered.begin(), ordered.end(), [](const PackageMemberEntry& a, const PackageMemberEntry& b) {
        return std::tie(a.band, a.sheet, a.part_index) < std::tie(b.band, b.sheet, b.part_index);
    });
    std::map<int, std::size_t> unit_occ;
    std::map<std::size_t, std::vector<PackageMemberEntry>> buckets;
    for (const PackageMemberEntry& item : ordered) {
        const std::size_t pkg_idx = unit_occ[item.part->unit]++;
        buckets[pkg_idx].push_back(item);
    }
    for (const auto& [pkg_idx, bucket] : buckets) {
        (void)pkg_idx;
        const auto canon_it = std::min_element(bucket.begin(), bucket.end(), [](const PackageMemberEntry& a, const PackageMemberEntry& b) {
            return std::tie(a.part->unit, a.band, a.sheet, a.part_index) <
                   std::tie(b.part->unit, b.band, b.sheet, b.part_index);
        });
        const std::string canon = member_raw_ref(*canon_it);
        for (const PackageMemberEntry& item : bucket) {
            const std::string raw = member_raw_ref(item);
            out.canonical_ref.emplace(std::make_pair(item.sheet, item.part->ref), canon);
            out.raw_to_canonical.emplace(raw, canon);
            out.merged_sheets[canon].insert(item.sheet);
            if (item.sheet != canon_it->sheet || item.part->ref != canon_it->part->ref)
                out.secondary_units.emplace(item.sheet, item.part->ref);
        }
    }
}
}

BoardPhysicalPackages board_physical_packages(const std::vector<CircuitSheetIr>& sheets,
                                              const std::map<std::string, std::int64_t>& bands) {
    BoardPhysicalPackages out;
    using GroupKey = std::tuple<std::string, std::string, std::string>;
    std::map<GroupKey, std::vector<PackageMemberEntry>> groups;
    for (std::size_t i = 0; i < sheets.size(); ++i) {
        const auto& sheet = sheets[i];
        const auto found = bands.find(sheet.name);
        const bool has_band = found != bands.end();
        const std::int64_t band = has_band ? found->second : static_cast<std::int64_t>(i + 1);
        for (std::size_t p = 0; p < sheet.parts.size(); ++p) {
            const auto& part = sheet.parts[p];
            groups[{part.lib_id, part.value, part.footprint}].push_back({band, has_band, sheet.name, p, &part});
        }
    }
    for (const auto& [key, members] : groups) {
        (void)key;
        assign_multi_unit_group(members, out);
    }
    return out;
}

KicadNetlist merge_multi_unit_netlist(const KicadNetlist& netlist, const BoardPhysicalPackages& packages) {
    if (packages.secondary_units.empty()) return netlist;
    KicadNetlist merged;
    merged.reserve(netlist.size());
    std::map<std::pair<std::string, std::string>, std::string> pad_net;
    for (const auto& [net_name, pins] : netlist) {
        const bool real_net = !net_name.empty() && net_name.rfind("unconnected-", 0) != 0;
        std::vector<KicadNetlistPin> remapped;
        remapped.reserve(pins.size());
        std::set<std::pair<std::string, std::string>> seen_in_net;
        for (const auto& pin : pins) {
            KicadNetlistPin next = pin;
            if (!next.ref.empty() && next.ref[0] != '#') {
                next.ref = packages.canonical_of_raw(next.ref);
                if (real_net) {
                    const auto [it, fresh] = pad_net.emplace(std::make_pair(next.ref, next.pin), net_name);
                    if (!fresh && it->second != net_name)
                        throw BoardSchematicError("multi-unit package merge: conflicting nets on " +
                                                  next.ref + "." + next.pin + ": " + it->second + " vs " + net_name);
                }
            }
            if (seen_in_net.emplace(next.ref, next.pin).second)
                remapped.push_back(std::move(next));
        }
        merged.emplace_back(net_name, std::move(remapped));
    }
    return merged;
}

SchematicDesign uniquify_board_design(const SchematicDesign& source, std::int64_t band) {
    SchematicDesign d = source;
    std::map<std::string, std::string> refs;
    std::set<std::string> used;
    for (auto& p : d.circuit.parts) {
        auto renamed = board_renamed_ref(p.ref, band, d.circuit.name);
        if (!refs.emplace(p.ref, renamed).second || !used.insert(renamed).second)
            throw BoardSchematicError("uniquify: colliding reference " + repr(p.ref) + " on sheet " + repr(d.circuit.name));
        p.ref = std::move(renamed);
    }
    const auto mapped = [&](const std::string& ref) -> const std::string& {
        const auto it = refs.find(ref);
        if (it == refs.end()) throw BoardSchematicError("uniquify: unknown reference " + repr(ref) + " on sheet " + repr(d.circuit.name));
        return it->second;
    };
    for (auto& net : d.circuit.nets) for (auto& pin : net.pins) pin.ref = mapped(pin.ref);
    for (auto& pin : d.circuit.nc) pin.ref = mapped(pin.ref);
    for (auto& p : d.parts) p.ref = mapped(p.ref);
    for (auto& p : d.powers) {
        p.ref = board_renamed_ref(p.ref, band, d.circuit.name);
        if (!used.insert(p.ref).second) throw BoardSchematicError("uniquify: colliding power reference " + repr(p.ref));
    }
    // Python leaves annotation/waiver keys unchanged: only electrically used
    // references and emitted instance references are transformed.
    d.standalone = false;
    return d;
}

void strip_duplicate_board_flags(std::vector<SchematicDesign>& designs, SymbolLibrary& library) {
    std::set<std::string> driven;
    for (const auto& d : designs) {
        std::map<Pin, std::string> types;
        for (const auto& p : d.parts) for (const auto& q : part_pins(library.get(p.lib_id), p)) types[{p.ref, q.number}] = q.etype;
        for (const auto& n : d.circuit.nets) if (n.net_class != "signal")
            for (const auto& p : n.pins) if (types[{p.ref, p.pin}] == "power_out") { driven.insert(n.name); break; }
    }
    std::set<std::pair<std::int64_t, std::string>> flagged;
    for (std::size_t sheet = 0; sheet < designs.size(); ++sheet) {
        auto& d = designs[sheet];
        std::set<Point> pins, labels, junctions;
        for (const auto& p : d.parts) for (const auto& q : part_pins(library.get(p.lib_id), p)) pins.insert(pin_page_position(q, p.x, p.y, p.rotation));
        for (const auto& p : d.hlabels) labels.emplace(p.x, p.y);
        for (const auto& p : d.llabels) labels.emplace(p.x, p.y);
        for (const auto& p : d.junctions) junctions.emplace(p.x, p.y);
        // Stable IDs avoid invalidating the original Python list-comprehension
        // traversal when earlier flags, anchors and wires are removed.
        std::vector<bool> removed_power(d.powers.size()), removed_wire(d.wires.size());
        for (std::size_t fi = 0; fi < d.powers.size(); ++fi) {
            const auto& flag = d.powers[fi];
            if (removed_power[fi] || flag.lib_id != "power:PWR_FLAG") continue;
            const auto& name = flag.net_name(); const auto* n = find_net(d.circuit, name);
            const bool local = n && n->net_class == "signal";
            const auto scope = std::make_pair(local ? static_cast<std::int64_t>(sheet) : -1, name);
            if ((local || !driven.count(name)) && flagged.insert(scope).second) continue;
            const Point pos{flag.x, flag.y}; std::vector<std::size_t> touching;
            for (std::size_t i = 0; i < d.wires.size(); ++i) if (!removed_wire[i]) {
                const auto& w = d.wires[i]; if (Point{w.x0, w.y0} == pos || Point{w.x1, w.y1} == pos) touching.push_back(i);
            }
            if (touching.size() != 1) continue;
            const auto wi = touching.front(); const auto& w = d.wires[wi];
            const Point far = Point{w.x0, w.y0} == pos ? Point{w.x1, w.y1} : Point{w.x0, w.y0};
            std::vector<std::size_t> anchors;
            for (std::size_t i = 0; i < d.powers.size(); ++i) if (i != fi && !removed_power[i]) {
                const auto& p = d.powers[i]; if (Point{p.x, p.y} == far && p.net_name() == name) anchors.push_back(i);
            }
            bool others = false;
            for (std::size_t i = 0; i < d.wires.size(); ++i) if (i != wi && !removed_wire[i]) {
                const auto& v = d.wires[i]; const Point a{v.x0, v.y0}, b{v.x1, v.y1};
                if (a == pos || a == far || b == pos || b == far) { others = true; break; }
            }
            if (anchors.size() != 1 || others || pins.count(pos) || pins.count(far) || labels.count(pos) ||
                labels.count(far) || junctions.count(pos) || junctions.count(far)) continue;
            removed_power[fi] = removed_power[anchors.front()] = true; removed_wire[wi] = true;
        }
        std::size_t i = 0;
        d.powers.erase(std::remove_if(d.powers.begin(), d.powers.end(), [&](const auto&) { return removed_power[i++]; }), d.powers.end());
        i = 0;
        d.wires.erase(std::remove_if(d.wires.begin(), d.wires.end(), [&](const auto&) { return removed_wire[i++]; }), d.wires.end());
    }
}

BoardHierarchy make_board_hierarchy(const std::vector<BoardSheetDesign>& inputs, SymbolLibrary& lib,
                                   const std::string& root_name, const std::string& subdir,
                                   QuantizationCounts* counts) {
    safe_leaf(root_name, "board root"); safe_subdir(subdir);
    if (inputs.empty()) throw BoardSchematicError("cannot build an empty board hierarchy");
    BoardHierarchy out; out.root_uuid = schematic_stable_uuid({root_name, "root"});
    out.root.circuit.schema = "schgen.circuit/1"; out.root.circuit.name = root_name;
    out.root.circuit.title = "carrier board root";
    std::vector<SchematicDesign> designs; std::set<std::string> names, all_refs, whole, paged;
    std::map<std::int64_t, std::string> band_sheet; std::map<std::string, std::int64_t> sheet_band;
    std::map<std::string, std::map<std::string, std::int64_t>> page_powers;
    for (const auto& in : inputs) {
        const auto& name = in.design.circuit.name; safe_leaf(name, "sheet");
        (void)board_renamed_ref("X0", in.reference_band, name);
        if (!names.insert(name).second) throw BoardSchematicError("duplicate board sheet " + repr(name));
        if (subdir.empty() && name == root_name) throw BoardSchematicError("board root collides with child sheet " + repr(name));
        if (in.page_of && schematic_page_owner(name) != in.page_of)
            throw BoardSchematicError("board page " + repr(name) + " is not named as a page of sheet " + repr(*in.page_of));
        const auto& sheet = in.page_of ? *in.page_of : name;
        if ((in.page_of ? whole : paged).count(sheet))
            throw BoardSchematicError("board sheet " + repr(sheet) + " is drawn both whole and as pages");
        (in.page_of ? paged : whole).insert(sheet);
        const auto band = band_sheet.emplace(in.reference_band, sheet);
        if (!band.second && band.first->second != sheet) throw BoardSchematicError("duplicate board reference band " + std::to_string(in.reference_band));
        const auto owner = sheet_band.emplace(sheet, in.reference_band);
        if (!owner.second && owner.first->second != in.reference_band)
            throw BoardSchematicError("pages of board sheet " + repr(sheet) + " carry different reference bands");
        auto drawn = in.design;
        if (in.page_of) renumber_page_powers(drawn, page_powers[sheet]);
        designs.push_back(uniquify_board_design(drawn, in.reference_band));
        for (const auto& p : designs.back().circuit.parts) if (!all_refs.insert(p.ref).second)
            throw BoardSchematicError("duplicate board reference " + repr(p.ref));
        for (const auto& p : designs.back().powers) if (!all_refs.insert(p.ref).second)
            throw BoardSchematicError("duplicate board reference " + repr(p.ref));
    }
    strip_duplicate_board_flags(designs, lib);
    struct Entry { std::string name, uuid; std::vector<std::string> ports; std::map<std::string, std::string> shapes; double w, h; };
    std::vector<Entry> entries;
    for (std::size_t index = 0; index < designs.size(); ++index) {
        auto& d = designs[index];
        Entry e; e.name = d.circuit.name; e.uuid = schematic_stable_uuid({root_name, "sheet-symbol", e.name});
        for (const auto& n : d.circuit.nets) if (n.net_class == "port") e.ports.push_back(n.name);
        std::sort(e.ports.begin(), e.ports.end());
        for (const auto& h : d.hlabels) e.shapes[h.name] = h.shape;
        double max_width = e.ports.empty() ? 10.0 : 0.0;
        for (const auto& p : e.ports) max_width = std::max(max_width, width(p));
        e.w = up(max_width + 12.7, counts); e.h = pitch * (e.ports.size() + 1);
        out.sheets.push_back({e.name, std::move(d), e.uuid, inputs[index].page_of}); entries.push_back(std::move(e));
    }
    struct Paper { const char* name; double w, h; };
    const std::array papers{
        Paper{"A3", root_paper_a3_w_mm.value, root_paper_a3_h_mm.value},
        Paper{"A2", root_paper_a2_w_mm.value, root_paper_a2_h_mm.value},
        Paper{"A1", root_paper_a1_w_mm.value, root_paper_a1_h_mm.value}};
    const auto sheet_file = [&](const std::string& name) {
        return (subdir.empty() ? "" : subdir + "/") + name + ".kicad_sch";
    };
    const auto layout_root = [&](bool text_aware) -> VisualResult {
        std::vector<std::pair<double, std::vector<std::size_t>>> geometry;
        bool fits = false;
        for (const auto& page : papers) {
            const double height = page.h - top - root_margin_bottom_mm.value;
            if (std::any_of(entries.begin(), entries.end(), [&](const auto& e) { return e.h > height; })) continue;
            std::vector<std::vector<std::size_t>> cols; std::vector<std::size_t> col; double used_h = 0;
            for (std::size_t i = 0; i < entries.size(); ++i) {
                if (!col.empty() && used_h + entries[i].h > height) { cols.push_back(col); col.clear(); used_h = 0; }
                col.push_back(i); used_h += entries[i].h + gap;
            }
            if (!col.empty()) cols.push_back(col);
            double right = root_margin_x_mm.value; geometry.clear();
            const double label_pad = text_aware ? root_label_pad_len.value * root_text_size_mm.value : 0.0;
            for (const auto& c : cols) {
                double label_width = 0, sheet_width = 0; bool any_port = false;
                for (const auto i : c) {
                    sheet_width = std::max(sheet_width, entries[i].w);
                    if (text_aware) {
                        sheet_width = std::max({sheet_width, width(entries[i].name), width(sheet_file(entries[i].name))});
                    }
                    for (const auto& p : entries[i].ports) {
                        label_width = std::max(label_width, width(p) + label_pad);
                        any_port = true;
                    }
                }
                if (!any_port) label_width = root_min_label_width_mm.value;
                const double x = up(right + label_width + stub, counts);
                geometry.emplace_back(x, c); right = x + sheet_width + gap;
            }
            if (right <= page.w - root_margin_x_mm.value) { out.root.paper = page.name; fits = true; break; }
        }
        if (!fits) throw BoardSchematicError("board hierarchy exceeds A1 sheet capacity");
        out.root.sheets.clear();
        out.root.wires.clear();
        out.root.hlabels.clear();
        const int port_rot = static_cast<int>(root_port_rotation_deg.value);
        for (const auto& [x, col] : geometry) {
            double y = top;
            for (const auto i : col) {
                const auto& e = entries[i]; SchematicSheetSymbol sym;
                sym.name = e.name; sym.file = sheet_file(e.name);
                sym.x = x; sym.y = y; sym.w = e.w; sym.h = e.h; sym.uuid = e.uuid; sym.page = std::to_string(i + 2);
                for (std::size_t k = 0; k < e.ports.size(); ++k) {
                    const auto& name = e.ports[k]; const double py = y + pitch * (k + 1);
                    const auto shape = e.shapes.find(name);
                    sym.pins.push_back({name, x, py, port_rot, shape == e.shapes.end() ? "bidirectional" : shape->second});
                    out.root.wires.push_back({x, py, x - stub, py}); out.root.hlabels.push_back({name, x - stub, py, port_rot, "bidirectional"});
                }
                out.root.sheets.push_back(std::move(sym)); y += e.h + gap;
            }
        }
        SheetGeometry root_geo;
        for (const auto& sym : out.root.sheets) {
            const std::string owner = "sheet:" + sym.name;
            root_geo.boxes.push_back({sym.x, sym.y, sym.x + sym.w, sym.y + sym.h, "body", owner});
            const auto [nw, nh] = text_wh(sym.name, root_text_size_mm.value, default_engine_config.char_w, root_line_height.value);
            root_geo.boxes.push_back({sym.x, sym.y - root_sheetname_gap_mm.value - nh,
                                      sym.x + nw, sym.y - root_sheetname_gap_mm.value, "reference", owner});
            const auto [fw, fh] = text_wh(sym.file, root_text_size_mm.value, default_engine_config.char_w, root_line_height.value);
            root_geo.boxes.push_back({sym.x, sym.y + sym.h + root_sheetfile_gap_mm.value,
                                      sym.x + fw, sym.y + sym.h + root_sheetfile_gap_mm.value + fh, "value", owner});
        }
        for (std::size_t k = 0; k < out.root.hlabels.size(); ++k) {
            const auto& h = out.root.hlabels[k];
            const Box4 lb = glabel_box(h.name, h.x, h.y, h.rotation, root_text_size_mm.value,
                                       default_engine_config.char_w, root_line_height.value,
                                       root_label_pad_len.value, root_line_height.value,
                                       root_label_inset_mm.value);
            root_geo.boxes.push_back({lb.x0, lb.y0, lb.x1, lb.y1, "label", "label:" + h.name});
            if (k < out.root.wires.size()) {
                const auto& w = out.root.wires[k];
                root_geo.wires.push_back({w.x0, w.y0, w.x1, w.y1, h.name});
            }
        }
        return check_visual_geometry(root_geo);
    };
    VisualResult root_vis = layout_root(false);
    if (!root_vis.ok) {
        root_vis = layout_root(true);
    }
    if (!root_vis.ok) {
        throw BoardSchematicError("root hierarchy visual gate failed:\n" + root_vis.summary());
    }
    return out;
}

BoardNetlistResult check_board_netlist(const std::vector<BoardPlacedSheet>& sheets,
                                     const ExtractedNetlist& extracted, SymbolLibrary& lib) {
    // Preserve Python ordered-dict replacement for manually supplied duplicates.
    ExtractedNetlist nets; std::map<std::string, std::size_t> indices;
    for (const auto& e : extracted) { const auto [it, added] = indices.emplace(e.first, nets.size());
        if (added) nets.push_back(e); else nets[it->second].second = e.second; }
    std::map<Pin, std::string> actual;
    for (const auto& [name, pins] : nets) for (const auto& p : pins) if (!starts(p.ref, "#")) actual[{p.ref,p.pin}] = name;
    using Member = std::pair<std::string, CircuitPinRefIr>;
    using Table = std::map<std::string, std::vector<Member>>;
    Table ports, rails; std::set<std::string> has_input, deferred;
    std::map<std::string, std::string> owner_of;
    for (const auto& sheet : sheets) {
        const auto owner = owner_of.emplace(sheet.name, sheet.sheet());
        if (owner.first->second != sheet.sheet()) throw BoardSchematicError("board sheet " + repr(sheet.name) + " draws two different sheets");
    }
    for (const auto& sheet : sheets) {
        const auto& c = sheet.design.circuit;
        for (const auto& n : c.nets) {
            Table* target = nullptr;
            if (n.net_class == "port") {
                target = &ports;
                for (const auto& p : c.port_types) if (p.net == n.name && p.has_expect && !p.expect.empty()) deferred.insert(n.name);
                for (const auto& pr : n.pins) {
                    const auto part = std::find_if(c.parts.begin(), c.parts.end(), [&](const auto& p) { return p.ref == pr.ref; });
                    if (part == c.parts.end()) continue;
                    try { for (const auto& pin : symbol_unit_pins(lib.get(part->lib_id), part->unit))
                        if (pin.number == pr.pin && pin.etype == "input") { has_input.insert(n.name); break; }
                    } catch (const SymbolError&) { /* Legacy gate: completeness belongs to the build boundary. */ }
                }
            } else if (rail(n)) target = &rails;
            if (target) { auto& members = (*target)[n.name]; for (const auto& p : n.pins) members.emplace_back(sheet.name, p); }
        }
    }
    BoardNetlistResult out; out.lines = {"board netlist gate", std::string(60, '=')};
    for (const auto& kind_table : {std::make_pair("port", &ports), std::make_pair("rail", &rails)}) {
        for (const auto& [name, members] : *kind_table.second) {
            std::set<std::string> got, sheets_in; std::vector<std::string> missing;
            for (const auto& [sheet, p] : members) {
                sheets_in.insert(sheet); const auto it = actual.find({p.ref,p.pin});
                if (it == actual.end() || starts(it->second,"unconnected-")) missing.push_back(sheet + ":" + p.ref + "." + p.pin);
                else got.insert(norm(it->second));
            }
            const std::string prefix = std::string(kind_table.first) + " " + repr(name);
            if (!missing.empty() || got.size() != 1 || norm(*got.begin()) != name) {
                ++out.failures; out.lines.push_back("  FAIL " + prefix + ": extracted as " + list_repr(got) + " " +
                    (missing.empty() ? "" : "missing " + list_repr(missing)));
            } else {
                const std::vector<std::string> sorted(sheets_in.begin(), sheets_in.end());
                out.lines.push_back("  ok   " + prefix + ": 1 net, " + std::to_string(members.size()) + " pins across " +
                    std::to_string(sheets_in.size()) + " sheet(s) [" + join(sorted, ", ") + "]");
            }
        }
    }
    for (const auto& [name, members] : ports) if (has_input.count(name) && !deferred.count(name)) {
        std::set<std::string> sheets_in; for (const auto& m : members) sheets_in.insert(owner_of.at(m.first));
        if (sheets_in.size() < 2) {
            ++out.failures; out.lines.push_back("  FAIL port " + repr(name) + ": undriven input — carries an input pin but resolves to a single sheet " +
                list_repr(sheets_in) + " with no cross-sheet driver (silent OPEN); drive it, add its peer sheet, or declare expect= on the port");
        }
    }
    out.lines.push_back("  (info) undriven-input PORT check: " + std::to_string(has_input.size()) + " input-bearing PORT nets examined (" +
        std::to_string(deferred.size()) + " expect-deferred)");
    out.lines.push_back(out.ok() ? "BOARD GATE: PASS — every linked net merged across sheets" : "BOARD GATE: FAIL (" + std::to_string(out.failures) + ")");
    return out;
}
std::string BoardNetlistResult::summary() const {
    auto copy = lines;
    if (erc_ran) copy.push_back("  (info) root ERC errors: " + (erc_exit_code == 0 ? std::string("0") : "present — see " + erc_report.string()));
    return join(copy, "\n");
}
std::string strip_board_report_timestamp(const std::string& report) {
    const auto lf = report.find('\n');
    static const std::regex timestamp("\\([^)]*?(Encoding [^)]*)\\)");
    return std::regex_replace(report.substr(0, lf), timestamp, "($1)") + "\n" +
        (lf == std::string::npos ? "" : report.substr(lf + 1));
}
BoardNetlistResult check_board_netlist(const std::vector<BoardPlacedSheet>& sheets, const fs::path& root_path,
    const fs::path& reports, SymbolLibrary& lib, const NetlistExtractOptions& options) {
    auto netlist_future = std::async(std::launch::async, [&] { return extract_netlist(root_path, options); });
    auto erc_future = std::async(std::launch::async, [&] { return run_kicad_erc(root_path, options); });
    ExtractedNetlist extracted;
    KicadErcResult erc;
    std::exception_ptr netlist_error;
    std::exception_ptr erc_error;
    try { extracted = netlist_future.get(); } catch (...) { netlist_error = std::current_exception(); }
    try { erc = erc_future.get(); } catch (...) { erc_error = std::current_exception(); }
    if (netlist_error) std::rethrow_exception(netlist_error);
    if (erc_error) std::rethrow_exception(erc_error);
    auto out = check_board_netlist(sheets, extracted, lib);
    fs::create_directories(reports);
    out.erc_ran = true; out.erc_exit_code = erc.exit_code; out.erc_report = reports / "board.erc.rpt";
    write(out.erc_report, strip_board_report_timestamp(erc.report.empty() ? erc.stderr_text : erc.report));
    write(reports / "board_gate.txt", out.summary() + "\n");
    return out;
}
std::string board_project_json(const JsonNode& existing, const std::string& root_name) {
    safe_leaf(root_name, "board root");
    if (existing.kind != JsonKind::Object) throw BoardSchematicError("board project JSON must be an object");
    auto result = existing;
    put(result, "meta", object({{"filename",string(board_file_name(root_name, BoardFileKind::Project))},{"version",number(3)}}));
    put(result, "erc", object({{"rule_severities",object({{"pin_not_driven",string("warning")}})}}));
    return dump(result) + "\n";
}
std::size_t remove_stale_sheet_pages(const fs::path& directory, const std::string& suffix, const BoardSheetPages& drawn) {
    if (suffix.empty()) throw BoardSchematicError("stale page cleanup needs a file suffix");
    if (!fs::is_directory(directory)) return 0;
    std::vector<fs::path> stale;
    for (const auto& entry : fs::directory_iterator(directory)) {
        const auto file = entry.path().filename().string();
        if (!entry.is_regular_file() || file.size() <= suffix.size() || file.compare(file.size() - suffix.size(), suffix.size(), suffix) != 0) continue;
        const auto stem = file.substr(0, file.size() - suffix.size());
        const auto owner = drawn.count(stem) ? std::optional<std::string>(stem) : schematic_page_owner(stem);
        if (!owner) continue;
        const auto found = drawn.find(*owner);
        if (found == drawn.end() || std::find(found->second.begin(), found->second.end(), stem) != found->second.end()) continue;
        stale.push_back(entry.path());
    }
    for (const auto& path : stale) fs::remove(path);
    return stale.size();
}
KicadNetlist board_sheet_netlist(const KicadNetlist& extracted, const std::set<std::string>& sheets) {
    std::set<std::string> names;
    for (const auto& net : extracted) names.insert(net.first);
    KicadNetlist out; std::set<std::string> renamed;
    for (const auto& [name, pins] : extracted) {
        const auto slash = starts(name, "/") ? name.find('/', 1) : std::string::npos;
        const auto child = slash == std::string::npos ? std::string{} : name.substr(1, slash - 1);
        const auto owner = child.empty() || sheets.count(child) ? std::nullopt : schematic_page_owner(child);
        if (!owner || !sheets.count(*owner)) { out.emplace_back(name, pins); continue; }
        auto sheet_name = "/" + *owner + name.substr(slash);
        if (names.count(sheet_name) || !renamed.insert(sheet_name).second)
            throw BoardSchematicError("board netlist: page net " + repr(name) + " collides with " + repr(sheet_name));
        out.emplace_back(std::move(sheet_name), pins);
    }
    return out;
}
bool BoardSchematicResult::ok() const {
    return per_sheet_failures.empty() && board.ok() &&
        std::all_of(per_sheet.begin(), per_sheet.end(), [](const auto& s) { return s.ok(); });
}
BoardSchematicResult build_board_schematic(const std::vector<BoardSheetInput>& inputs, SymbolLibrary& library,
                                         const fs::path& outdir, const BoardSchematicOptions& options) {
    BoardSchematicResult out;
    std::vector<BoardSheetDesign> designs;
    BoardSheetPages drawn;
    auto slots = build_all_input_slots(inputs, library, options);
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        auto& slot = slots[i];
        if (options.counts && !slot.counts.empty()) {
            checked_quantization_merge(*options.counts, slot.counts);
        }
        if (slot.error) std::rethrow_exception(slot.error);
        for (const auto& [owner, page_name] : slot.drawn_entries) drawn[owner].push_back(page_name);
        for (auto& design : slot.designs) designs.push_back(std::move(design));
        for (auto& gate : slot.gates) out.per_sheet.push_back(std::move(gate));
    }
    auto hierarchy = make_board_hierarchy(designs, library, options.root_name, options.sheet_subdir, options.counts);
    const auto sheet_dir = outdir / options.sheet_subdir;
    fs::create_directories(sheet_dir);
    Scratch scratch;
    std::vector<fs::path> checks;
    checks.reserve(hierarchy.sheets.size());
    for (const auto& sheet : hierarchy.sheets) {
        const SchematicOptions child_options{"/" + hierarchy.root_uuid + "/" + sheet.symbol_uuid, options.root_name,
            schematic_stable_uuid({options.root_name, "sheet", sheet.name}), options.project_name};
        write(sheet_dir / (sheet.name + ".kicad_sch"), emit_schematic(sheet.design, resolver(library), child_options).text);
        auto verify = sheet.design;
        verify.standalone = true;
        const auto vpath = scratch.path / (sheet.name + ".uniqcheck.kicad_sch");
        write(vpath, emit_schematic(verify, resolver(library), {"","","",options.project_name}).text);
        checks.push_back(vpath);
    }
    remove_stale_sheet_pages(sheet_dir, ".kicad_sch", drawn);
    run_uniquified_netlist_checks(hierarchy, checks, options, out);
    out.root_path = outdir / board_file_name(options.root_name, BoardFileKind::Schematic);
    out.project_path = outdir / board_file_name(options.root_name, BoardFileKind::Project);
    write(out.root_path, emit_schematic(hierarchy.root, resolver(library), {"",options.root_name,hierarchy.root_uuid,options.project_name}).text);
    const auto existing = fs::exists(out.project_path) ? parse_json_file(out.project_path.string()) : object();
    write(out.project_path, board_project_json(existing, options.root_name));
    out.board = check_board_netlist(hierarchy.sheets, out.root_path,
        options.reports_dir.empty() ? outdir : options.reports_dir, library, options.extraction);
    out.report = format_board_schematic_report(hierarchy, out);
    return out;
}

namespace board_schematic_detail {
void remember_verified_electrical(const CircuitSheetIr& circuit, SymbolLibrary& library,
                                  const ElectricalValidationResult& result) {
    if (!result.ok()) return;
    const std::string key = electrical_fingerprint(circuit, library);
    if (key.empty()) return;
    auto& cache = verified_sheet_cache();
    std::lock_guard<std::mutex> lock(cache.mu);
    cache.electrical.emplace(key, result);
}
void remember_verified_visual(const SheetGeometry& geometry, const VisualResult& result) {
    if (!result.ok) return;
    const std::string key = visual_fingerprint(geometry.boxes, geometry.wires, geometry.junctions);
    if (key.empty()) return;
    auto& cache = verified_sheet_cache();
    std::lock_guard<std::mutex> lock(cache.mu);
    cache.visual.emplace(key, result);
}
}

}  // namespace schgen
