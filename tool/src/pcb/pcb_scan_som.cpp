#include "pcb_scan_internal.hpp"

namespace schgen {
namespace {

using namespace pcb_scan_detail;

struct RawPad {
    std::string pin;
    double x = 0.0;
    double y = 0.0;
    double rot = 0.0;
    double w = 0.0;
    double h = 0.0;
};

struct RawFootprint {
    double x = 0.0;
    double y = 0.0;
    double rot = 0.0;
    std::vector<RawPad> pads;
};

struct SomScanState {
    const std::vector<std::string>& connectors;
    std::vector<std::pair<double, double>> edge_pts;
    std::unordered_map<std::string, RawFootprint> js_raw;
    bool in_gr = false;
    std::vector<std::pair<double, double>> gr_pts;
    bool in_fp = false;
    bool have_fp_at = false;
    RawFootprint fp;
    std::string fp_ref;
    bool pad_pending = false;
    bool have_pad_at = false;
    RawPad pad;

    bool wanted(const std::string& ref) const {
        return std::find(connectors.begin(), connectors.end(), ref)
            != connectors.end();
    }

    void commit_fp() {
        if (in_fp && wanted(fp_ref) && have_fp_at && !fp.pads.empty()) {
            if (!js_raw.emplace(fp_ref, fp).second) {
                throw std::runtime_error("extract_som_scan: module connector "
                                         + fp_ref + " appears twice");
            }
        }
        in_fp = false;
    }
};

void handle_gr_line(SomScanState& st, const std::string& s) {
    if (s.rfind("(start ", 0) == 0 || s.rfind("(mid ", 0) == 0
        || s.rfind("(end ", 0) == 0) {
        const auto vals = scan_floats(s);
        if (vals.size() >= 2) {
            st.gr_pts.emplace_back(vals[0], vals[1]);
        }
    } else if (s.rfind("(layer ", 0) == 0) {
        if (s.find("\"Edge.Cuts\"") != std::string::npos) {
            st.edge_pts.insert(st.edge_pts.end(), st.gr_pts.begin(),
                               st.gr_pts.end());
        }
        st.in_gr = false;
    }
}

void parse_fp_reference(SomScanState& st, const std::string& s) {
    std::vector<std::string> quotes;
    std::size_t q = 0;
    while (true) {
        const auto a = s.find('"', q);
        if (a == std::string::npos) {
            break;
        }
        const auto b = s.find('"', a + 1);
        if (b == std::string::npos) {
            break;
        }
        quotes.push_back(s.substr(a + 1, b - a - 1));
        q = b + 1;
    }
    if (quotes.size() >= 2) {
        st.fp_ref = quotes[1];
    }
}

void handle_fp_line(SomScanState& st, const std::string& s) {
    if (!st.have_fp_at && s.rfind("(at ", 0) == 0) {
        const auto vals = scan_floats(s);
        if (vals.size() < 2) {
            throw std::runtime_error("extract_som_scan: footprint at");
        }
        st.fp.x = vals[0];
        st.fp.y = vals[1];
        st.fp.rot = vals.size() > 2 ? vals[2] : 0.0;
        st.have_fp_at = true;
    } else if (s.rfind("(property \"Reference\"", 0) == 0) {
        parse_fp_reference(st, s);
    } else if (s.rfind("(pad ", 0) == 0) {
        const auto a = s.find('"');
        const auto b =
            a == std::string::npos ? std::string::npos : s.find('"', a + 1);
        if (b == std::string::npos) {
            throw std::runtime_error("extract_som_scan: pad without a number");
        }
        st.pad = RawPad{};
        st.pad.pin = s.substr(a + 1, b - a - 1);
        st.pad_pending = true;
        st.have_pad_at = false;
    } else if (st.pad_pending && s.rfind("(at ", 0) == 0) {
        const auto vals = scan_floats(s);
        if (vals.size() < 2) {
            throw std::runtime_error("extract_som_scan: pad at");
        }
        st.pad.x = vals[0];
        st.pad.y = vals[1];
        st.pad.rot = vals.size() > 2 ? vals[2] : 0.0;
        st.have_pad_at = true;
    } else if (st.pad_pending && st.have_pad_at && s.rfind("(size ", 0) == 0) {
        const auto vals = scan_floats(s);
        if (vals.size() < 2) {
            throw std::runtime_error("extract_som_scan: pad size");
        }
        st.pad.w = vals[0];
        st.pad.h = vals[1];
        st.fp.pads.push_back(st.pad);
        st.pad_pending = false;
    }
}

void process_som_line(SomScanState& st, const std::string& s) {
    if (s.rfind("(gr_line", 0) == 0 || s.rfind("(gr_arc", 0) == 0) {
        st.commit_fp();
        st.in_gr = true;
        st.gr_pts.clear();
        return;
    }
    if (st.in_gr) {
        handle_gr_line(st, s);
        return;
    }
    if (s.rfind("(footprint ", 0) == 0) {
        st.commit_fp();
        st.in_fp = true;
        st.have_fp_at = false;
        st.fp_ref.clear();
        st.fp = RawFootprint{};
        st.pad_pending = false;
        st.have_pad_at = false;
        return;
    }
    if (st.in_fp) {
        handle_fp_line(st, s);
    }
}

Box4 compute_edge_bounds(const std::vector<std::pair<double, double>>& edge_pts) {
    double x0 = edge_pts[0].first;
    double y0 = edge_pts[0].second;
    double x1 = x0;
    double y1 = y0;
    for (const auto& p : edge_pts) {
        x0 = std::min(x0, p.first);
        y0 = std::min(y0, p.second);
        x1 = std::max(x1, p.first);
        y1 = std::max(y1, p.second);
    }
    return Box4{x0, y0, x1, y1};
}

ModuleConnectorGeom build_connector_geom(const std::string& ref,
                                         const RawFootprint& raw,
                                         double x0, double y0) {
    ModuleConnectorGeom j;
    j.ref = ref;
    j.pcb_x = raw.x;
    j.pcb_y = raw.y;
    j.rot = raw.rot;
    j.x = raw.x - x0;
    j.y = raw.y - y0;
    double lx = 0.0, ly = 0.0, hx = 0.0, hy = 0.0;
    bool first = true;
    for (const auto& row : raw.pads) {
        const auto [dx, dy] = turn_point(row.x, row.y, -raw.rot);
        const auto [ex, ey] = pad_half_extent(row.w, row.h, row.rot);
        SomPad placed;
        placed.pin = row.pin;
        placed.x = raw.x + dx - x0;
        placed.y = raw.y + dy - y0;
        placed.w = ex + ex;
        placed.h = ey + ey;
        lx = first ? placed.x - ex : std::min(lx, placed.x - ex);
        hx = first ? placed.x + ex : std::max(hx, placed.x + ex);
        ly = first ? placed.y - ey : std::min(ly, placed.y - ey);
        hy = first ? placed.y + ey : std::max(hy, placed.y + ey);
        first = false;
        j.pads.push_back(std::move(placed));
    }
    j.w = py_round(hx - lx, 3);
    j.h = py_round(hy - ly, 3);
    return j;
}

bool match_fp_gfx(const std::string& text, std::size_t i, std::size_t* after) {
    static const char* tags[] = {"(fp_line", "(fp_rect", "(fp_poly",
                                 "(fp_circle", "(fp_arc"};
    for (const char* tag : tags) {
        const std::size_t len = std::char_traits<char>::length(tag);
        if (i + len <= text.size() && text.compare(i, len, tag) == 0) {
            if (i + len == text.size()
                || !word_char(static_cast<unsigned char>(text[i + len]))) {
                *after = i + len;
                return true;
            }
        }
    }
    return false;
}

void collect_coord_pair(const std::string& text, std::size_t begin,
                        std::size_t end, std::vector<double>* xs,
                        std::vector<double>* ys) {
    static const char* tags[] = {"start", "end", "mid", "xy", "center"};
    std::size_t i = begin;
    while (i < end) {
        if (text[i] != '(') {
            ++i;
            continue;
        }
        bool hit = false;
        std::size_t after_tag = 0;
        for (const char* tag : tags) {
            const std::size_t len = std::char_traits<char>::length(tag);
            if (i + 1 + len < end && text.compare(i + 1, len, tag) == 0
                && text[i + 1 + len] == ' ') {
                after_tag = i + 1 + len + 1;
                hit = true;
                break;
            }
        }
        if (!hit) {
            ++i;
            continue;
        }
        double x = 0.0;
        double y = 0.0;
        std::size_t after_x = 0;
        std::size_t after_y = 0;
        if (!parse_py_plain(text, after_tag, &x, &after_x)
            || after_x >= end || text[after_x] != ' '
            || !parse_py_plain(text, after_x + 1, &y, &after_y)
            || after_y >= end || text[after_y] != ')') {
            ++i;
            continue;
        }
        xs->push_back(x);
        ys->push_back(y);
        i = after_y + 1;
    }
}

void courtyard_from_pads_fallback(const std::string& text,
                                  std::vector<double>& xs,
                                  std::vector<double>& ys) {
    std::size_t i = 0;
    while (i < text.size()) {
        if (i + 5 > text.size() || text.compare(i, 5, "(pad ") != 0) {
            ++i;
            continue;
        }
        const auto nl = text.find('\n', i + 5);
        if (nl == std::string::npos) {
            break;
        }
        std::size_t j = nl + 1;
        while (j < text.size()
               && std::isspace(static_cast<unsigned char>(text[j]))) {
            ++j;
        }
        if (j + 4 > text.size() || text.compare(j, 4, "(at ") != 0) {
            i = nl + 1;
            continue;
        }
        double x = 0.0;
        double y = 0.0;
        std::size_t after_x = 0;
        std::size_t after_y = 0;
        if (parse_py_plain(text, j + 4, &x, &after_x)
            && after_x < text.size() && text[after_x] == ' '
            && parse_py_plain(text, after_x + 1, &y, &after_y)) {
            xs.push_back(x);
            ys.push_back(y);
        }
        i = nl + 1;
    }
}

}

SomOutline extract_som_scan(const std::string& text,
                            const std::vector<std::string>& connectors) {
    if (connectors.empty()) {
        throw std::runtime_error(
            "extract_som_scan: the module interface names no connector");
    }
    SomScanState st{connectors, {}, {}, false, {}, false, false, {}, {}, false, false, {}};
    std::size_t line_start = 0;
    while (line_start <= text.size()) {
        std::size_t line_end = text.find('\n', line_start);
        if (line_end == std::string::npos) {
            line_end = text.size();
        }
        const std::string raw = text.substr(line_start, line_end - line_start);
        line_start = (line_end == text.size()) ? (text.size() + 1) : (line_end + 1);
        process_som_line(st, trim_copy(raw));
    }
    st.commit_fp();
    if (st.edge_pts.empty()) {
        throw std::runtime_error("extract_som_scan: Edge.Cuts required");
    }
    const Box4 bounds = compute_edge_bounds(st.edge_pts);
    SomOutline out;
    out.w = py_round(bounds.x1 - bounds.x0, 3);
    out.h = py_round(bounds.y1 - bounds.y0, 3);
    for (const auto& ref : connectors) {
        const auto found = st.js_raw.find(ref);
        if (found == st.js_raw.end()) {
            throw std::runtime_error(
                "extract_som_scan: module connector " + ref
                + " has no footprint with pads on the module board");
        }
        out.js.push_back(
            build_connector_geom(ref, found->second, bounds.x0, bounds.y0));
    }
    return out;
}

std::optional<std::pair<double, double>> courtyard_dims_from_text(
    const std::string& text) {
    std::vector<double> xs;
    std::vector<double> ys;
    const std::string layer = "(layer \"F.CrtYd\")";
    std::size_t i = 0;
    while (i < text.size()) {
        std::size_t after = 0;
        if (!match_fp_gfx(text, i, &after)) {
            ++i;
            continue;
        }
        const auto layer_at = text.find(layer, after);
        if (layer_at == std::string::npos) {
            break;
        }
        collect_coord_pair(text, after, layer_at, &xs, &ys);
        i = layer_at + layer.size();
    }
    if (xs.empty()) {
        courtyard_from_pads_fallback(text, xs, ys);
    }
    if (xs.empty()) {
        return std::nullopt;
    }
    const auto [xmin, xmax] = std::minmax_element(xs.begin(), xs.end());
    const auto [ymin, ymax] = std::minmax_element(ys.begin(), ys.end());
    return std::make_pair(py_round(*xmax - *xmin, 2),
                          py_round(*ymax - *ymin, 2));
}

}
