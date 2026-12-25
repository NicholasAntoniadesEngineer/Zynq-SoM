#pragma once

#include "pcb_placement_internal.hpp"
#include "schgen/layout_adapter.hpp"
#include "schgen/pcb_emit.hpp"
#include "schgen/thermal_via_planning.hpp"
#include "schgen/pcb_placement_gates.hpp"
#include "contract_rigid_groups_internal.hpp"

#include <iomanip>
#include <sstream>

namespace schgen::pcb_placement::moves_detail {

using quantization_policy::kPageOriginMm;
using SubjectMap = std::map<std::string, std::pair<std::string, Box4>>;
using EvictRows = std::vector<OwnedCapPlacement>;
using EvictIndex = std::map<std::string, std::size_t>;
enum class MovementFrame { CorridorAllocation, FinalFrameNonregression };

bool hit(Box4 b, const std::vector<Box4>& boxes);
Box4 emitted_escape_corridor(const Placer& placer, const std::string& ref);
Box4 daughter_stitch_channel(const Placer& placer, const std::string& ref);
std::optional<Box4> daughter_pad_hit_union(const PcbCheckInput& check, std::size_t idx,
                                           const std::vector<Box4>& channels);
std::set<std::string> independently_locked_owned_members(const Placer& placer);
PcbCheckInput refit_fanout_geometry(const Placer& placer, const PcbStageRefitPoses* trial,
                                    bool count_quantization = true);
bool refit_preserves_fanout(const PcbCheckInput& incumbent, const PcbCheckInput& trial);
EvictIndex evict_index(const PcbCheckInput& input);
Box4 evict_box(const PcbCheckInput& input, std::size_t i);
double evict_gap(const PcbCheckInput& input, const EvictIndex& index, const OwnedCapPlacement& row);
bool refit_preserves_clearance(const PcbCheckInput& before, const PcbCheckInput& after,
                               double clearance);
bool evict_movable(const Placer& p, const std::string& r,
                   bool checked_contract_group = false, bool daughter_uncontracted = false);
bool evict_allocated(const Placer& p, const std::string& ref, Box4 b);
bool evict_legal(const Placer& p, const PcbCheckInput& before, const PcbCheckInput& after,
                 const std::set<std::string>& members, const EvictRows& rows,
                 const std::vector<Box4>& corridors, bool rigid, std::string* reason = nullptr,
                 MovementFrame frame = MovementFrame::CorridorAllocation,
                 bool checked_contract_group = false);
bool evict_bottom_shadow(const Placer& p, const std::string& ref);

std::set<std::string> thermal_contact_group(const Placer& p, const PcbCheckInput& before,
                                            const std::string& ref, double dx, double dy,
                                            const std::set<std::string>& locked);
void compact_recover_thermal(Placer& p);
void compact_evict(Placer& p);
void legacy_evict(Placer& p);
void run_refit(Placer& p, ExecutionFailureReceipt* failure);

}
