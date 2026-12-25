#include "legalize_split_internal.hpp"

namespace schgen {
namespace {

std::string format_g(double value) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%g", value);
    return buf;
}

std::string format_dot(double value) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%+.2f", value);
    return buf;
}

struct EvalContext {
    const std::optional<Box4>& som_core;
    double origin_x;
    double origin_y;
    double budget;
    QuantizationCounts* counts;
    std::unordered_map<std::string, std::pair<double, double>> pose_of;
    std::unordered_map<std::string, const EvalMetric*> metric_of;
    std::unordered_map<std::string, double> guard_of;
    std::unordered_map<std::string, Box4> jack_of;

    std::optional<std::pair<double, double>> centroid_of(const std::string& name) const {
        if (name == "@som") {
            if (!som_core.has_value()) {
                return std::nullopt;
            }
            const Box4& s = *som_core;
            return std::make_pair(legalize_anchor_precision4dp((s.x0 + s.x1) / 2.0, counts),
                                  legalize_anchor_precision4dp((s.y0 + s.y1) / 2.0, counts));
        }
        if (const auto it = jack_of.find(name); it != jack_of.end()) {
            const Box4& r = it->second;
            return std::make_pair(
                legalize_anchor_precision4dp((r.x0 + r.x1) / 2.0 + origin_x, counts),
                legalize_anchor_precision4dp((r.y0 + r.y1) / 2.0 + origin_y, counts));
        }
        const auto pose_it = pose_of.find(name);
        const auto met_it = metric_of.find(name);
        if (pose_it == pose_of.end() || met_it == metric_of.end()) {
            return std::nullopt;
        }
        return predicted_centroid(pose_it->second.first, pose_it->second.second,
                                  origin_x, origin_y, met_it->second->offsets,
                                  nullptr, counts);
    }

    std::optional<Box4> bbox_of(const std::string& name) const {
        if (name == "@som") {
            return som_core;
        }
        if (const auto it = jack_of.find(name); it != jack_of.end()) {
            const Box4& r = it->second;
            return Box4{r.x0 + origin_x, r.y0 + origin_y, r.x1 + origin_x,
                        r.y1 + origin_y};
        }
        const auto pose_it = pose_of.find(name);
        const auto met_it = metric_of.find(name);
        if (pose_it == pose_of.end() || met_it == metric_of.end()) {
            return std::nullopt;
        }
        return predicted_bbox(pose_it->second.first, pose_it->second.second,
                              origin_x, origin_y, met_it->second->offsets,
                              met_it->second->pad_union, counts);
    }

    double guard_at(const std::string& name) const {
        const auto it = guard_of.find(name);
        return it == guard_of.end() ? 0.0 : it->second;
    }
};

EvalTermOut eval_flow_hop(const EvalContext& ctx, const EvalTermIn& t) {
    const auto ca = ctx.centroid_of(t.subject);
    const auto cb = ctx.centroid_of(t.target);
    if (!ca.has_value() || !cb.has_value()) {
        return EvalTermOut{std::numeric_limits<double>::infinity(),
                           legalize_bound_precision4dp(ctx.budget, ctx.counts),
                           -std::numeric_limits<double>::infinity(),
                           false, "UNRESOLVED"};
    }
    const double d = accurate_hypot2(ca->first - cb->first, ca->second - cb->second);
    const double g = ctx.guard_at(t.subject) + ctx.guard_at(t.target);
    const double eff = ctx.budget - g;
    std::string note;
    if (g != 0.0) {
        note = "incl L4 guard " + format_g(g) + "mm";
    }
    return EvalTermOut{d, legalize_bound_precision4dp(eff, ctx.counts),
                       legalize_margin_precision4dp(eff - d, ctx.counts), d <= eff, note};
}

EvalTermOut eval_near_term(const EvalContext& ctx, const EvalTermIn& t) {
    const auto ba = ctx.bbox_of(t.subject);
    const auto bb = ctx.bbox_of(t.target);
    const double bound = t.bound_set ? t.bound : 0.0;
    if (!ba.has_value() || !bb.has_value()) {
        return EvalTermOut{std::numeric_limits<double>::infinity(), bound,
                           -std::numeric_limits<double>::infinity(),
                           t.kind == "near_intent", "UNRESOLVED"};
    }
    const double g = bbox_gap(*ba, *bb);
    if (t.kind == "near_intent") {
        return EvalTermOut{g, 0.0, 0.0, true, "advisory"};
    }
    return EvalTermOut{g, bound, legalize_margin_precision4dp(bound - g, ctx.counts),
                       g <= bound, ""};
}

