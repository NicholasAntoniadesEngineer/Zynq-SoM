#include "schgen/route_checkpoint.hpp"

#include "schgen/atomic_file.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <limits>
#include <mutex>
#include <unordered_map>

namespace schgen::route {
namespace {

constexpr NamedConstant checkpoint_byte_bits{"checkpoint_byte_bits", 8, "bits", "standard",
    "bits per byte in little-endian checkpoint encoding"};
[[maybe_unused]] constexpr std::array route_checkpoint_local_registry{checkpoint_byte_bits};

static_assert(sizeof(float) == sizeof(std::uint32_t));
static_assert(sizeof(double) == sizeof(std::uint64_t));

class Writer {
public:
    const std::vector<std::uint8_t>& data() const { return buf_; }

    void write_raw(const char* ptr, std::size_t len) {
        if (len == 0) return;
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(ptr);
        buf_.insert(buf_.end(), bytes, bytes + len);
    }

    template <typename Unsigned>
    void write_le(Unsigned v) {
        const std::size_t bits = static_cast<std::size_t>(checkpoint_byte_bits.value);
        const Unsigned mask = static_cast<Unsigned>(std::numeric_limits<std::uint8_t>::max());
        for (std::size_t i = 0; i < sizeof(Unsigned); ++i) {
            buf_.push_back(static_cast<std::uint8_t>((v >> (i * bits)) & mask));
        }
    }

    void write_u8(std::uint8_t v) { buf_.push_back(v); }
    void write_bool(bool v) { write_u8(v ? std::uint8_t{1} : std::uint8_t{0}); }
    void write_char(char v) { write_u8(static_cast<std::uint8_t>(v)); }
    void write_u32(std::uint32_t v) { write_le(v); }
    void write_i32(std::int32_t v) { write_le(static_cast<std::uint32_t>(v)); }
    void write_u64(std::uint64_t v) { write_le(v); }
    void write_i64(std::int64_t v) { write_le(static_cast<std::uint64_t>(v)); }
    void write_size(std::size_t v) { write_u64(static_cast<std::uint64_t>(v)); }

    void write_f32(float v) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        write_u32(bits);
    }

    void write_f64(double v) {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        write_u64(bits);
    }

    void write_str(const std::string& s) {
        write_size(s.size());
        write_raw(s.data(), s.size());
    }

    void write_point(const Point& p) {
        write_i64(p.x);
        write_i64(p.y);
    }

    void write_box(const Box& b) {
        write_i64(b.x0);
        write_i64(b.y0);
        write_i64(b.x1);
        write_i64(b.y1);
    }

    void write_shape(const Shape& s) {
        write_u8(s.count);
        write_i64(s.radius);
        for (const Point& pt : s.core) write_point(pt);
    }

    void write_item(const Item& item) {
        write_u8(static_cast<std::uint8_t>(item.kind));
        write_i32(static_cast<std::int32_t>(item.net));
        write_size(item.first);
        write_size(item.last);
        write_shape(item.shape);
        write_i64(item.drill);
        write_str(item.owner);
        write_i64(item.clearance);
        write_bool(item.sense);
        write_i64(item.guard);
    }

    void write_lane(const Lane& lane) {
        write_box(lane.box);
        write_size(lane.layer);
        write_i32(static_cast<std::int32_t>(lane.net));
        write_size(lane.stub);
        write_point(lane.mouth);
    }

    void write_path(const Path& path) {
        write_size(path.items.size());
        for (const Item& item : path.items) write_item(item);
        write_f64(path.length);
        write_size(path.vias);
        write_i64(path.least_width);
    }

    void write_outcome(const NetOutcome& o) {
        write_i32(static_cast<std::int32_t>(o.net));
        write_size(o.links);
        write_size(o.joined);
        write_size(o.vias);
        write_f64(o.length);
        write_i64(o.least_width);
        write_str(o.failure);
        write_bool(o.spent);
    }

    template <typename T, typename Fn>
    void write_vec(const std::vector<T>& vec, Fn&& fn) {
        write_size(vec.size());
        for (const T& elem : vec) fn(elem);
    }

    void write_size_vec(const std::vector<std::size_t>& vec) {
        write_vec(vec, [&](std::size_t v) { write_size(v); });
    }

    void write_str_vec(const std::vector<std::string>& vec) {
        write_vec(vec, [&](const std::string& v) { write_str(v); });
    }

