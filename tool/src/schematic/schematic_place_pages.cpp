#include "schematic_place_internal.hpp"

#include "schgen/occupancy.hpp"

#include <cctype>
#include <iomanip>
#include <locale>
#include <sstream>

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace schgen::schematic_place {
namespace {
constexpr double TALL_SHEET_MM = 244.0, GROUND_CELL_LIFT = 2 * U, A3_FIT_W = 390.0, A3_FIT_H = 265.0;
bool auxiliary(const CircuitPartIr& p) {
    return p.lib_id == "Connector:TestPoint" || p.lib_id == "Mechanical:MountingHole_Pad";
}
bool rail(const CircuitNetIr& n) { return n.net_class == "power" || n.net_class == "ground"; }
std::string repr(const std::string& s) {
    const char quote = s.find('\'') != std::string::npos && s.find('"') == std::string::npos ? '"' : '\'';
    std::string out(1, quote);
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char ch : s) {
        if (ch == quote || ch == '\\') out += '\\';
        if (ch == '\n') out += "\\n";
        else if (ch == '\r') out += "\\r";
        else if (ch == '\t') out += "\\t";
        else if (ch < 32 || ch == 127) { out += "\\x"; out += hex[ch >> 4]; out += hex[ch & 15]; }
        else out += static_cast<char>(ch);
    }
    return out + quote;
}
template <typename Range> std::string repr_list(const Range& values) {
    std::string out = "[";
    for (const auto& s : values) { if (out.size() > 1) out += ", "; out += repr(s); }
    return out + "]";
}
VisualBox visual(const Box4& b, const std::string& kind, const std::string& owner) {
    return {b.x0, b.y0, b.x1, b.y1, kind, owner};
}
struct Bounds {
    bool present = false;
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    void add(double x, double y) {
        if (!present) { x0 = x1 = x; y0 = y1 = y; present = true; }
        else { x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
    }
    void boxes(const std::vector<VisualBox>& boxes) {
        for (const auto& b : boxes) { add(b.x0, b.y0); add(b.x1, b.y1); }
    }
};
void translate_route(SchematicRoutedSheet& r, double dx, double dy) {
    for (auto& s : r.segs) {
        s.x0 = py_round(s.x0 + dx, 3); s.y0 = py_round(s.y0 + dy, 3);
        s.x1 = py_round(s.x1 + dx, 3); s.y1 = py_round(s.y1 + dy, 3);
    }
    for (auto& p : r.junctions) { p.x = py_round(p.x + dx, 3); p.y = py_round(p.y + dy, 3); }
}
std::set<std::string> path_links(const CircuitSheetIr& c) {
    std::set<std::string> hinted, out;
    for (const auto& h : c.hints) if (h.style == "path") hinted.insert(h.net);
    std::map<std::string, std::set<std::string>> rails;
    for (const auto& n : c.nets) if (n.net_class == "power") for (const auto& p : n.pins) rails[p.ref].insert(n.name);
    for (const auto& [ref, names] : rails)
        if (names.size() == 2 && hinted.count(*names.begin()) && hinted.count(*names.rbegin())) out.insert(ref);
    return out;
}
std::string part_count(std::size_t n) { return std::to_string(n) + (n == 1 ? " part" : " parts"); }
std::string unsplittable(const CircuitSheetIr& c, const std::vector<std::set<std::string>>& blobs, const std::string& failure) {
    return "sheet " + repr(c.name) + " cannot be paged: "
        + (blobs.empty() ? std::string("it holds no part")
                         : "one signal blob of " + part_count(blobs.front().size()) + " " + repr_list(blobs.front()) + " holds the whole sheet")
        + ", and a page is cut only along power, ground and port nets; single-page failure:\n" + failure;
}
std::string unplaceable(const CircuitSheetIr& c, const PagePlan& plan, std::size_t page, const std::string& failure) {
    const auto& refs = plan.bins[page];
    const auto where = "sheet " + repr(c.name) + " page " + std::to_string(page + 1) + " of " + std::to_string(plan.bins.size());
    const auto what = plan.members[page].size() == 1
        ? "signal blob of " + part_count(refs.size()) + " " + repr_list(refs) + " cannot be drawn on one page on its own"
        : std::to_string(plan.members[page].size()) + " signal blobs of " + part_count(refs.size()) + " " + repr_list(refs)
            + " passed the page fit test but not the full placement";
    std::string sizes;
    for (const auto& blob : plan.blobs) sizes += (sizes.empty() ? "" : ", ") + std::to_string(blob.size());
    return where + " cannot be placed: " + what + " (the sheet's " + std::to_string(plan.blobs.size()) + " signal blobs hold "
        + sizes + " parts); last failure:\n" + failure;
}
void require_page_cover(const CircuitSheetIr& c, const std::vector<SchematicPlacedPage>& pages) {
    using Pin = std::tuple<std::string, std::string, std::string, std::string>;
    std::multiset<std::string> parts, drawn_parts;
    std::multiset<Pin> pins, drawn_pins;
    std::multiset<std::pair<std::string, std::string>> nc, drawn_nc;
    for (const auto& p : c.parts) parts.insert(p.ref);
    for (const auto& n : c.nets) for (const auto& p : n.pins) pins.emplace(n.name, n.net_class, p.ref, p.pin);
    for (const auto& p : c.nc) nc.emplace(p.ref, p.pin);
    for (const auto& page : pages) {
        for (const auto& p : page.circuit.parts) drawn_parts.insert(p.ref);
        for (const auto& n : page.circuit.nets) for (const auto& p : n.pins) drawn_pins.emplace(n.name, n.net_class, p.ref, p.pin);
        for (const auto& p : page.circuit.nc) drawn_nc.emplace(p.ref, p.pin);
    }
    if (parts != drawn_parts || pins != drawn_pins || nc != drawn_nc)
        throw SchematicPlaceError("sheet " + repr(c.name) + ": its pages do not draw every part, net pin and no-connect exactly once");
}
std::string oversized(double w, double h) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "sheet " << std::fixed << std::setprecision(0) << py_round(w, 0) << 'x'
        << py_round(h, 0) << " mm exceeds even A3 (390x265)";
    return out.str();
}
}  // namespace

