#include "pack_split_internal.hpp"

namespace schgen {
namespace {

using SeatMember = std::tuple<std::string, double, double>;

std::pair<double, double> dominant_pad_dims(
    const std::vector<std::tuple<double, double, double, double>>& pads,
    double* span_u_out) {
    std::map<std::pair<double, double>, int> tally;
    double span_u = 0.0;
    for (const auto& pad : pads) {
        const double uu = std::get<0>(pad);
        const double ww = std::get<2>(pad);
        const double hh = std::get<3>(pad);
        tally[{ww, hh}] += 1;
        span_u = std::max(span_u, std::fabs(uu));
    }
    std::pair<double, double> best = tally.begin()->first;
    int best_n = -1;
    for (const auto& kv : tally) {
        if (kv.second > best_n
            || (kv.second == best_n && kv.first < best)) {
            best_n = kv.second;
            best = kv.first;
        }
    }
    *span_u_out = span_u;
    return best;
}

std::vector<double> build_seat_axis_candidates(long idx_lo, long idx_hi,
                                               double lattice, double ref_coord,
                                               QuantizationCounts* counts) {
    std::vector<double> cands;
    const auto count = pack_search_detail::inclusive_count(idx_lo, idx_hi, cands.max_size());
    cands.reserve(count);
    pack_search_detail::for_each_index(idx_lo, count, [&](long idx) {
        cands.push_back(
            seat_coordinate_precision6dp(static_cast<double>(idx) * lattice, counts));
    });
    std::sort(cands.begin(), cands.end(),
              [ref_coord](double a, double b) {
                  const double da = std::fabs(a - ref_coord);
                  const double db = std::fabs(b - ref_coord);
                  if (da != db) {
                      return da < db;
                  }
                  return -a < -b;
              });
    return cands;
}

void append_seat_ledger_audit(SeatBandResult& dst, const SeatBandResult& src) {
    dst.ledger.insert(dst.ledger.end(), src.ledger.begin(), src.ledger.end());
    dst.audit.insert(dst.audit.end(), src.audit.begin(), src.audit.end());
}

void record_seat_hit(SeatBandResult& out, double uu, double vv, double dia,
                     double drill, double worst, const std::string& conn,
                     int depth, const std::vector<std::string>& names,
                     QuantizationCounts* counts) {
    SeatLedger led;
    led.kind = "seat";
    led.conn = conn;
    led.u = uu;
    led.v = vv;
    led.dia = dia;
    led.drill = drill;
    led.worst = seat_coverage_precision4dp(worst, counts);
    led.depth = depth;
    led.members = names;
    out.ledger.push_back(std::move(led));
    SeatVia via;
    via.u = uu;
    via.v = vv;
    via.dia = dia;
    via.drill = drill;
    via.worst = worst;
    via.members = names;
    out.vias.push_back(std::move(via));
}

struct SeatSearchCtx {
    const std::vector<pack_split_detail::CuBox>& front_cu;
    const std::vector<pack_split_detail::CuBox>& back_cu;
    const std::vector<pack_split_detail::CuBox>& samenet;
    const std::vector<pack_split_detail::Hole>& holes;
    double row_v;
    double half_h;
    const std::vector<std::pair<double, double>>& ladder;
    const ViaClear& clear;
    double via_row;
    double r_construct;
    double lattice;
    const std::string& conn;
    QuantizationCounts* counts;
};

bool try_seat_rung(const std::pair<double, double>& rung,
                   const std::vector<std::pair<double, double>>& pts,
                   const std::vector<std::string>& names,
                   double u_first, double u_last, double center,
                   int depth, const SeatSearchCtx& ctx, SeatBandResult& out) {
    const double dia = rung.first;
    const double drill = rung.second;
    const double rv = dia / 2.0;
    const double v_max = ctx.row_v - ctx.half_h - rv - ctx.via_row;
    const double reach = std::sqrt(
        std::max(ctx.r_construct * ctx.r_construct - ctx.row_v * ctx.row_v, 0.0));
    const double lo = u_last - reach;
    const double hi = u_first + reach;
    const long i0 = seat_lower_index(lo / ctx.lattice - 1e-9, ctx.counts);
    const long i1 = seat_upper_index(hi / ctx.lattice + 1e-9, ctx.counts);
    const auto u_cands = build_seat_axis_candidates(i0, i1, ctx.lattice, center, ctx.counts);
    const int vmax_n = seat_vertical_extent(v_max / ctx.lattice, ctx.counts);
    const auto v_cands = build_seat_axis_candidates(
        -vmax_n, vmax_n, ctx.lattice, 0.0, ctx.counts);
    for (double vv : v_cands) {
        for (double uu : u_cands) {
            const auto cov = coverage_ok(uu, vv, pts, ctx.r_construct);
            if (!cov.first) {
                continue;
            }
            const auto hit = via_feasible(uu, vv, dia, drill, ctx.front_cu,
                                          ctx.back_cu, ctx.samenet, ctx.holes,
                                          ctx.clear, true);
            if (!hit.first) {
                if (!hit.second.empty()) {
                    out.audit.push_back(hit.second);
                }
                continue;
            }
            record_seat_hit(out, uu, vv, dia, drill, cov.second, ctx.conn,
                            depth, names, ctx.counts);
            return true;
        }
    }
    return false;
}

SeatBandResult split_seat_by_u(const std::vector<SeatMember>& members,
                               const std::vector<double>& us,
                               const std::vector<std::string>& names,
                               double center, int depth,
                               const SeatSearchCtx& ctx, SeatBandResult out) {
    std::vector<std::pair<double, std::size_t>> gaps;
    for (std::size_t i = 0; i + 1 < us.size(); ++i) {
        gaps.emplace_back(us[i + 1] - us[i], i);
    }
    std::sort(gaps.begin(), gaps.end(),
              [center, &us](const auto& a, const auto& b) {
                  if (a.first != b.first) {
                      return a.first > b.first;
                  }
                  return std::fabs(us[a.second] - center)
                      < std::fabs(us[b.second] - center);
              });
    const double cut = (us[gaps[0].second] + us[gaps[0].second + 1]) / 2.0;
    SeatLedger led;
    led.kind = "split_u";
    led.conn = ctx.conn;
    led.at = seat_split_precision4dp(cut, ctx.counts);
    led.depth = depth;
    led.members = names;
    out.ledger.push_back(std::move(led));
    std::vector<SeatMember> left;
    std::vector<SeatMember> right;
    for (const auto& m : members) {
        if (std::get<1>(m) < cut) {
            left.push_back(m);
        } else if (std::get<1>(m) > cut) {
            right.push_back(m);
        }
    }
    const int child_depth = pack_search_detail::next_depth(depth);
    auto lhit = seat_band(left, ctx.front_cu, ctx.back_cu, ctx.samenet, ctx.holes,
                          ctx.row_v, ctx.half_h, ctx.ladder, ctx.clear, ctx.via_row,
                          ctx.r_construct, ctx.lattice, ctx.conn, child_depth, ctx.counts);
    append_seat_ledger_audit(out, lhit);
    if (lhit.vias.empty()) {
        return out;
    }
    auto rhit = seat_band(right, ctx.front_cu, ctx.back_cu, ctx.samenet, ctx.holes,
                          ctx.row_v, ctx.half_h, ctx.ladder, ctx.clear, ctx.via_row,
                          ctx.r_construct, ctx.lattice, ctx.conn, child_depth, ctx.counts);
    append_seat_ledger_audit(out, rhit);
    if (rhit.vias.empty()) {
        return out;
    }
    out.vias.insert(out.vias.end(), lhit.vias.begin(), lhit.vias.end());
    out.vias.insert(out.vias.end(), rhit.vias.begin(), rhit.vias.end());
    return out;
}

SeatBandResult split_seat_by_row(const std::vector<SeatMember>& members,
                                 const std::vector<double>& rows,
                                 const std::vector<std::string>& names,
                                 int depth, const SeatSearchCtx& ctx,
                                 SeatBandResult out) {
    SeatLedger led;
    led.kind = "split_row";
    led.conn = ctx.conn;
    led.depth = depth;
    led.members = names;
    out.ledger.push_back(std::move(led));
    const int child_depth = pack_search_detail::next_depth(depth);
    for (double rv : rows) {
        std::vector<SeatMember> sub;
        for (const auto& m : members) {
            if (std::get<2>(m) == rv) {
                sub.push_back(m);
            }
        }
        auto hit = seat_band(sub, ctx.front_cu, ctx.back_cu, ctx.samenet, ctx.holes,
                             ctx.row_v, ctx.half_h, ctx.ladder, ctx.clear, ctx.via_row,
                             ctx.r_construct, ctx.lattice, ctx.conn, child_depth, ctx.counts);
        append_seat_ledger_audit(out, hit);
        if (hit.vias.empty()) {
            out.vias.clear();
            return out;
        }
        out.vias.insert(out.vias.end(), hit.vias.begin(), hit.vias.end());
    }
    return out;
}

}

ContactGeom contact_geometry(
    const std::vector<std::tuple<double, double, double, double>>& pads,
    QuantizationCounts* counts) {
    if (pads.empty()) {
        throw std::runtime_error("no pads — contact geometry underivable");
    }
    double span_u = 0.0;
    const auto best = dominant_pad_dims(pads, &span_u);
    std::set<double> col_set;
    double row_v = 0.0;
    for (const auto& pad : pads) {
        if (std::get<2>(pad) == best.first && std::get<3>(pad) == best.second) {
            col_set.insert(pack_contact_column_precision4dp(std::get<0>(pad), counts));
            row_v = std::max(row_v, std::fabs(std::get<1>(pad)));
        }
    }
    std::vector<double> cols(col_set.begin(), col_set.end());
    if (cols.size() < 2) {
        throw std::runtime_error(std::to_string(cols.size())
                                 + " contact column(s) — pitch underivable");
    }
    std::vector<double> gaps;
    gaps.reserve(cols.size() - 1);
    for (std::size_t i = 0; i + 1 < cols.size(); ++i) {
        gaps.push_back(cols[i + 1] - cols[i]);
    }
    std::sort(gaps.begin(), gaps.end());
    ContactGeom out;
    out.row_v = row_v;
    out.half_w = best.first / 2.0;
    out.half_h = best.second / 2.0;
    out.span_u = span_u;
    out.pitch = gaps[gaps.size() / 2];
    return out;
}

SeatBandResult seat_band(
    const std::vector<SeatMember>& members,
    const std::vector<pack_split_detail::CuBox>& front_cu,
    const std::vector<pack_split_detail::CuBox>& back_cu,
    const std::vector<pack_split_detail::CuBox>& samenet,
    const std::vector<pack_split_detail::Hole>& holes,
    double row_v, double half_h,
    const std::vector<std::pair<double, double>>& ladder, const ViaClear& clear,
    double via_row, double r_construct, double lattice, const std::string& conn,
    int depth, QuantizationCounts* counts) {
    if (members.empty()) {
        throw std::runtime_error("seat_band: members required");
    }
    for (const auto& m : members) {
        if (!std::isfinite(std::get<1>(m)) || !std::isfinite(std::get<2>(m))) {
            throw std::invalid_argument("seat_band: finite member coordinates required");
        }
    }
    SeatBandResult out;
    std::vector<double> us;
    std::vector<std::string> names;
    std::vector<std::pair<double, double>> pts;
    us.reserve(members.size());
    names.reserve(members.size());
    pts.reserve(members.size());
    for (const auto& m : members) {
        us.push_back(std::get<1>(m));
        names.push_back(std::get<0>(m));
        pts.emplace_back(std::get<1>(m), std::get<2>(m));
    }
    std::sort(us.begin(), us.end());
    us.erase(std::unique(us.begin(), us.end()), us.end());
    const double u_first = us.front();
    const double u_last = us.back();
    const double center = (u_first + u_last) / 2.0;
    const SeatSearchCtx ctx{front_cu, back_cu, samenet, holes, row_v, half_h,
                            ladder, clear, via_row, r_construct, lattice,
                            conn, counts};
    for (const auto& rung : ladder) {
        if (try_seat_rung(rung, pts, names, u_first, u_last, center, depth, ctx, out)) {
            return out;
        }
    }
    if (us.size() > 1) {
        return split_seat_by_u(members, us, names, center, depth, ctx, std::move(out));
    }
    std::vector<double> rows;
    for (const auto& m : members) {
        rows.push_back(std::get<2>(m));
    }
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    if (rows.size() > 1) {
        return split_seat_by_row(members, rows, names, depth, ctx, std::move(out));
    }
    return out;
}

std::optional<double> escape_redundancy_u(
    double base_u, double base_v, double dia, double drill,
    const std::vector<pack_split_detail::CuBox>& front_cu,
    const std::vector<pack_split_detail::CuBox>& back_cu,
    const std::vector<pack_split_detail::CuBox>& samenet,
    const std::vector<pack_split_detail::Hole>& holes,
    const ViaClear& clear, double redundancy_offset, double lattice,
    int max_steps, QuantizationCounts* counts) {
    if (max_steps < 0) {
        throw std::runtime_error("escape_redundancy_u: max_steps required");
    }
    if (lattice <= 0.0) {
        throw std::runtime_error("escape_redundancy_u: lattice required");
    }
    const double offsets[2] = {redundancy_offset, -redundancy_offset};
    const int signs[2] = {1, -1};
    for (double offset : offsets) {
        for (int step = 0; step < max_steps; ++step) {
            for (int sign : signs) {
                const double candidate = pack_redundancy_candidate_precision6dp(
                    base_u + offset
                        + static_cast<double>(sign * step) * lattice, counts);
                if (via_feasible(candidate, base_v, dia, drill, front_cu,
                                 back_cu, samenet, holes, clear, false)
                        .first) {
                    return candidate;
                }
            }
        }
    }
    return std::nullopt;
}

std::pair<bool, double> coverage_ok(
    double u, double v, const std::vector<std::pair<double, double>>& members,
    double bound) {
    double worst = 0.0;
    for (const auto& m : members) {
        const double d = std::hypot(u - m.first, v - m.second);
        worst = std::max(worst, d);
        if (d > bound) {
            return {false, worst};
        }
    }
    return {true, worst};
}

std::vector<std::vector<std::pair<double, std::string>>> band_cover(
    const std::vector<std::pair<double, std::string>>& points, double reach,
    QuantizationCounts* counts) {
    auto pts = points;
    std::stable_sort(pts.begin(), pts.end(),
                     [counts](const std::pair<double, std::string>& a,
                              const std::pair<double, std::string>& b) {
                         const double au = pack_band_sort_precision4dp(a.first, counts);
                         const double bu = pack_band_sort_precision4dp(b.first, counts);
                         if (au != bu) {
                             return au < bu;
                         }
                         return std::stoi(a.second) < std::stoi(b.second);
                     });
    std::vector<std::vector<std::pair<double, std::string>>> bands;
    std::size_t i = 0;
    while (i < pts.size()) {
        const double u0 = pts[i].first;
        std::size_t j = i;
        while (j < pts.size() && pts[j].first <= u0 + 2.0 * reach) {
            ++j;
        }
        bands.emplace_back(pts.begin() + static_cast<std::ptrdiff_t>(i),
                           pts.begin() + static_cast<std::ptrdiff_t>(j));
        i = j;
    }
    return bands;
}

}