    void write_char_vec(const std::vector<char>& vec) {
        write_vec(vec, [&](char v) { write_char(v); });
    }

private:
    std::vector<std::uint8_t> buf_;
};

class Reader {
public:
    Reader(const std::vector<std::uint8_t>& data, std::string path)
        : data_(data), path_(std::move(path)) {}

    bool at_end() const { return pos_ == data_.size(); }

    void read_raw(char* dst, std::size_t len) {
        if (len > data_.size() - pos_) {
            throw RouteError("route checkpoint: unexpected end of file in " + path_);
        }
        if (len > 0) std::memcpy(dst, data_.data() + pos_, len);
        pos_ += len;
    }

    template <typename Unsigned>
    Unsigned read_le() {
        if (sizeof(Unsigned) > data_.size() - pos_) {
            throw RouteError("route checkpoint: unexpected end of file in " + path_);
        }
        const std::size_t bits = static_cast<std::size_t>(checkpoint_byte_bits.value);
        Unsigned out = 0;
        for (std::size_t i = 0; i < sizeof(Unsigned); ++i) {
            out |= static_cast<Unsigned>(data_[pos_ + i]) << (i * bits);
        }
        pos_ += sizeof(Unsigned);
        return out;
    }

    std::uint8_t read_u8() {
        if (pos_ >= data_.size()) {
            throw RouteError("route checkpoint: unexpected end of file in " + path_);
        }
        return data_[pos_++];
    }

    bool read_bool() {
        const std::uint8_t v = read_u8();
        if (v != 0 && v != 1) {
            throw RouteError("route checkpoint: invalid boolean encoding in " + path_);
        }
        return v != 0;
    }

    char read_char() { return static_cast<char>(read_u8()); }
    std::uint32_t read_u32() { return read_le<std::uint32_t>(); }
    std::int32_t read_i32() { return static_cast<std::int32_t>(read_u32()); }
    std::uint64_t read_u64() { return read_le<std::uint64_t>(); }
    std::int64_t read_i64() { return static_cast<std::int64_t>(read_u64()); }

    std::size_t read_size() {
        const std::uint64_t v = read_u64();
        if (v > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
            throw RouteError("route checkpoint: size overflow in " + path_);
        }
        return static_cast<std::size_t>(v);
    }

    std::size_t read_count() {
        const std::size_t n = read_size();
        if (n > data_.size() - pos_) {
            throw RouteError("route checkpoint: truncated or corrupt vector length in " + path_);
        }
        return n;
    }

    float read_f32() {
        const std::uint32_t bits = read_u32();
        float v = 0;
        std::memcpy(&v, &bits, sizeof(v));
        return v;
    }

    double read_f64() {
        const std::uint64_t bits = read_u64();
        double v = 0;
        std::memcpy(&v, &bits, sizeof(v));
        return v;
    }

    std::string read_str() {
        const std::size_t len = read_count();
        std::string s(len, '\0');
        if (len > 0) read_raw(s.data(), len);
        return s;
    }

    Point read_point() {
        Point p;
        p.x = read_i64();
        p.y = read_i64();
        return p;
    }

    Box read_box() {
        Box b;
        b.x0 = read_i64();
        b.y0 = read_i64();
        b.x1 = read_i64();
        b.y1 = read_i64();
        return b;
    }

    Shape read_shape() {
        Shape s;
        s.count = read_u8();
        if (s.count > core_limit) {
            throw RouteError("route checkpoint: invalid shape point count in " + path_);
        }
        s.radius = read_i64();
        for (Point& pt : s.core) pt = read_point();
        return s;
    }

    Item read_item() {
        Item item;
        const std::uint8_t k = read_u8();
        if (k > static_cast<std::uint8_t>(ItemKind::keepout)) {
            throw RouteError("route checkpoint: invalid item kind in " + path_);
        }
        item.kind = static_cast<ItemKind>(k);
        item.net = static_cast<int>(read_i32());
        item.first = read_size();
        item.last = read_size();
        item.shape = read_shape();
        item.drill = read_i64();
        item.owner = read_str();
        item.clearance = read_i64();
        item.sense = read_bool();
        item.guard = read_i64();
        return item;
    }

    Lane read_lane() {
        Lane lane;
        lane.box = read_box();
        lane.layer = read_size();
        lane.net = static_cast<int>(read_i32());
        lane.stub = read_size();
        lane.mouth = read_point();
        return lane;
    }

    Path read_path() {
        Path path;
        const std::size_t n = read_count();
        path.items.reserve(n);
        for (std::size_t i = 0; i < n; ++i) path.items.push_back(read_item());
        path.length = read_f64();
        path.vias = read_size();
        path.least_width = read_i64();
        return path;
    }