std::pair<CircuitSheetIr, Refs> split_auxiliary(const CircuitSheetIr& c) {
    Refs refs;
    for (const auto& p : c.parts) if (auxiliary(p)) refs.push_back(p.ref);
    std::sort(refs.begin(), refs.end(), [](const auto& a, const auto& b) {
        return std::make_pair(a.size(), a) < std::make_pair(b.size(), b);
    });
    CircuitSheetIr core = c;
    if (refs.empty()) return {std::move(core), std::move(refs)};
    const std::set<std::string> excluded(refs.begin(), refs.end());
    core.parts.erase(std::remove_if(core.parts.begin(), core.parts.end(),
        [&](const auto& p) { return excluded.count(p.ref); }), core.parts.end());
    for (auto& n : core.nets) n.pins.erase(std::remove_if(n.pins.begin(), n.pins.end(),
        [&](const auto& p) { return excluded.count(p.ref); }), n.pins.end());
    // Preserve empty nets, NC records, port metadata, loads and waivers exactly
    // as Python split(); this is an intermediate Engine snapshot, not a new IR.
    return {std::move(core), std::move(refs)};
}

void add_probe_row(Engine& eng, const CircuitSheetIr& c, const Refs& refs) {
    if (refs.empty()) return;
    auto& pl = eng.pl;
    const auto ex = eng._extent();
    const bool vertical = ex.y1 - ex.y0 > TALL_SHEET_MM;
    double fx = vertical ? eng.gceil(ex.x1 + 8 * U) : eng.gsnap(ex.x0 + 4 * U);
    double row_y = vertical ? eng.gsnap(ex.y0 + 4 * U) : eng.gceil(ex.y1 + 6 * U);
    const double row_x0 = fx;
    const double wrap_at = std::min(ex.x0 + std::max(140.0, 0.5 * (ex.x1 - ex.x0)),
                                    (ex.x0 + ex.x1) / 2 + 20.0);
    std::map<std::string, const CircuitPartIr*> parts;
    std::map<std::string, const CircuitNetIr*> net_by_ref;
    for (const auto& p : c.parts) parts.emplace(p.ref, &p);
    for (const auto& n : c.nets) for (const auto& p : n.pins) net_by_ref.emplace(p.ref, &n);
    auto net_of = [&](const std::string& ref) -> const CircuitNetIr& {
        const auto it = net_by_ref.find(ref);
        // Do not retry an unnetted auxiliary as if it were geometric congestion.
        if (it == net_by_ref.end()) throw std::invalid_argument(ref + ": test point carries no net");
        return *it->second;
    };
    for (std::size_t i = 0; i < refs.size(); ++i) {
        const auto& ref = refs[i];
        const auto& n = net_of(ref);
        const auto found = parts.find(ref);
        if (found == parts.end()) throw std::invalid_argument("unknown auxiliary part " + repr(ref));
        const auto& p = *found->second;
        const bool ground_after_high = n.net_class != "ground" && i + 1 < refs.size()
            && net_of(refs[i + 1]).net_class == "ground";
        const auto rw = text_wh(ref).first, vw = text_wh(p.value).first;
        if (!vertical) {
            const auto cell_right = std::max(0.76 + 0.42 + std::max(rw, vw), text_wh(n.name).first + 1.0);
            if (fx > row_x0 && fx + cell_right > wrap_at) { fx = row_x0; row_y = eng.gceil(row_y + 13 * U); }
        }
        Point tp;
        int rotation;
        if (n.net_class == "ground") {
            tp = {fx, row_y}; rotation = 0;
            pl.plan(n.name, {{fx, row_y}, {fx, row_y + 2 * U}});
            eng.power(n.name, fx, row_y + 2 * U, 0);  // Ground symbol, downward.
        } else if (n.net_class == "power") {
            eng.power(n.name, fx, row_y, 0, false);
            pl.plan(n.name, {{fx, row_y}, {fx, row_y + 2 * U}});
            tp = {fx, row_y + 2 * U}; rotation = 180;
        } else {
            const bool exported = std::any_of(pl.hlabels.begin(), pl.hlabels.end(),
                [&](const auto& h) { return h.name == n.name; });
            double stub = 2 * U;
            if (n.net_class == "port" && !exported) {
                // A local label alone disconnects probe-only PORTs in hierarchy.
                eng.label(n.name, fx, row_y, 0); stub = 4 * U;
            } else {
                const bool labelled = std::any_of(pl.llabels.begin(), pl.llabels.end(),
                    [&](const auto& l) { return l.name == n.name; });
                eng.llabel(n.name, fx, row_y, 0);
                if (eng.sp.compact && labelled && n.net_class == "signal") eng._bridge(n.name);
                if (eng.sp.refine && !labelled && n.net_class == "signal" && std::any_of(eng._open_stubs.begin(), eng._open_stubs.end(),
                        [&](const auto& stub) { return stub.net == n.name; })) {
                    eng._bridge(n.name); eng._label_open_stubs();
                }
            }
            pl.plan(n.name, {{fx, row_y}, {fx, row_y + stub}});
            tp = {fx, row_y + stub}; rotation = 180;
        }
        const auto& symbol = eng.lib.get(p.lib_id);
        const auto body = body_box_page(symbol, tp.first, tp.second, rotation, "body", ref, p.unit);
        const auto cy = (body.y0 + body.y1) / 2;
        const SchematicTextPosition rp{body.x1 + 0.42 + rw / 2, cy - 1.27, 0};
        const SchematicTextPosition vp{body.x1 + 0.42 + vw / 2, cy + 1.27, 0};
        pl.parts.push_back({ref, p.lib_id, p.value, tp.first, tp.second, rotation, p.footprint, rp, vp, p.unit});
        pl.boxes.push_back(body);
        pl.boxes.push_back(visual(centered_box(ref, rp.x, rp.y), "reference", ref));
        pl.boxes.push_back(visual(centered_box(p.value, vp.x, vp.y), "value", ref));
        eng._done.insert(ref);
        if (vertical) row_y = eng.gceil(row_y + 2 * U + 4.064 + 4 * U + (ground_after_high ? GROUND_CELL_LIFT : 0.0));
        else {
            const double right = std::max({body.x1 + 0.42 + rw, body.x1 + 0.42 + vw, fx + text_wh(n.name).first + 1.0});
            fx = eng.gceil(right + std::max(eng.sp.flag_pitch - 6 * U, 2 * U) + 2 * U);
        }
    }
}