EvalTermOut eval_far_min(const EvalContext& ctx, const EvalTermIn& t) {
    const auto ca = ctx.centroid_of(t.subject);
    const auto cb = ctx.centroid_of(t.target);
    const double guard = std::max(ctx.guard_at(t.subject),
                                  ctx.guard_at(t.target));
    const double bound = (t.bound_set ? t.bound : 0.0) + guard;
    if (!ca.has_value() || !cb.has_value()) {
        return EvalTermOut{std::numeric_limits<double>::infinity(), bound,
                           -std::numeric_limits<double>::infinity(), false,
                           "UNRESOLVED"};
    }
    const double d = accurate_hypot2(ca->first - cb->first, ca->second - cb->second);
    std::string note;
    if (guard != 0.0) {
        note = "incl FAR_L4_GUARD " + format_g(guard) + "mm";
    }
    return EvalTermOut{d, bound, legalize_margin_precision4dp(d - bound, ctx.counts),
                       d >= bound, note};
}

EvalTermOut eval_facing(const EvalContext& ctx, const EvalTermIn& t) {
    const auto czone = ctx.centroid_of(t.subject);
    std::optional<std::pair<double, double>> cout;
    const auto pose_it = ctx.pose_of.find(t.subject);
    const auto met_it = ctx.metric_of.find(t.subject);
    if (pose_it != ctx.pose_of.end() && met_it != ctx.metric_of.end()) {
        cout = predicted_centroid(
            pose_it->second.first, pose_it->second.second, ctx.origin_x,
            ctx.origin_y, met_it->second->offsets, &t.out_refs, ctx.counts);
    }
    const auto cdown = ctx.centroid_of(t.target);
    if (!czone.has_value() || !cout.has_value() || !cdown.has_value()) {
        return EvalTermOut{180.0, 90.0, -90.0, false, "UNRESOLVED"};
    }
    const auto face = accurate_facing_dot(czone->first, czone->second,
                                          cout->first, cout->second,
                                          cdown->first, cdown->second);
    const std::string dot_note = "dot=" + format_dot(face.first);
    if (ctx.guard_at(t.subject) != 0.0 || ctx.guard_at(t.target) != 0.0) {
        return EvalTermOut{
            face.second, 90.0, legalize_margin_precision4dp(90.0 - face.second, ctx.counts), true,
            dot_note + " L4-guarded participant - gate-arbitrated"};
    }
    return EvalTermOut{
        face.second, 90.0, legalize_margin_precision4dp(90.0 - face.second, ctx.counts),
        face.first > 0.0, dot_note};
}

}

std::vector<EvalTermOut> evaluate_terms(
    double board_w, double board_h, const std::optional<Box4>& som_core,
    const std::vector<std::pair<std::string, std::pair<double, double>>>&
        poses,
    const std::vector<EvalMetric>& metrics, const std::vector<EvalTermIn>& terms,
    const std::vector<std::pair<std::string, double>>& far_guard,
    const std::vector<std::pair<std::string, Box4>>& module_rects,
    double origin_x, double origin_y, QuantizationCounts* counts) {
    EvalContext ctx{som_core, origin_x, origin_y, flow_budget(board_w, board_h, som_core),
                    counts, {}, {}, {}, {}};
    for (const auto& p : poses) {
        ctx.pose_of[p.first] = p.second;
    }
    for (const auto& m : metrics) {
        ctx.metric_of[m.name] = &m;
    }
    for (const auto& g : far_guard) {
        ctx.guard_of[g.first] = g.second;
    }
    for (const auto& j : module_rects) {
        ctx.jack_of[j.first] = j.second;
    }
    std::vector<EvalTermOut> out;
    out.reserve(terms.size());
    for (const EvalTermIn& t : terms) {
        if (t.kind == "flow_hop") {
            out.push_back(eval_flow_hop(ctx, t));
        } else if (t.kind == "near_max" || t.kind == "near_intent") {
            out.push_back(eval_near_term(ctx, t));
        } else if (t.kind == "far_min") {
            out.push_back(eval_far_min(ctx, t));
        } else if (t.kind == "facing") {
            out.push_back(eval_facing(ctx, t));
        } else {
            throw std::runtime_error("evaluate_terms: unknown term kind "
                                     + t.kind);
        }
    }
    return out;
}

}
