#include "schgen/pcb_checks.hpp"
#include "schgen/sexpr.hpp"

#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace schgen;

std::size_t checks = 0;

void require(bool condition, const std::string& message) {
    ++checks;
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::string wrap_board(const std::string& body) {
    return "(kicad_pcb (version 20240108) (generator \"test\")\n"
           " (net 0 \"\")\n"
           " (net 1 \"GND\")\n"
           " (net 2 \"SIG_CLK\")\n"
           " (net 3 \"+3V3\")\n"
           " (gr_rect (start 0 0) (end 100 100) (stroke (width 0.1)) (layer \"Edge.Cuts\"))\n"
           + body + "\n)";
}

void dfm_mask_dam_and_vip_straddle() {
    const std::string clean_body =
        " (footprint \"Test:LargePad\" (at 20 20)\n"
        "  (property \"Reference\" \"U1\" (at 0 -4 0) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15))))\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 2.0 2.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\"))\n"
        "  (pad \"2\" smd rect (at 5 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\")))\n"
        " (via (at 20 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n"
        " (via (at 26.0 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 2))\n"
        " (via (at 26.5 21.0) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const auto clean_res = check_pcb_dfm(sexpr_loads(wrap_board(clean_body)));
    require(clean_res.ok, "clean VIP + spaced via board should pass: " + format_pcb_dfm_report(clean_res));
    require(clean_res.clean_vip_count == 1, "expected 1 clean VIP");
    require(clean_res.shallow_vip_count == 0, "expected 0 shallow VIPs");
    require(clean_res.pad_straddle_count == 0, "expected 0 pad straddles");
    require(clean_res.mask_dam_sliver_count == 0, "expected 0 mask dam slivers");

    const std::string sliver_body =
        " (footprint \"Test:Pad\" (at 20 20)\n"
        "  (property \"Reference\" \"U1\" (at 0 -4 0) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15))))\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.75 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const auto sliver_res = check_pcb_dfm(sexpr_loads(wrap_board(sliver_body)));
    require(!sliver_res.ok && sliver_res.mask_dam_sliver_count == 1,
            "via rim 0.05 mm outside same-net SMD pad edge must flag mask dam sliver");

    const std::string shallow_body =
        " (footprint \"Test:Pad\" (at 20 20)\n"
        "  (property \"Reference\" \"U1\" (at 0 -4 0) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15))))\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 0.44 0.44) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const auto shallow_res = check_pcb_dfm(sexpr_loads(wrap_board(shallow_body)));
    require(shallow_res.shallow_vip_count == 1 && shallow_res.pad_straddle_count == 0 && !shallow_res.warnings.empty(),
            "via with 0.02 mm inset inside SMD pad must classify as shallow VIP warning");

    const std::string straddle_body =
        " (footprint \"Test:Pad\" (at 20 20)\n"
        "  (property \"Reference\" \"U1\" (at 0 -4 0) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15))))\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.4 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const auto straddle_res = check_pcb_dfm(sexpr_loads(wrap_board(straddle_body)));
    require(!straddle_res.ok && straddle_res.pad_straddle_count == 1,
            "via disc overhanging SMD pad edge must fail as pad-straddle");
}

void dfm_acute_angle_and_micro_stub() {
    const std::string clean_route =
        " (footprint \"Test:P\" (at 10 10)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\"))\n"
        "  (pad \"2\" smd rect (at 10 5 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\")))\n"
        " (segment (start 10 10) (end 15 10) (width 0.2) (layer \"F.Cu\") (net 2))\n"
        " (segment (start 15 10) (end 20 15) (width 0.2) (layer \"F.Cu\") (net 2))\n";
    const auto clean_res = check_pcb_dfm(sexpr_loads(wrap_board(clean_route)));
    require(clean_res.ok && clean_res.acute_angle_count == 0 &&
            clean_res.zero_length_segment_count == 0 && clean_res.micro_stub_count == 0,
            "135-deg pad-to-pad route must pass copper audit: " + format_pcb_dfm_report(clean_res));

    const std::string bad_copper =
        " (footprint \"Test:P\" (at 10 10)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\"))\n"
        "  (pad \"2\" smd rect (at 2 3 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\"))\n"
        "  (pad \"3\" smd rect (at 20 20 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\")))\n"
        " (segment (start 10 10) (end 15 10) (width 0.2) (layer \"F.Cu\") (net 2))\n"
        " (segment (start 15 10) (end 12 13) (width 0.2) (layer \"F.Cu\") (net 2))\n"
        " (segment (start 40 40) (end 40 40) (width 0.2) (layer \"F.Cu\") (net 2))\n"
        " (segment (start 30 30) (end 31.0 30) (width 0.2) (layer \"F.Cu\") (net 2))\n";
    const auto bad_res = check_pcb_dfm(sexpr_loads(wrap_board(bad_copper)));
    require(!bad_res.ok, "acute corner, zero-length segment, and dangling stub must fail DFM audit");
    require(bad_res.acute_angle_count == 1, "expected 1 acute 45-deg corner");
    require(bad_res.zero_length_segment_count == 1, "expected 1 zero-length segment");
    require(bad_res.micro_stub_count == 1, "expected 1 dangling micro-stub");
}

void dfm_silk_over_via_and_hs_return_via() {
    const std::string bad_board =
        " (footprint \"Capacitor_SMD:C_0603\" (at 60 50)\n"
        "  (property \"Reference\" \"C1\" (at 0 -2 0) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15))))\n"
        "  (pad \"1\" smd rect (at -0.8 0 0) (size 0.8 0.8) (layers \"F.Cu\" \"F.Mask\") (net 3 \"+3V3\"))\n"
        "  (pad \"2\" smd rect (at 0.8 0 0) (size 0.8 0.8) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\"))\n"
        "  (fp_line (start -1.0 0) (end -0.5 0) (stroke (width 0.15)) (layer \"F.SilkS\")))\n"
        " (footprint \"Resistor_SMD:R_0603\" (at 60 48)\n"
        "  (property \"Reference\" \"R1\" (at 0 0 0) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15)))))\n"
        " (gr_text \"SILK_ON_VIA\" (at 50 50 0) (layer \"F.SilkS\") (effects (font (size 1 1) (thickness 0.15))))\n"
        " (via (at 50 50) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 2))\n"
        " (via (at 55 50) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n"
        " (via (at 80 80) (size 0.35) (drill 0.30) (layers \"F.Cu\" \"B.Cu\") (net 1))\n"
        " (via (at 80.40 80) (size 0.45) (drill 0.30) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const auto res = check_pcb_dfm(sexpr_loads(wrap_board(bad_board)));
    require(!res.ok, "board with silk-over-via, silk-over-pad, refdes overlap, and hole faults must fail");
    require(res.silk_over_via_count >= 1, "expected silk-over-via finding");
    require(res.silk_over_pad_count >= 1, "expected silk-over-pad finding");
    require(res.refdes_overlap_count >= 1, "expected refdes overlap finding");
    require(res.hs_return_via_far_count == 1, "expected HS signal layer-transition return-via distance warning");
    require(res.cap_gnd_via_far_count == 1, "expected decoupling cap GND return-via distance warning");
    require(res.annular_ring_fail_count >= 1, "expected annular ring failure");
    require(res.hole_to_hole_fail_count >= 1, "expected hole-to-hole spacing failure");
    const std::string report = format_pcb_dfm_report(res);
    require(report.find("MICROSCOPIC DFM AUDIT: FAIL") != std::string::npos, "report must include header");
    require(report.find("silk_over_via=") != std::string::npos, "report must include silk counters");
    require(report.find("hs_return_via_far=1") != std::string::npos, "report must include HS return-via counter");
}

void dfm_circle_pad_exact_sdf() {
    const std::string clean_body =
        " (footprint \"Test:TP\" (at 20 20)\n"
        "  (pad \"1\" smd circle (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.601041 20.601041) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n"
        " (footprint \"Test:TP\" (at 40 20)\n"
        "  (pad \"1\" smd circle (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 40 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const auto clean_res = check_pcb_dfm(sexpr_loads(wrap_board(clean_body)));
    require(clean_res.ok, "via 0.15 mm outside circular pad rim must pass: " + format_pcb_dfm_report(clean_res));
    require(clean_res.pad_straddle_count == 0, "diagonal via outside circle rim must not be an AABB straddle");
    require(clean_res.mask_dam_sliver_count == 0, "0.15 mm circular gap exceeds mask dam");
    require(clean_res.clean_vip_count == 1, "centred via in circular pad must be a clean VIP");

    const std::string straddle_body =
        " (footprint \"Test:TP\" (at 20 20)\n"
        "  (pad \"1\" smd circle (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.353553 20.353553) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const auto straddle_res = check_pcb_dfm(sexpr_loads(wrap_board(straddle_body)));
    require(!straddle_res.ok && straddle_res.pad_straddle_count == 1,
            "via centred on circular pad rim must fail as pad-straddle: " + format_pcb_dfm_report(straddle_res));
}

void dfm_custom_poly_pad_anchor() {
    const std::string poly_pad =
        "(options (clearance outline) (anchor rect)) "
        "(primitives (gr_poly (pts (xy -0.3 -1.0) (xy 0.3 -1.0) (xy 0.3 1.0) (xy -0.3 1.0)) (width 0) (fill yes)))";
    const std::string anchored_body =
        " (footprint \"Test:USBC\" (at 30 30)\n"
        "  (pad \"1\" smd custom (at 0 0 0) (size 0.4 0.4) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\") " + poly_pad + ")\n"
        "  (pad \"2\" smd rect (at 5 0.8 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\")))\n"
        " (segment (start 30 30.8) (end 35 30.8) (width 0.2) (layer \"F.Cu\") (net 2))\n"
        " (footprint \"Test:USBC\" (at 60 30 90)\n"
        "  (pad \"1\" smd custom (at 0 0 90) (size 0.4 0.4) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\") " + poly_pad + ")\n"
        "  (pad \"2\" smd rect (at -5 0.8 90) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\")))\n"
        " (segment (start 60.8 30) (end 60.8 35) (width 0.2) (layer \"F.Cu\") (net 2))\n";
    const auto anchored_res = check_pcb_dfm(sexpr_loads(wrap_board(anchored_body)));
    require(anchored_res.micro_stub_count == 0 && anchored_res.ok,
            "segment ending inside custom gr_poly pad must be pad-anchored: " + format_pcb_dfm_report(anchored_res));

    const std::string dangling_body =
        " (footprint \"Test:USBC\" (at 30 30)\n"
        "  (pad \"1\" smd custom (at 0 0 0) (size 0.4 0.4) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\") " + poly_pad + ")\n"
        "  (pad \"2\" smd rect (at 5 1.5 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\")))\n"
        " (segment (start 30 31.5) (end 35 31.5) (width 0.2) (layer \"F.Cu\") (net 2))\n";
    const auto dangling_res = check_pcb_dfm(sexpr_loads(wrap_board(dangling_body)));
    require(dangling_res.micro_stub_count == 1,
            "segment ending beyond custom gr_poly pad outline must stay a dangling stub");
}

void dfm_foreign_via_mask_web() {
    const std::string bad_body =
        " (footprint \"Test:Pad\" (at 20 20)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.78 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 3))\n"
        " (footprint \"Test:TP\" (at 40 40)\n"
        "  (pad \"1\" smd circle (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 40.551543 40.551543) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 3))\n";
    const auto bad_res = check_pcb_dfm(sexpr_loads(wrap_board(bad_body)));
    std::size_t foreign = 0;
    for (const std::string& e : bad_res.errors) {
        if (e.find("foreign mask dam sliver") != std::string::npos) ++foreign;
    }
    require(!bad_res.ok && foreign == 2 && bad_res.mask_dam_sliver_count == 2,
            "different-net vias 0.08 mm from GND rect and circle pads must flag foreign mask dam slivers: " +
                format_pcb_dfm_report(bad_res));

    const std::string ok_body =
        " (footprint \"Test:Pad\" (at 20 20)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.85 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 3))\n"
        " (footprint \"Test:TP\" (at 40 40)\n"
        "  (pad \"1\" smd circle (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 40.601041 40.601041) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 3))\n";
    const auto ok_res = check_pcb_dfm(sexpr_loads(wrap_board(ok_body)));
    require(ok_res.ok && ok_res.mask_dam_sliver_count == 0,
            "different-net vias 0.15 mm from foreign pads must pass: " + format_pcb_dfm_report(ok_res));
}

void dfm_roundrect_and_oval_sdf() {
    const std::string clean_body =
        " (footprint \"Test:RR\" (at 20 20)\n"
        "  (pad \"1\" smd roundrect (at 0 0 0) (size 1.0 1.0) (roundrect_rratio 0.25) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.674264 20.674264) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n"
        " (footprint \"Test:Oval\" (at 40 20)\n"
        "  (pad \"1\" smd oval (at 0 0 0) (size 2.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 41.101041 20.601041) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const auto clean_res = check_pcb_dfm(sexpr_loads(wrap_board(clean_body)));
    require(clean_res.ok && clean_res.mask_dam_sliver_count == 0 && clean_res.pad_straddle_count == 0,
            "vias 0.15 mm outside roundrect and oval corners must pass exact SDF: " + format_pcb_dfm_report(clean_res));

    const std::string rr_sliver_body =
        " (footprint \"Test:RR\" (at 20 20)\n"
        "  (pad \"1\" smd roundrect (at 0 0 0) (size 1.0 1.0) (roundrect_rratio 0.25) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.603553 20.603553) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const auto rr_sliver = check_pcb_dfm(sexpr_loads(wrap_board(rr_sliver_body)));
    require(!rr_sliver.ok && rr_sliver.mask_dam_sliver_count == 1,
            "via 0.05 mm outside roundrect corner arc must flag mask dam sliver: " + format_pcb_dfm_report(rr_sliver));

    const std::string oval_bad_body =
        " (footprint \"Test:Oval\" (at 40 20)\n"
        "  (pad \"1\" smd oval (at 0 0 0) (size 2.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 40.853553 20.353553) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n"
        " (footprint \"Test:OvalSeg\" (at 60 20)\n"
        "  (pad \"1\" smd oval (at 0 0 0) (size 2.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\"))\n"
        "  (pad \"2\" smd rect (at 5 0.48 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\")))\n"
        " (segment (start 60.98 20.48) (end 65 20.48) (width 0.2) (layer \"F.Cu\") (net 2))\n";
    const auto oval_bad = check_pcb_dfm(sexpr_loads(wrap_board(oval_bad_body)));
    require(!oval_bad.ok && oval_bad.pad_straddle_count == 1 && oval_bad.micro_stub_count == 1,
            "oval rim straddle and outside-corner segment endpoint must fail exact oval SDF: " + format_pcb_dfm_report(oval_bad));
}

void dfm_foreign_dam_tiers_and_tht() {
    const std::string sig_fail_body =
        " (footprint \"Test:Pad\" (at 20 20)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.809 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 2))\n";
    const auto sig_fail = check_pcb_dfm(sexpr_loads(wrap_board(sig_fail_body)));
    require(!sig_fail.ok && sig_fail.mask_dam_sliver_count == 1,
            "general foreign via 0.109 mm from GND pad must fail 0.12 mm foreign dam: " + format_pcb_dfm_report(sig_fail));

    const std::string sig_ok_body =
        " (footprint \"Test:Pad\" (at 20 20)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.83 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 2))\n";
    const auto sig_ok = check_pcb_dfm(sexpr_loads(wrap_board(sig_ok_body)));
    require(sig_ok.ok && sig_ok.mask_dam_sliver_count == 0,
            "general foreign via 0.130 mm from GND pad must pass 0.12 mm foreign dam: " + format_pcb_dfm_report(sig_ok));

    const std::string sig_overlap_body =
        " (footprint \"Test:Pad\" (at 20 20)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.69 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 2))\n";
    const auto sig_overlap = check_pcb_dfm(sexpr_loads(wrap_board(sig_overlap_body)));
    require(!sig_overlap.ok && sig_overlap.mask_dam_sliver_count == 1,
            "zero-gap or overlapping foreign via must fail without a positive-gap hole: " + format_pcb_dfm_report(sig_overlap));

    const std::string pwr_fail_body =
        " (footprint \"Test:Pad\" (at 20 20)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.83 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 3))\n";
    const auto pwr_fail = check_pcb_dfm(sexpr_loads(wrap_board(pwr_fail_body)));
    require(!pwr_fail.ok && pwr_fail.mask_dam_sliver_count == 1,
            "POWER foreign via 0.130 mm from GND pad must fail 0.15 mm power foreign dam: " + format_pcb_dfm_report(pwr_fail));

    const std::string pwr_ok_body =
        " (footprint \"Test:Pad\" (at 20 20)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1.0 1.0) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (via (at 20.86 20) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 3))\n";
    const auto pwr_ok = check_pcb_dfm(sexpr_loads(wrap_board(pwr_ok_body)));
    require(pwr_ok.ok && pwr_ok.mask_dam_sliver_count == 0,
            "POWER foreign via 0.160 mm from GND pad must pass 0.15 mm power foreign dam: " + format_pcb_dfm_report(pwr_ok));

    const std::string tht_fail_body =
        " (footprint \"Test:HDR\" (at 50 50)\n"
        "  (pad \"1\" thru_hole oval (at 0 0 0) (size 1.4 1.4) (drill 0.8) (layers \"*.Cu\" \"*.Mask\") (net 3 \"+3V3\")))\n"
        " (via (at 51.009 50) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 2))\n";
    const auto tht_fail = check_pcb_dfm(sexpr_loads(wrap_board(tht_fail_body)));
    require(!tht_fail.ok && tht_fail.mask_dam_sliver_count == 1,
            "foreign via 0.109 mm from POWER THT pad must fail once across outer layers: " + format_pcb_dfm_report(tht_fail));

    const std::string tht_ok =
        " (footprint \"Test:HDR\" (at 50 50)\n"
        "  (pad \"1\" thru_hole oval (at 0 0 0) (size 1.4 1.4) (drill 0.8) (layers \"*.Cu\" \"*.Mask\") (net 3 \"+3V3\")))\n"
        " (via (at 51.06 50) (size 0.4) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 2))\n";
    const auto tht_ok_res = check_pcb_dfm(sexpr_loads(wrap_board(tht_ok)));
    require(tht_ok_res.ok && tht_ok_res.mask_dam_sliver_count == 0,
            "foreign via 0.160 mm from POWER THT pad must pass: " + format_pcb_dfm_report(tht_ok_res));
}

void dfm_reference_plane_aware_return_via() {
    const std::string stackup_head =
        "(kicad_pcb (version 20240108) (generator \"test\")\n"
        " (layers\n"
        "  (0 \"F.Cu\" signal)\n"
        "  (1 \"In1.Cu\" power)\n"
        "  (2 \"In2.Cu\" signal)\n"
        "  (3 \"In3.Cu\" power)\n"
        "  (4 \"In4.Cu\" power)\n"
        "  (31 \"B.Cu\" signal)\n"
        "  (44 \"Edge.Cuts\" user))\n"
        " (net 0 \"\")\n"
        " (net 1 \"GND\")\n"
        " (net 2 \"SIG_A\")\n"
        " (net 3 \"+3V3\")\n"
        " (net 4 \"SIG_B\")\n"
        " (net 5 \"SIG_C\")\n"
        " (net 6 \"SIG_D\")\n"
        " (gr_rect (start 0 0) (end 100 100) (stroke (width 0.1)) (layer \"Edge.Cuts\"))\n"
        " (zone (net 1) (net_name \"GND\") (layer \"In1.Cu\") (polygon (pts (xy 1 1) (xy 99 1) (xy 99 99) (xy 1 99))))\n"
        " (zone (net 3) (net_name \"+3V3\") (layer \"In3.Cu\") (polygon (pts (xy 1 1) (xy 99 1) (xy 99 99) (xy 1 99))))\n"
        " (zone (net 1) (net_name \"GND\") (layer \"In4.Cu\") (polygon (pts (xy 1 1) (xy 99 1) (xy 99 99) (xy 1 99))))\n";

    const std::string same_plane_body =
        " (footprint \"Test:P\" (at 10 20)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_A\"))\n"
        "  (pad \"2\" smd rect (at 20 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_A\")))\n"
        " (segment (start 10 20) (end 20 20) (width 0.2) (layer \"F.Cu\") (net 2))\n"
        " (via (at 20 20) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 2))\n"
        " (segment (start 20 20) (end 30 20) (width 0.2) (layer \"In2.Cu\") (net 2))\n"
        " (via (at 30 20) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 2))\n"
        " (via (at 90 90) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const auto same_res = check_pcb_dfm(sexpr_loads(stackup_head + same_plane_body + "\n)"));
    require(same_res.ok && same_res.hs_return_via_far_count == 0,
            "F.Cu <-> In2.Cu sharing In1.Cu GND must not false-positive hs_return_via_far: " +
                format_pcb_dfm_report(same_res));

    const std::string mixed_planes_body = same_plane_body +
        " (footprint \"Test:Q\" (at 10 40)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1 1) (layers \"B.Cu\" \"B.Mask\") (net 4 \"SIG_B\"))\n"
        "  (pad \"2\" smd rect (at 20 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 4 \"SIG_B\")))\n"
        " (segment (start 10 40) (end 20 40) (width 0.2) (layer \"B.Cu\") (net 4))\n"
        " (via (at 20 40) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 4))\n"
        " (segment (start 20 40) (end 30 40) (width 0.2) (layer \"In2.Cu\") (net 4))\n"
        " (via (at 30 40) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 4))\n"
        " (footprint \"Test:R\" (at 10 60)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 5 \"SIG_C\"))\n"
        "  (pad \"2\" smd rect (at 20 0 0) (size 1 1) (layers \"B.Cu\" \"B.Mask\") (net 5 \"SIG_C\")))\n"
        " (segment (start 10 60) (end 20 60) (width 0.2) (layer \"F.Cu\") (net 5))\n"
        " (via (at 20 60) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 5))\n"
        " (segment (start 20 60) (end 30 60) (width 0.2) (layer \"B.Cu\") (net 5))\n"
        " (footprint \"Test:S\" (at 50 60)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1 1) (layers \"B.Cu\" \"B.Mask\") (net 6 \"SIG_D\"))\n"
        "  (pad \"2\" smd rect (at 20 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 6 \"SIG_D\")))\n"
        " (segment (start 50 60) (end 60 60) (width 0.2) (layer \"B.Cu\") (net 6))\n"
        " (via (at 60 60) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 6))\n"
        " (segment (start 60 60) (end 70 60) (width 0.2) (layer \"In2.Cu\") (net 6))\n"
        " (via (at 70 60) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 6))\n"
        " (via (at 60 61.0) (size 0.45) (drill 0.2) (layers \"F.Cu\" \"B.Cu\") (net 1))\n";
    const auto mixed_res = check_pcb_dfm(sexpr_loads(stackup_head + mixed_planes_body + "\n)"));
    require(mixed_res.ok, "real plane-jump return-via checks are warnings, not errors: " +
                              format_pcb_dfm_report(mixed_res));
    require(mixed_res.hs_return_via_far_count == 2,
            "expected exactly 2 far return-via warnings (B.Cu<->In2.Cu on SIG_B and F.Cu<->B.Cu on SIG_C; SIG_D has nearby GND via): " +
                format_pcb_dfm_report(mixed_res));
}