void translate(SchematicPlacement& pl, double dx, double dy) {
    auto move = [&](double& x, double& y) { x = py_round(x + dx, 3); y = py_round(y + dy, 3); };
    auto text = [&](std::optional<SchematicTextPosition>& p) { if (p) move(p->x, p->y); };
    for (auto& p : pl.parts) { move(p.x, p.y); text(p.ref_pos); text(p.val_pos); }
    for (auto& p : pl.powers) { move(p.x, p.y); text(p.val_pos); }
    for (auto& p : pl.hlabels) move(p.x, p.y);
    for (auto& p : pl.llabels) move(p.x, p.y);
    for (auto& p : pl.no_connects) move(p.x, p.y);
    for (auto& entry : pl.plans) for (auto& path : entry.second) for (auto& p : path) move(p.first, p.second);
    for (auto& b : pl.boxes) { move(b.x0, b.y0); move(b.x1, b.y1); }
}
void center_on_sheet(SchematicPlacement& pl, QuantizationCounts* counts) {
    QuantizationCounts owned_counts;
    if (!counts) counts = &owned_counts;
    Bounds b; b.boxes(pl.boxes);
    for (const auto& entry : pl.plans) for (const auto& path : entry.second) for (const auto& p : path) b.add(p.first, p.second);
    if (!b.present) throw SchematicPlaceError("cannot center placement without boxes or planned points");
    const double cx = (b.x0 + b.x1) / 2, cy = (b.y0 + b.y1) / 2;
    translate(pl, gsnap(A4_CENTER.first - cx, counts), gsnap(A4_CENTER.second - cy, counts));
}