    NetOutcome read_outcome() {
        NetOutcome o;
        o.net = static_cast<int>(read_i32());
        o.links = read_size();
        o.joined = read_size();
        o.vias = read_size();
        o.length = read_f64();
        o.least_width = read_i64();
        o.failure = read_str();
        o.spent = read_bool();
        return o;
    }

    std::vector<std::size_t> read_size_vec() {
        const std::size_t n = read_count();
        std::vector<std::size_t> out;
        out.reserve(n);
        for (std::size_t i = 0; i < n; ++i) out.push_back(read_size());
        return out;
    }

    std::vector<std::string> read_str_vec() {
        const std::size_t n = read_count();
        std::vector<std::string> out;
        out.reserve(n);
        for (std::size_t i = 0; i < n; ++i) out.push_back(read_str());
        return out;
    }

    std::vector<char> read_char_vec() {
        const std::size_t n = read_count();
        std::vector<char> out;
        out.reserve(n);
        for (std::size_t i = 0; i < n; ++i) out.push_back(read_char());
        return out;
    }

private:
    const std::vector<std::uint8_t>& data_;
    std::size_t pos_ = 0;
    std::string path_;
};

std::pair<RouteStage, std::uint64_t> parse_header_prefix(Reader& reader, const std::string& path) {
    std::string magic(checkpoint_magic.size(), '\0');
    reader.read_raw(magic.data(), magic.size());
    if (magic != checkpoint_magic) {
        throw RouteError("route checkpoint: invalid magic header in " + path);
    }
    const std::uint32_t version = reader.read_u32();
    if (version != static_cast<std::uint32_t>(constants::checkpoint_format_version.value)) {
        throw RouteError("route checkpoint: unsupported format version " + std::to_string(version) + " in " + path);
    }
    const std::uint8_t raw_stage = reader.read_u8();
    if (raw_stage > static_cast<std::uint8_t>(RouteStage::complete)) {
        throw RouteError("route checkpoint: invalid stage value in " + path);
    }
    const std::uint64_t order = reader.read_u64();
    return {static_cast<RouteStage>(raw_stage), order};
}

void write_report(Writer& w, const RunReport& r) {
    w.write_vec(r.nets, [&](const NetOutcome& o) { w.write_outcome(o); });
    w.write_size(r.links);
    w.write_size(r.joined);
    w.write_size(r.vias);
    w.write_size(r.passes);
    w.write_size(r.opened);
    w.write_size(r.ripped);
    w.write_size(r.first_joined);
    w.write_size(r.stubs);
    w.write_size(r.inward);
    w.write_size(r.drilled_stubs);
    w.write_size(r.tidied);
    w.write_f64(r.tidy_saved);
    w.write_size(r.pairs);
    w.write_size(r.coupled_pairs);
    w.write_size(r.pair_rounds);
    w.write_size(r.guarded);
    w.write_size(r.returns);
    w.write_size(r.bound_returns);
    w.write_size(r.signal_returns);
    w.write_size(r.unmatched_pairs);
    w.write_size(r.held);
    w.write_size(r.kept_opened);
    w.write_size(r.kelvin_pairs);
    w.write_size(r.kelvin_coupled);
    w.write_str_vec(r.bare_changes);
    w.write_f64(r.coupled_length);
    w.write_f64(r.breakout_length);
    w.write_str_vec(r.loose_pairs);
    w.write_str(r.global);
    w.write_str_vec(r.shut_pins);
    w.write_str_vec(r.held_pins);
    w.write_size(r.resumed);
    w.write_size(r.resumed_nets);
    w.write_size(r.kept_pairs);
    w.write_str_vec(r.lifted);
    w.write_vec(r.stages, [&](const RunStage& s) {
        w.write_str(s.name);
        w.write_f64(s.seconds);
        w.write_size(s.joined);
        w.write_size(s.gained);
    });
    w.write_vec(r.parts, [&](const RunPart& p) {
        w.write_str(p.name);
        w.write_f64(p.seconds);
        w.write_size(p.opened);
    });
    w.write_vec(r.pair_skews, [&](const std::pair<double, std::string>& e) {
        w.write_f64(e.first);
        w.write_str(e.second);
    });
    w.write_size(r.bus_groups);
    w.write_size(r.matched_bus_groups);
    w.write_size(r.meander_waves);
    w.write_f64(r.meander_length);
    w.write_vec(r.bus_skews, [&](const std::pair<double, std::string>& e) {
        w.write_f64(e.first);
        w.write_str(e.second);
    });
    w.write_f64(r.length);
    w.write_size_vec(r.pass_failures);
    w.write_size_vec(r.sensed);
    w.write_vec(r.terminals, [&](const TerminalState& ts) {
        w.write_i32(static_cast<std::int32_t>(ts.net));
        w.write_size(ts.pad);
        w.write_bool(ts.done);
        w.write_size_vec(ts.stub);
        w.write_vec(ts.copper, [&](const Item& item) { w.write_item(item); });
    });
    w.write_vec(r.coupled_nets, [&](int n) { w.write_i32(static_cast<std::int32_t>(n)); });
    w.write_vec(r.lanes, [&](const Lane& lane) { w.write_lane(lane); });
    w.write_f64(r.global_overuse);
    w.write_bool(r.stopped);
    w.write_str_vec(r.crowded_cells);
}

RunReport read_report(Reader& r) {
    RunReport out;
    const std::size_t nets_count = r.read_count();
    out.nets.reserve(nets_count);
    for (std::size_t i = 0; i < nets_count; ++i) out.nets.push_back(r.read_outcome());
    out.links = r.read_size();
    out.joined = r.read_size();
    out.vias = r.read_size();
    out.passes = r.read_size();
    out.opened = r.read_size();
    out.ripped = r.read_size();
    out.first_joined = r.read_size();
    out.stubs = r.read_size();
    out.inward = r.read_size();
    out.drilled_stubs = r.read_size();
    out.tidied = r.read_size();
    out.tidy_saved = r.read_f64();
    out.pairs = r.read_size();
    out.coupled_pairs = r.read_size();
    out.pair_rounds = r.read_size();
    out.guarded = r.read_size();
    out.returns = r.read_size();
    out.bound_returns = r.read_size();
    out.signal_returns = r.read_size();
    out.unmatched_pairs = r.read_size();
    out.held = r.read_size();
    out.kept_opened = r.read_size();
    out.kelvin_pairs = r.read_size();
    out.kelvin_coupled = r.read_size();
    out.bare_changes = r.read_str_vec();
    out.coupled_length = r.read_f64();
    out.breakout_length = r.read_f64();
    out.loose_pairs = r.read_str_vec();
    out.global = r.read_str();
    out.shut_pins = r.read_str_vec();
    out.held_pins = r.read_str_vec();
    out.resumed = r.read_size();
    out.resumed_nets = r.read_size();
    out.kept_pairs = r.read_size();
    out.lifted = r.read_str_vec();
    const std::size_t stages_count = r.read_count();
    out.stages.reserve(stages_count);
    for (std::size_t i = 0; i < stages_count; ++i) {
        RunStage s;
        s.name = r.read_str();
        s.seconds = r.read_f64();
        s.joined = r.read_size();
        s.gained = r.read_size();
        out.stages.push_back(std::move(s));
    }
    const std::size_t parts_count = r.read_count();
    out.parts.reserve(parts_count);
    for (std::size_t i = 0; i < parts_count; ++i) {
        RunPart p;
        p.name = r.read_str();
        p.seconds = r.read_f64();
        p.opened = r.read_size();
        out.parts.push_back(std::move(p));
    }
    const std::size_t pair_skews_count = r.read_count();
    out.pair_skews.reserve(pair_skews_count);
    for (std::size_t i = 0; i < pair_skews_count; ++i) {
        const double gap = r.read_f64();
        out.pair_skews.emplace_back(gap, r.read_str());
    }
    out.bus_groups = r.read_size();
    out.matched_bus_groups = r.read_size();
    out.meander_waves = r.read_size();
    out.meander_length = r.read_f64();
    const std::size_t bus_skews_count = r.read_count();
    out.bus_skews.reserve(bus_skews_count);
    for (std::size_t i = 0; i < bus_skews_count; ++i) {
        const double gap = r.read_f64();
        out.bus_skews.emplace_back(gap, r.read_str());
    }
    out.length = r.read_f64();
    out.pass_failures = r.read_size_vec();
    out.sensed = r.read_size_vec();
    const std::size_t terms_count = r.read_count();
    out.terminals.reserve(terms_count);
    for (std::size_t i = 0; i < terms_count; ++i) {
        TerminalState ts;
        ts.net = static_cast<int>(r.read_i32());
        ts.pad = r.read_size();
        ts.done = r.read_bool();
        ts.stub = r.read_size_vec();
        const std::size_t copper_count = r.read_count();
        ts.copper.reserve(copper_count);
        for (std::size_t c = 0; c < copper_count; ++c) ts.copper.push_back(r.read_item());
        out.terminals.push_back(std::move(ts));
    }
    const std::size_t coupled_count = r.read_count();
    out.coupled_nets.reserve(coupled_count);
    for (std::size_t i = 0; i < coupled_count; ++i) out.coupled_nets.push_back(static_cast<int>(r.read_i32()));
    const std::size_t lanes_count = r.read_count();
    out.lanes.reserve(lanes_count);
    for (std::size_t i = 0; i < lanes_count; ++i) out.lanes.push_back(r.read_lane());
    out.global_overuse = r.read_f64();
    out.stopped = r.read_bool();
    out.crowded_cells = r.read_str_vec();
    return out;
}

void write_state(Writer& w, const CheckpointState& st) {
    w.write_i32(static_cast<std::int32_t>(st.net));
    w.write_str(st.net_name);
    w.write_size(st.term_count);
    w.write_size_vec(st.items);
    w.write_char_vec(st.done);
    w.write_outcome(st.outcome);
    w.write_vec(st.walls, [&](int n) { w.write_i32(static_cast<std::int32_t>(n)); });
    w.write_size(st.crossing);
    w.write_bool(st.through.has_value());
    if (st.through) w.write_path(*st.through);
    w.write_size(st.through_terminal);
    w.write_vec(st.stubs, [&](const std::vector<std::size_t>& v) { w.write_size_vec(v); });
    w.write_bool(st.coupled);
    w.write_str(st.tried);
    w.write_vec(st.drops, [&](const std::vector<std::size_t>& v) { w.write_size_vec(v); });
    w.write_char_vec(st.leans);
    w.write_size_vec(st.wall_items);
    w.write_vec(st.paths, [&](const CheckpointLaid& p) {
        w.write_size_vec(p.items);
        w.write_f64(p.length);
        w.write_size(p.vias);
        w.write_bool(p.coupled);
        w.write_size_vec(p.trunk_items);
    });
    w.write_vec(st.sensed, [&](const std::vector<std::size_t>& v) { w.write_size_vec(v); });
    w.write_char_vec(st.held);
    w.write_bool(st.resumed);
    w.write_bool(st.planned_rail);
    w.write_bool(st.kelvin_coupled);
    w.write_f64(st.sensed_length);
    w.write_size(st.sensed_vias);
}

CheckpointState read_state(Reader& r) {
    CheckpointState st;
    st.net = static_cast<int>(r.read_i32());
    st.net_name = r.read_str();
    st.term_count = r.read_size();
    st.items = r.read_size_vec();
    st.done = r.read_char_vec();
    st.outcome = r.read_outcome();
    const std::size_t walls_count = r.read_count();
    st.walls.reserve(walls_count);
    for (std::size_t i = 0; i < walls_count; ++i) st.walls.push_back(static_cast<int>(r.read_i32()));
    st.crossing = r.read_size();
    if (r.read_bool()) st.through = r.read_path();
    st.through_terminal = r.read_size();
    const std::size_t stubs_count = r.read_count();
    st.stubs.reserve(stubs_count);
    for (std::size_t i = 0; i < stubs_count; ++i) st.stubs.push_back(r.read_size_vec());
    st.coupled = r.read_bool();
    st.tried = r.read_str();
    const std::size_t drops_count = r.read_count();
    st.drops.reserve(drops_count);
    for (std::size_t i = 0; i < drops_count; ++i) st.drops.push_back(r.read_size_vec());
    st.leans = r.read_char_vec();
    st.wall_items = r.read_size_vec();
    const std::size_t paths_count = r.read_count();
    st.paths.reserve(paths_count);
    for (std::size_t i = 0; i < paths_count; ++i) {
        CheckpointLaid p;
        p.items = r.read_size_vec();
        p.length = r.read_f64();
        p.vias = r.read_size();
        p.coupled = r.read_bool();
        p.trunk_items = r.read_size_vec();
        st.paths.push_back(std::move(p));
    }
    const std::size_t sensed_count = r.read_count();
    st.sensed.reserve(sensed_count);
    for (std::size_t i = 0; i < sensed_count; ++i) st.sensed.push_back(r.read_size_vec());
    st.held = r.read_char_vec();
    st.resumed = r.read_bool();
    st.planned_rail = r.read_bool();
    st.kelvin_coupled = r.read_bool();
    st.sensed_length = r.read_f64();
    st.sensed_vias = r.read_size();
    return st;
}

void write_global(Writer& w, const GlobalGuide& guide, const GlobalReport& report) {
    w.write_box(guide.box);
    w.write_i64(guide.cell);
    w.write_size(guide.columns);
    w.write_size(guide.rows);
    w.write_vec(guide.slot_of, [&](std::int32_t v) { w.write_i32(v); });
    std::vector<std::pair<int, const std::vector<std::uint32_t>*>> sorted_nodes;
    sorted_nodes.reserve(guide.nodes.size());
    for (const auto& [net, way] : guide.nodes) sorted_nodes.emplace_back(net, &way);
    std::sort(sorted_nodes.begin(), sorted_nodes.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    w.write_size(sorted_nodes.size());
    for (const auto& [net, way] : sorted_nodes) {
        w.write_i32(static_cast<std::int32_t>(net));
        w.write_vec(*way, [&](std::uint32_t node) { w.write_u32(node); });
    }
    w.write_size(report.rounds);
    w.write_size(report.kept);
    w.write_size(report.nets);
    w.write_size(report.links);
    w.write_size(report.vias);
    w.write_vec(report.overuse, [&](double v) { w.write_f64(v); });
    w.write_str_vec(report.crowded);
    w.write_str(report.text);
}

void read_global(Reader& r, GlobalGuide& guide, GlobalReport& report) {
    guide.box = r.read_box();
    guide.cell = r.read_i64();
    guide.columns = r.read_size();
    guide.rows = r.read_size();
    const std::size_t slot_count = r.read_count();
    guide.slot_of.reserve(slot_count);
    for (std::size_t i = 0; i < slot_count; ++i) guide.slot_of.push_back(r.read_i32());
    const std::size_t node_nets = r.read_count();
    guide.nodes.clear();
    guide.nodes.reserve(node_nets);
    for (std::size_t i = 0; i < node_nets; ++i) {
        const int net = static_cast<int>(r.read_i32());
        const std::size_t way_len = r.read_count();
        std::vector<std::uint32_t> way;
        way.reserve(way_len);
        for (std::size_t j = 0; j < way_len; ++j) way.push_back(r.read_u32());
        guide.nodes.emplace(net, std::move(way));
    }
    report.rounds = r.read_size();
    report.kept = r.read_size();
    report.nets = r.read_size();
    report.links = r.read_size();
    report.vias = r.read_size();
    const std::size_t overuse_count = r.read_count();
    report.overuse.reserve(overuse_count);
    for (std::size_t i = 0; i < overuse_count; ++i) report.overuse.push_back(r.read_f64());
    report.crowded = r.read_str_vec();
    report.text = r.read_str();
}

void write_congestion(Writer& w, const std::vector<double>& tolls, const CongestionMap& congestion) {
    w.write_vec(tolls, [&](double v) { w.write_f64(v); });
    w.write_box(congestion.box);
    w.write_i64(congestion.cell);
    w.write_size(congestion.columns);
    w.write_size(congestion.rows);
    w.write_size(congestion.layers);
    w.write_vec(congestion.track, [&](float v) { w.write_f32(v); });
    w.write_vec(congestion.via, [&](float v) { w.write_f32(v); });
}

void read_congestion(Reader& r, std::vector<double>& tolls, CongestionMap& congestion) {
    const std::size_t tolls_count = r.read_count();
    tolls.reserve(tolls_count);
    for (std::size_t i = 0; i < tolls_count; ++i) tolls.push_back(r.read_f64());
    congestion.box = r.read_box();
    congestion.cell = r.read_i64();
    congestion.columns = r.read_size();
    congestion.rows = r.read_size();
    congestion.layers = r.read_size();
    const std::size_t track_count = r.read_count();
    congestion.track.reserve(track_count);
    for (std::size_t i = 0; i < track_count; ++i) congestion.track.push_back(r.read_f32());
    const std::size_t via_count = r.read_count();
    congestion.via.reserve(via_count);
    for (std::size_t i = 0; i < via_count; ++i) congestion.via.push_back(r.read_f32());
}

struct MemoryCheckpointEntry {
    RouteCheckpoint ckpt;
    bool has_board_tag = false;
    std::size_t board_size = 0;
    std::size_t board_hash = 0;
};

struct MemoryCheckpointStore {
    std::mutex mutex;
    std::unordered_map<std::string, MemoryCheckpointEntry> entries;
    std::atomic<std::uint64_t> next_id{0};
};

MemoryCheckpointStore& memory_checkpoint_store() {
    static auto* store = new MemoryCheckpointStore();
    return *store;
}

}

bool is_memory_route_checkpoint(const std::string& path) {
    return path.size() >= memory_checkpoint_prefix.size() &&
           path.compare(0, memory_checkpoint_prefix.size(), memory_checkpoint_prefix) == 0;
}

std::string allocate_memory_route_checkpoint_key() {
    const std::uint64_t id = memory_checkpoint_store().next_id.fetch_add(1, std::memory_order_relaxed) + 1;
    return std::string(memory_checkpoint_prefix) + "pairs_" + std::to_string(id);
}

void release_memory_route_checkpoint(const std::string& key) {
    if (!is_memory_route_checkpoint(key)) return;
    MemoryCheckpointStore& store = memory_checkpoint_store();
    std::lock_guard<std::mutex> lock(store.mutex);
    store.entries.erase(key);
}

void tag_memory_route_checkpoint_board(const std::string& key, std::size_t board_size, std::size_t board_hash) {
    if (!is_memory_route_checkpoint(key)) return;
    MemoryCheckpointStore& store = memory_checkpoint_store();
    std::lock_guard<std::mutex> lock(store.mutex);
    const auto it = store.entries.find(key);
    if (it == store.entries.end()) return;
    it->second.has_board_tag = true;
    it->second.board_size = board_size;
    it->second.board_hash = board_hash;
}

bool memory_route_checkpoint_matches_board(const std::string& key, std::size_t board_size, std::size_t board_hash) {
    if (!is_memory_route_checkpoint(key)) return false;
    MemoryCheckpointStore& store = memory_checkpoint_store();
    std::lock_guard<std::mutex> lock(store.mutex);
    const auto it = store.entries.find(key);
    if (it == store.entries.end()) return false;
    return it->second.has_board_tag && it->second.board_size == board_size && it->second.board_hash == board_hash;
}

void save_route_checkpoint(const std::string& path, const RouteCheckpoint& ckpt) {
    if (ckpt.stage > RouteStage::complete) {
        throw RouteError("route checkpoint: invalid stage for save");
    }
    if (is_memory_route_checkpoint(path)) {
        MemoryCheckpointStore& store = memory_checkpoint_store();
        std::lock_guard<std::mutex> lock(store.mutex);
        MemoryCheckpointEntry& entry = store.entries[path];
        entry.ckpt = ckpt;
        return;
    }
    try {
        Writer w;
        w.write_raw(checkpoint_magic.data(), checkpoint_magic.size());
        w.write_u32(static_cast<std::uint32_t>(constants::checkpoint_format_version.value));
        w.write_u8(static_cast<std::uint8_t>(ckpt.stage));
        w.write_u64(ckpt.order);
        w.write_size(ckpt.board_fixed_count);
        w.write_size(ckpt.board_nets_count);
        w.write_size(ckpt.board_layers_count);
        w.write_size(ckpt.fixed_watermark);
        w.write_vec(ckpt.items, [&](const Item& item) { w.write_item(item); });
        w.write_vec(ckpt.states, [&](const CheckpointState& st) { write_state(w, st); });
        w.write_vec(ckpt.lanes, [&](const Lane& lane) { w.write_lane(lane); });
        w.write_bool(ckpt.has_keeper);
        if (ckpt.has_keeper) {
            w.write_vec(ckpt.keeper_keeps, [&](const CheckpointKeep& k) {
                w.write_size(k.state_idx);
                w.write_size(k.terminal_idx);
                w.write_bool(k.probed);
                w.write_vec(k.witness, [&](const Item& item) { w.write_item(item); });
                w.write_box(k.reach);
                w.write_size(k.exhausted_probes);
            });
            w.write_size(ckpt.keeper_held);
            w.write_size(ckpt.keeper_opened);
            w.write_str_vec(ckpt.keeper_notes);
            w.write_char_vec(ckpt.settled);
        }
        w.write_bool(ckpt.has_global);
        if (ckpt.has_global) write_global(w, ckpt.global_guide, ckpt.global_report);
        w.write_bool(ckpt.has_congestion);
        if (ckpt.has_congestion) write_congestion(w, ckpt.tolls, ckpt.congestion);
        write_report(w, ckpt.report);
        write_atomic_file(path, w.data());
    } catch (const RouteError&) {
        throw;
    } catch (const std::exception& err) {
        throw RouteError(std::string("route checkpoint: failed to save ") + path + ": " + err.what());
    }
}

std::pair<RouteStage, std::uint64_t> peek_route_checkpoint_header(const std::string& path) {
    if (is_memory_route_checkpoint(path)) {
        MemoryCheckpointStore& store = memory_checkpoint_store();
        std::lock_guard<std::mutex> lock(store.mutex);
        const auto it = store.entries.find(path);
        if (it == store.entries.end()) throw RouteError("route checkpoint: memory checkpoint not found: " + path);
        return {it->second.ckpt.stage, it->second.ckpt.order};
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw RouteError("route checkpoint: cannot open " + path + ": " + std::strerror(errno));
    }
    const std::size_t prefix_len =
        checkpoint_magic.size() + sizeof(std::uint32_t) + sizeof(std::uint8_t) + sizeof(std::uint64_t);
    std::vector<std::uint8_t> buf(prefix_len);
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    if (in.gcount() != static_cast<std::streamsize>(buf.size())) {
        throw RouteError("route checkpoint: truncated header in " + path);
    }
    Reader reader(buf, path);
    return parse_header_prefix(reader, path);
}

RouteCheckpoint load_route_checkpoint(const std::string& path) {
    if (is_memory_route_checkpoint(path)) {
        MemoryCheckpointStore& store = memory_checkpoint_store();
        std::lock_guard<std::mutex> lock(store.mutex);
        const auto it = store.entries.find(path);
        if (it == store.entries.end()) throw RouteError("route checkpoint: memory checkpoint not found: " + path);
        return it->second.ckpt;
    }
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        throw RouteError("route checkpoint: cannot open " + path + ": " + std::strerror(errno));
    }
    const std::ifstream::pos_type end_pos = in.tellg();
    if (end_pos < 0) {
        throw RouteError("route checkpoint: cannot size " + path);
    }
    const std::size_t total_size = static_cast<std::size_t>(end_pos);
    std::vector<std::uint8_t> data(total_size);
    in.seekg(0, std::ios::beg);
    if (total_size > 0) {
        in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(total_size));
        if (!in || in.gcount() != static_cast<std::streamsize>(total_size)) {
            throw RouteError("route checkpoint: failed to read " + path);
        }
    }
    Reader reader(data, path);
    const auto [stage, order] = parse_header_prefix(reader, path);
    RouteCheckpoint ckpt;
    ckpt.stage = stage;
    ckpt.order = order;
    ckpt.board_fixed_count = reader.read_size();
    ckpt.board_nets_count = reader.read_size();
    ckpt.board_layers_count = reader.read_size();
    ckpt.fixed_watermark = reader.read_size();
    const std::size_t items_count = reader.read_count();
    ckpt.items.reserve(items_count);
    for (std::size_t i = 0; i < items_count; ++i) ckpt.items.push_back(reader.read_item());
    const std::size_t states_count = reader.read_count();
    ckpt.states.reserve(states_count);
    for (std::size_t i = 0; i < states_count; ++i) ckpt.states.push_back(read_state(reader));
    const std::size_t lanes_count = reader.read_count();
    ckpt.lanes.reserve(lanes_count);
    for (std::size_t i = 0; i < lanes_count; ++i) ckpt.lanes.push_back(reader.read_lane());
    ckpt.has_keeper = reader.read_bool();
    if (ckpt.has_keeper) {
        const std::size_t keeps_count = reader.read_count();
        ckpt.keeper_keeps.reserve(keeps_count);
        for (std::size_t i = 0; i < keeps_count; ++i) {
            CheckpointKeep k;
            k.state_idx = reader.read_size();
            k.terminal_idx = reader.read_size();
            k.probed = reader.read_bool();
            const std::size_t witness_count = reader.read_count();
            k.witness.reserve(witness_count);
            for (std::size_t j = 0; j < witness_count; ++j) k.witness.push_back(reader.read_item());
            k.reach = reader.read_box();
            k.exhausted_probes = reader.read_size();
            ckpt.keeper_keeps.push_back(std::move(k));
        }
        ckpt.keeper_held = reader.read_size();
        ckpt.keeper_opened = reader.read_size();
        ckpt.keeper_notes = reader.read_str_vec();
        ckpt.settled = reader.read_char_vec();
    }
    ckpt.has_global = reader.read_bool();
    if (ckpt.has_global) read_global(reader, ckpt.global_guide, ckpt.global_report);
    ckpt.has_congestion = reader.read_bool();
    if (ckpt.has_congestion) read_congestion(reader, ckpt.tolls, ckpt.congestion);
    ckpt.report = read_report(reader);
    if (!reader.at_end()) {
        throw RouteError("route checkpoint: trailing bytes in " + path);
    }
    return ckpt;
}

}