void dfm_mid_segment_tjunction_vs_dangling_stub() {
    const std::string valid_tjunc_body =
        " (footprint \"Test:Bus\" (at 10 10)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\"))\n"
        "  (pad \"2\" smd rect (at 0 4 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\"))\n"
        "  (pad \"3\" smd rect (at 8 2 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\")))\n"
        " (segment (start 10 10) (end 10 14) (width 0.2) (layer \"F.Cu\") (net 1))\n"
        " (segment (start 18 12) (end 10 12) (width 0.3) (layer \"F.Cu\") (net 1))\n"
        " (footprint \"Test:Diag\" (at 30 30)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\"))\n"
        "  (pad \"2\" smd rect (at 4 4 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\"))\n"
        "  (pad \"3\" smd rect (at 4 -0.32 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\")))\n"
        " (segment (start 30 30) (end 34 34) (width 0.2) (layer \"F.Cu\") (net 2))\n"
        " (segment (start 34 29.68) (end 31.842 31.838) (width 0.2) (layer \"F.Cu\") (net 2))\n";
    const auto clean_res = check_pcb_dfm(sexpr_loads(wrap_board(valid_tjunc_body)));
    require(clean_res.ok && clean_res.micro_stub_count == 0,
            "same-net same-layer mid-segment T-junctions within 0.005 mm must pass with 0 micro-stubs: " +
                format_pcb_dfm_report(clean_res));

    const std::string dangling_body =
        " (footprint \"Test:Bus\" (at 10 10)\n"
        "  (pad \"1\" smd rect (at 0 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\"))\n"
        "  (pad \"2\" smd rect (at 0 4 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\"))\n"
        "  (pad \"3\" smd rect (at 8 2 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") (net 1 \"GND\"))\n"
        "  (pad \"4\" smd rect (at 8 0 0) (size 1 1) (layers \"B.Cu\" \"B.Mask\") (net 1 \"GND\")))\n"
        " (segment (start 10 10) (end 10 14) (width 0.2) (layer \"F.Cu\") (net 1))\n"
        " (segment (start 18 12) (end 10.2 12) (width 0.3) (layer \"F.Cu\") (net 1))\n"
        " (segment (start 18 10) (end 10 11) (width 0.2) (layer \"B.Cu\") (net 1))\n"
        " (segment (start 40 40) (end 42 40) (width 0.2) (layer \"F.Cu\") (net 2))\n";
    const auto bad_res = check_pcb_dfm(sexpr_loads(wrap_board(dangling_body)));
    require(!bad_res.ok && bad_res.micro_stub_count == 2 + 2,
            "short-stop stub, wrong-layer T-overlap, and open-air stub must still fail as dangling micro-stubs: " +
                format_pcb_dfm_report(bad_res));
}