bool is_congestion(const std::string& message) {
    if (message.find("placement infeasible after") == std::string::npos) return false;
    for (const std::string marker : {"no engine pattern applies", "no power symbol mapped",
            "regulator stage without", "multi-element divider", "neither a multi-pin part nor",
            "unsupported extra leg", "single-ended chain tops out", "bottom-drop attachments beyond"})
        if (message.find(marker) != std::string::npos) return false;
    return true;
}

std::vector<std::set<std::string>> signal_blobs(const CircuitSheetIr& c, SymbolLibrary& lib) {
    std::map<std::string, std::string> parents;
    for (const auto& p : c.parts) parents.emplace(p.ref, p.ref);
    auto find = [&](std::string x) {
        while (parents.at(x) != x) { parents.at(x) = parents.at(parents.at(x)); x = parents.at(x); }
        return x;
    };
    const auto join = [&](const std::vector<std::string>& refs) {
        std::optional<std::string> first;
        for (const auto& ref : refs) if (parents.count(ref)) {
            if (!first) { first = ref; continue; }
            const auto a = find(*first), b = find(ref);
            if (a != b) parents.at(std::max(a, b)) = std::min(a, b);
        }
    };
    for (const auto& n : c.nets) if (n.net_class == "signal") {
        std::vector<std::string> refs;
        for (const auto& p : n.pins) refs.push_back(p.ref);
        join(refs);
    }
    const auto links = path_links(c);
    join({links.begin(), links.end()});
    OrderedMap<std::set<std::string>> groups;
    std::map<std::string, std::string> group_of;
    std::set<std::string> multi;
    for (const auto& p : c.parts) {
        const auto root = find(p.ref);
        groups[root].insert(p.ref); group_of.emplace(p.ref, root);
        const auto& sym = lib.get(p.lib_id);
        if (sym.unit_count() > 1 || unit_pin_numbers(sym, p.unit).size() > 2) multi.insert(p.ref);
    }
    std::map<std::string, std::set<std::string>> rail_groups;
    for (const auto& n : c.nets) if (rail(n)) {
        std::set<std::string> roots;
        for (const auto& p : n.pins) if (multi.count(p.ref)) roots.insert(group_of.at(p.ref));
        if (!roots.empty()) rail_groups.emplace(n.name, std::move(roots));
    }
    Refs roots;
    for (const auto& entry : groups) roots.push_back(entry.first);
    const auto holding = [&](const std::string& ref) {
        return std::find_if(groups.begin(), groups.end(), [&](const auto& entry) { return entry.second.count(ref) != 0; });
    };
    for (const auto& root : roots) {
        if (!groups.contains(root) || groups.at(root).size() != 1) continue;
        const auto ref = *groups.at(root).begin();
        if (multi.count(ref)) continue;
        const auto served = std::find_if(c.layout.serves.begin(), c.layout.serves.end(), [&](const auto& s) {
            return s.part == ref && s.owner.ref != ref && parents.count(s.owner.ref);
        });
        if (served != c.layout.serves.end()) {
            const auto anchor = holding(served->owner.ref);
            if (anchor != groups.end() && anchor->first != root) {
                anchor->second.insert(ref);
                groups.erase(root);
                continue;
            }
        }
        std::vector<const CircuitNetIr*> rails;
        for (const auto& n : c.nets) if (rail(n) && std::any_of(n.pins.begin(), n.pins.end(),
                [&](const auto& p) { return p.ref == ref; })) rails.push_back(&n);
        std::stable_sort(rails.begin(), rails.end(), [](const auto* a, const auto* b) {
            return std::make_pair(a->net_class == "ground", a->name) < std::make_pair(b->net_class == "ground", b->name);
        });
        for (const auto* r : rails) {
            const auto found = rail_groups.find(r->name);
            if (found == rail_groups.end()) continue;
            const auto candidate = std::find_if(found->second.begin(), found->second.end(),
                [&](const auto& g) { return g != root; });
            if (candidate == found->second.end()) continue;
            const auto refs = groups.at(root);  // Do not retain vector-map refs across erase.
            groups.at(*candidate).insert(refs.begin(), refs.end());
            groups.erase(root); break;
        }
    }
    std::vector<std::set<std::string>> out;
    for (const auto& entry : groups) out.push_back(entry.second);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        return a.size() == b.size() ? *a.begin() < *b.begin() : a.size() > b.size();
    });
    return out;
}

