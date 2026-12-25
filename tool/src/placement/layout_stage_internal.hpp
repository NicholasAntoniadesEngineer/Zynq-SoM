#pragma once

#include "schgen/layout_stage.hpp"

#include "schgen/placement_integrity.hpp"
#include "schgen/layout_json.hpp"
#include "schgen/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <future>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>

namespace schgen::layout {

std::vector<RepairRow> seat_taps(Kernel& kernel, const SqueezeOptions& settings);

namespace stage_detail {

inline constexpr double percent = 100;
inline constexpr std::size_t straggler_rows = 12;
inline constexpr std::size_t stuck_rows = 4;

using ViolationKey = std::tuple<int, std::size_t, std::size_t>;

ViolationKey violation_key(const Violation& violation);
std::set<ViolationKey> violation_keys(const std::vector<Violation>& violations);
std::size_t breach_count(const Kernel& kernel, Breach kind);
bool adds_breach(const std::vector<Violation>& before, const std::vector<Violation>& after);
std::string added_breach(const Kernel& kernel, const std::vector<Violation>& before, const std::vector<Violation>& after);
std::string format_breach_tag(const Problem& problem, const Violation& violation, char sep = ':');

std::vector<Box> ordered(std::vector<Box> boxes);
std::size_t count_rear_parts(const Placement& placement);
bool can_flip_to_face(const Problem& problem, const Part& item, Face target);
bool is_movable_non_edge(const Part& item, bool reject_corner = false);
std::vector<std::pair<std::size_t, std::size_t>> path_face_pairs(const Problem& problem);
std::size_t unmet_count(const Kernel& kernel);
std::vector<std::size_t> tied_parts(const Problem& problem, std::size_t lead, std::size_t rival, bool skip_fixed, bool skip_connector);
bool shift_part_set(Kernel& kernel, const std::vector<std::size_t>& set, Point by);
Nm board_diagonal_span(const Board& board);
void sync_relaxed_pad_gaps(const Kernel& kernel, Problem& problem);

std::string stranded_taps(const Kernel& kernel);
bool follow_taps(Kernel& kernel, const SqueezeOptions& settings, const std::vector<Violation>& known);
std::vector<std::pair<std::size_t, std::string>> ranked_tally(const std::map<std::string, std::size_t>& tally);
std::string refusals(const Kernel& kernel, std::size_t part, const std::vector<Point>& offsets);

bool run_repair_attempt(Kernel& kernel, RepairRow row, const std::function<std::size_t()>& metric,
                        const std::function<bool()>& step, std::vector<RepairRow>& rows,
                        const SqueezeOptions* tap_follow = nullptr,
                        const std::function<void(RepairRow&, bool)>& decorate = {});
bool repeat_widen_step(Kernel& kernel, const SqueezeOptions& settings, bool use_widen, bool fallback_open_side,
                       const std::function<bool()>& step);
bool try_rehome_or_widen_cluster(Kernel& kernel, const SqueezeOptions& settings, const std::string& rule_name,
                                 const std::string& subject, const std::string& mover_name,
                                 const std::vector<std::size_t>& unit, const std::function<std::size_t()>& metric,
                                 std::vector<RepairRow>& rows);
std::vector<std::size_t> collect_derived_holds_for_part(const Problem& problem, std::size_t part, bool path_allowed);
void relax_holds_to_span(Kernel& kernel, const std::vector<std::size_t>& indices, Nm span);
void tighten_relaxed_holds(const Problem& problem, Kernel& kernel, const std::vector<std::size_t>& indices,
                           Problem* update_problem = nullptr);

std::vector<RepairRow> repair_inherited(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters,
                                        std::size_t& inherited);
std::vector<RepairRow> legalise_rest(Kernel& kernel, const SqueezeOptions& settings);
std::vector<RepairRow> clear_plug_paths(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters);
void pull_distant_anchors(Kernel& kernel, const SqueezeOptions& settings);
std::pair<std::size_t, Nm> turn_about(Kernel& kernel, Nm pitch);

std::string convergence_text(const StageResult& result, std::size_t left);
std::string build_stage_report(const StageResult& result, const ModelBinding& binding, const Problem& held,
                               const Kernel& kernel, const SqueezeOptions& settings, const PcbModel& model,
                               const AdapterOptions& options);
std::string build_density_report(const StageResult& result, const Problem& held, const Kernel& kernel,
                                 const AdapterOptions& options);

}
}
