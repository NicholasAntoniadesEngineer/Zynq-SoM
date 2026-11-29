#pragma once

#include "schgen/schematic_route.hpp"
#include "schgen/execution_accounting.hpp"

#include <optional>
#include <set>
#include <stdexcept>

namespace schgen {

class SchematicPlaceError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class RailSeatError : public SchematicPlaceError {
public:
    using SchematicPlaceError::SchematicPlaceError;
};

inline constexpr int placement_attempts = 8;

struct SchematicSpacing {
    double port_run = 10.16;
    double label_tap_gap = 2.54;
    double hang_stub = 2.54;
    double stagger_extra = 1.27;
    double cap_pitch = 10.16;
    double cluster_dx = 38.10;
    double cluster_dy = 20.32;
    double flags_dy = 16.51;
    double flag_pitch = 10.16;
    bool compact = false;
    bool refine = false;
    SchematicSpacing expanded(QuantizationCounts* counts = nullptr) const;
};

// Same ordered primitive/plan records consumed by route_schematic; no parallel
// emitter or geometry model. Plan coordinates use Python round(value, 3).
struct SchematicPlacement : SchematicRoutePlacement {
    std::string paper = "A4";
    void plan(const std::string& net, const std::vector<RoutePoint>& points);
};

struct SchematicLabelRescue {
    std::vector<std::string> nets;
    std::string failure;
    bool used() const { return !nets.empty(); }
    std::string summary(const std::string& page) const;
};

struct SchematicPlacedPage {
    CircuitSheetIr circuit;
    SchematicPlacement placement;
    SchematicRoutedSheet routed;
    SheetGeometry geometry;
    SchematicLabelRescue rescue;
};

struct SchematicPages {
    std::vector<SchematicPlacedPage> pages;
    std::vector<std::set<std::string>> blobs;
    std::vector<std::vector<std::size_t>> page_blobs;
    bool paged() const { return pages.size() > 1; }
};

std::string schematic_page_name(const std::string& sheet, int page);
std::optional<std::string> schematic_page_owner(const std::string& page);

// Complete native topology placement, routing and pagination. Every path runs
// the ordinary completeness and visual gates; there is no interpreter fallback.
SchematicPlacement build_schematic_placement(const CircuitSheetIr& circuit,
    SymbolLibrary& library, const SchematicSpacing& spacing = {}, QuantizationCounts* counts = nullptr);
SchematicPlacedPage place_and_route_schematic(const CircuitSheetIr& circuit,
    SymbolLibrary& library, const SchematicSpacing& spacing = {}, int max_attempts = placement_attempts, QuantizationCounts* counts = nullptr);
SchematicPages place_schematic_pages(const CircuitSheetIr& circuit, SymbolLibrary& library,
    const SchematicSpacing& spacing = {}, int max_attempts = placement_attempts, QuantizationCounts* counts = nullptr);

}  // namespace schgen