CircuitSheetIr subset_page(const CircuitSheetIr& c, const std::set<std::string>& refs, int page) {
    CircuitSheetIr out;
    out.schema = c.schema; out.name = schematic_page_name(c.name, page); out.title = c.title;
    for (const auto& ref : refs) {
        const auto p = std::find_if(c.parts.begin(), c.parts.end(), [&](const auto& p) { return p.ref == ref; });
        if (p == c.parts.end()) throw std::invalid_argument("unknown page part " + repr(ref));
        out.parts.push_back(*p);
    }
    for (const auto& p : c.nc) if (refs.count(p.ref)) out.nc.push_back(p);
    const auto links = path_links(c);
    const bool whole_path = std::all_of(links.begin(), links.end(), [&](const auto& ref) { return refs.count(ref) != 0; });
    std::set<std::string> nets;
    for (const auto& n : c.nets) {
        CircuitNetIr kept{n.name, n.net_class, {}};
        for (const auto& p : n.pins) if (refs.count(p.ref)) kept.pins.push_back(p);
        if (kept.pins.empty()) continue;
        if (kept.pins.size() != n.pins.size() && n.net_class == "signal") {
            Refs pins;
            for (const auto& p : n.pins) pins.push_back(p.ref + "." + p.pin);
            std::sort(pins.begin(), pins.end());
            // Partitioning is structural, not a retryable placement failure.
            throw std::invalid_argument("SIGNAL net " + repr(n.name) + " would be CUT across pages — OPEN. pins "
                + repr_list(pins) + " split by page refs " + repr_list(refs)
                + "; pagination must keep SIGNAL-connected parts on one page.");
        }
        nets.insert(n.name); out.nets.push_back(std::move(kept));
        if (n.net_class == "port") for (const auto& p : c.port_types) if (p.net == n.name) out.port_types.push_back(p);
        for (const auto& h : c.hints) if (h.net == n.name && (h.style != "path" || whole_path)) out.hints.push_back(h);
    }
    for (const auto& l : c.loads) if (nets.count(l.rail) && (!l.at || refs.count(*l.at))) out.loads.push_back(l);
    for (const auto& s : c.layout.serves) if (refs.count(s.part)) out.layout.serves.push_back(s);
    for (const auto& f : c.layout.free) if (refs.count(f.part)) out.layout.free.push_back(f);
    for (const auto& w : c.waivers)
        if (refs.count(w.key.substr(0, w.key.find('.'))) || nets.count(w.key)) out.waivers.push_back(w);
    return out;
}