void dfm_rotated_oval_silk_over_pad() {
    const std::string clear_body =
        " (footprint \"Test:RotOval\" (at 30 30 45)\n"
        "  (pad \"1\" smd oval (at 0 0 45) (size 3.0 1.4) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\")))\n"
        " (gr_line (start 31.0 30.85) (end 31.3 30.85) (stroke (width 0.15)) (layer \"F.SilkS\"))\n"
        " (gr_line (start 30.85 30.85) (end 30.85 31.2) (stroke (width 0.15)) (layer \"F.SilkS\"))\n";
    const auto clear_res = check_pcb_dfm(sexpr_loads(wrap_board(clear_body)));
    require(clear_res.ok && clear_res.silk_over_pad_count == 0,
            "silk in rotated oval AABB corner but clear of oval + margin must pass: " +
                format_pcb_dfm_report(clear_res));

    const std::string hit_body =
        " (footprint \"Test:RotOval\" (at 30 30 45)\n"
        "  (pad \"1\" smd oval (at 0 0 45) (size 3.0 1.4) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\")))\n"
        " (gr_line (start 30.6 30.6) (end 30.6 31.0) (stroke (width 0.15)) (layer \"F.SilkS\"))\n";
    const auto hit_res = check_pcb_dfm(sexpr_loads(wrap_board(hit_body)));
    require(!hit_res.ok && hit_res.silk_over_pad_count == 1,
            "silk encroaching inside rotated oval + margin must fail silk_over_pad: " +
                format_pcb_dfm_report(hit_res));

    const std::string box_hit_body =
        " (footprint \"Test:RotOval\" (at 30 30 45)\n"
        "  (pad \"1\" smd oval (at 0 0 45) (size 3.0 1.4) (layers \"F.Cu\" \"F.Mask\") (net 2 \"SIG_CLK\")))\n"
        " (gr_rect (start 30.55 30.55) (end 30.75 30.75) (stroke (width 0.15)) (fill solid) (layer \"F.SilkS\"))\n";
    const auto box_hit_res = check_pcb_dfm(sexpr_loads(wrap_board(box_hit_body)));
    require(!box_hit_res.ok && box_hit_res.silk_over_pad_count == 1,
            "filled silk box encroaching inside rotated oval + margin must fail silk_over_pad: " +
                format_pcb_dfm_report(box_hit_res));
}

}

int main() {
    try {
        dfm_mask_dam_and_vip_straddle();
        dfm_acute_angle_and_micro_stub();
        dfm_silk_over_via_and_hs_return_via();
        dfm_circle_pad_exact_sdf();
        dfm_custom_poly_pad_anchor();
        dfm_foreign_via_mask_web();
        dfm_roundrect_and_oval_sdf();
        dfm_foreign_dam_tiers_and_tht();
        dfm_reference_plane_aware_return_via();
        dfm_mid_segment_tjunction_vs_dangling_stub();
        dfm_rotated_oval_silk_over_pad();
        std::cout << checks << " PCB microscopic DFM contracts PASS\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "PCB DFM contracts FAILED: " << e.what() << "\n";
        return 1;
    }
}