PagePlan plan_pages_with_fit(const CircuitSheetIr& c, SymbolLibrary& lib,
        const std::function<bool(const CircuitSheetIr&)>& fits) {
    PagePlan plan;
    plan.blobs = signal_blobs(c, lib);
    if (plan.blobs.size() < 2) return plan;
    for (std::size_t blob = 0; blob < plan.blobs.size(); ++blob) {
        const auto& refs = plan.blobs[blob];
        bool placed = false;
        for (std::size_t bin = 0; bin < plan.bins.size(); ++bin) {
            auto combined = plan.bins[bin]; combined.insert(refs.begin(), refs.end());
            if (fits(subset_page(c, combined, 0))) {
                plan.bins[bin] = std::move(combined); plan.members[bin].push_back(blob); placed = true; break;
            }
        }
        if (!placed) { plan.bins.push_back(refs); plan.members.push_back({blob}); }
    }
    return plan;
}


SchematicPlacedPage place_and_route_with(const CircuitSheetIr& c, SymbolLibrary& lib,
        const SchematicSpacing& initial, int max_attempts, const PageOperations& ops, QuantizationCounts* counts) {
    QuantizationCounts owned_counts;
    if (!counts) counts = &owned_counts;
    auto spacing = initial;
    std::string last = "?";
    for (int attempt = 0; attempt < max_attempts; ++attempt) {
        SchematicPlacement pl;
        SchematicRoutedSheet routed;
        try { pl = ops.build(c, lib, spacing); routed = ops.route(c, pl, lib); }
        catch (const SchematicRouteError& e) { last = "route: " + std::string(e.what()); spacing = spacing.expanded(counts); continue; }
        catch (const SchematicPlaceError& e) { last = "route: " + std::string(e.what()); spacing = spacing.expanded(counts); continue; }
        auto geometry = schematic_route_geometry(pl, routed);
        const auto result = ops.check_visual(geometry);
        Bounds b; b.boxes(pl.boxes);
        for (const auto& s : routed.segs) { b.add(s.x0, s.y0); b.add(s.x1, s.y1); }
        if (!b.present) throw SchematicPlaceError("cannot size placement without boxes or routed segments");
        const double w = b.x1 - b.x0, h = b.y1 - b.y0;
        if (!spacing.compact && (w > A3_FIT_W || h > A3_FIT_H)) {
            last = result.ok ? oversized(w, h) : result.summary(); spacing.compact = true; continue;
        }
        if (result.ok) {
            if (w <= 272.0 && h <= 180.0) return {c, std::move(pl), std::move(routed), std::move(geometry), {}};
            if (w <= A3_FIT_W && h <= A3_FIT_H) {
                const double dx = gsnap(A3_CENTER.first - A4_CENTER.first, counts), dy = gsnap(A3_CENTER.second - A4_CENTER.second, counts);
                translate(pl, dx, dy); translate_route(routed, dx, dy);
                geometry = schematic_route_geometry(pl, routed); pl.paper = "A3";
                return {c, std::move(pl), std::move(routed), std::move(geometry), {}};
            }
            last = oversized(w, h);
        } else last = result.summary();
        spacing = spacing.expanded(counts);
    }
    throw SchematicPlaceError("placement infeasible after " + std::to_string(max_attempts) + " expansions; last failure:\n" + last);
}

std::vector<std::string> named_signal_nets(const CircuitSheetIr& c, const std::string& failure) {
    struct Hit { std::size_t at, end; const CircuitNetIr* net; };
    const auto name_char = [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_'; };
    std::vector<Hit> hits;
    for (const auto& n : c.nets) {
        if (n.name.empty()) continue;
        for (auto at = failure.find(n.name); at != std::string::npos; at = failure.find(n.name, at + 1)) {
            const auto end = at + n.name.size();
            if ((at == 0 || !name_char(failure[at - 1])) && (end == failure.size() || !name_char(failure[end])))
                hits.push_back({at, end, &n});
        }
    }
    const auto drawn = label_drawn_nets(c);
    std::vector<Hit> kept;
    for (const auto& hit : hits) {
        const bool inside = std::any_of(hits.begin(), hits.end(), [&](const Hit& other) {
            return other.at <= hit.at && hit.end <= other.end && other.end - other.at > hit.end - hit.at;
        });
        if (!inside && hit.net->net_class == "signal" && hit.net->pins.size() > 1 && !drawn.count(hit.net->name)) kept.push_back(hit);
    }
    std::stable_sort(kept.begin(), kept.end(), [](const Hit& a, const Hit& b) { return a.at < b.at; });
    std::vector<std::string> out;
    for (const auto& hit : kept)
        if (std::find(out.begin(), out.end(), hit.net->name) == out.end()) out.push_back(hit.net->name);
    return out;
}

SchematicPlacedPage rescue_with_labels(const CircuitSheetIr& c, const std::string& failure,
        const std::function<SchematicPlacedPage(const CircuitSheetIr&)>& place) {
    std::vector<std::string> tried;
    std::string last = failure;
    CircuitSheetIr candidate = c;
    for (int round = 0; round < static_cast<int>(LABEL_ROUNDS.value); ++round) {
        const auto named = named_signal_nets(candidate, last);
        if (named.empty()) break;
        tried.push_back(named.front());
        candidate.hints.erase(std::remove_if(candidate.hints.begin(), candidate.hints.end(),
            [&](const auto& hint) { return hint.net == named.front(); }), candidate.hints.end());
        candidate.hints.push_back({named.front(), std::string(LABEL_STYLE)});
        try {
            auto page = place(candidate);
            page.circuit = c;
            page.rescue = {tried, failure};
            return page;
        } catch (const SchematicPlaceError& e) { last = e.what(); }
    }
    if (tried.empty()) throw SchematicPlaceError(failure);
    throw SchematicPlaceError("sheet " + repr(c.name) + " cannot be placed even with signal nets drawn by labels: the label fallback drew "
        + repr_list(tried) + " by labels in turn (at most " + std::to_string(static_cast<int>(LABEL_ROUNDS.value))
        + " per page) and the last attempt failed:\n" + last + "\nfirst failure, before any net was drawn by labels:\n" + failure);
}

SchematicPages paginate_with(const CircuitSheetIr& c, SymbolLibrary& lib, int attempts, const PagePlacer& place,
        const PageRescue& rescue) {
    try { SchematicPages single; single.pages.push_back(place(c, attempts)); return single; }
    catch (const SchematicPlaceError& e) {
        if (!is_congestion(e.what())) {
            if (!rescue) throw;
            SchematicPages single; single.pages.push_back(rescue(c, e.what())); return single;
        }
        const auto plan = plan_pages_with_fit(c, lib, [&](const CircuitSheetIr& candidate) {
            try { place(candidate, FIT_ATTEMPTS); return true; }
            catch (const SchematicPlaceError&) { return false; }
        });
        if (plan.blobs.size() < 2) {
            if (!rescue) throw SchematicPlaceError(unsplittable(c, plan.blobs, e.what()));
            try { SchematicPages single; single.pages.push_back(rescue(c, e.what())); return single; }
            catch (const SchematicPlaceError& f) { throw SchematicPlaceError(unsplittable(c, plan.blobs, f.what())); }
        }
        SchematicPages out;
        out.blobs = plan.blobs; out.page_blobs = plan.members;
        const bool whole = plan.bins.size() == 1;
        for (std::size_t i = 0; i < plan.bins.size(); ++i) {
            auto page = subset_page(c, plan.bins[i], whole ? 0 : static_cast<int>(i + 1));
            if (whole) page.name = c.name;
            try { out.pages.push_back(place(page, attempts)); }
            catch (const SchematicPlaceError& f) {
                if (!rescue) throw SchematicPlaceError(unplaceable(c, plan, i, f.what()));
                try { out.pages.push_back(rescue(page, f.what())); }
                catch (const SchematicPlaceError& g) { throw SchematicPlaceError(unplaceable(c, plan, i, g.what())); }
            }
        }
        require_page_cover(c, out.pages);
        return out;
    }
}
}  // namespace schgen::schematic_place

namespace schgen {
namespace {
schematic_place::PageOperations native_page_operations(QuantizationCounts* counts) {
    return {[counts](const auto& c, auto& lib, const auto& spacing) {
            return build_schematic_placement(c, lib, spacing, counts);
        },
        [](const auto& c, const auto& pl, auto& lib) { return route_schematic(c, pl, lib, SchematicRouteOptions::clean()); },
        [](const auto& geometry) { return check_visual_geometry(geometry); }};
}
SchematicPlacedPage place_page(const CircuitSheetIr& c, SymbolLibrary& lib,
        const SchematicSpacing& spacing, int attempts, QuantizationCounts* counts) {
    try { return schematic_place::place_and_route_with(c, lib, spacing, attempts, native_page_operations(counts), counts); }
    catch (const SchematicPlaceError&) {
        if (spacing.refine) throw;
        auto refined = spacing; refined.refine = true;
        return schematic_place::place_and_route_with(c, lib, refined, attempts, native_page_operations(counts), counts);
    }
}
}  // namespace
SchematicPlacement build_schematic_placement(const CircuitSheetIr& c, SymbolLibrary& lib, const SchematicSpacing& spacing, QuantizationCounts* counts) {
    auto split = schematic_place::split_auxiliary(c);
    schematic_place::Engine engine(split.first, lib, spacing, counts);
    engine.pl = engine.run();
    schematic_place::add_probe_row(engine, c, split.second);
    schematic_place::center_on_sheet(engine.pl, engine.counts);
    return std::move(engine.pl);
}
SchematicPlacedPage place_and_route_schematic(const CircuitSheetIr& c, SymbolLibrary& lib,
        const SchematicSpacing& spacing, int attempts, QuantizationCounts* counts) {
    QuantizationCounts owned_counts;
    if (!counts) counts = &owned_counts;
    const auto plain = [&](const CircuitSheetIr& sheet) { return place_page(sheet, lib, spacing, attempts, counts); };
    try { return plain(c); }
    catch (const SchematicPlaceError& e) { return schematic_place::rescue_with_labels(c, e.what(), plain); }
}
SchematicPages place_schematic_pages(const CircuitSheetIr& c, SymbolLibrary& lib,
        const SchematicSpacing& spacing, int attempts, QuantizationCounts* counts) {
    QuantizationCounts owned_counts;
    if (!counts) counts = &owned_counts;
    const auto plain = [&](const CircuitSheetIr& sheet) { return place_page(sheet, lib, spacing, attempts, counts); };
    return schematic_place::paginate_with(c, lib, attempts,
        [&](const CircuitSheetIr& sheet, int budget) { return place_page(sheet, lib, spacing, budget, counts); },
        [&](const CircuitSheetIr& sheet, const std::string& failure) { return schematic_place::rescue_with_labels(sheet, failure, plain); });
}
std::string SchematicLabelRescue::summary(const std::string& page) const {
    if (nets.empty()) return page + ": no net drawn by labels in place of wires";
    std::string names;
    for (const auto& name : nets) names += (names.empty() ? "" : ", ") + name;
    const auto trimmed = failure.substr(0, failure.find_last_not_of('\n') + 1);
    const auto reason = trimmed.substr(trimmed.rfind('\n') == std::string::npos ? 0 : trimmed.rfind('\n') + 1);
    return page + ": drawn with " + names + " joined by local labels instead of wires, because placing it with wires failed: " + reason;
}
std::string schematic_page_name(const std::string& sheet, int page) {
    return sheet + "." + std::to_string(page);
}
std::optional<std::string> schematic_page_owner(const std::string& page) {
    const auto dot = page.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 == page.size() || page[dot + 1] == '0') return std::nullopt;
    if (!std::all_of(page.begin() + static_cast<std::ptrdiff_t>(dot + 1), page.end(),
            [](unsigned char ch) { return std::isdigit(ch) != 0; })) return std::nullopt;
    return page.substr(0, dot);
}
}  // namespace schgen
