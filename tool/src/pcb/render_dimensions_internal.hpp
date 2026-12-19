#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace schgen::render_dimensions_detail {

struct BoardEnvelope {
    double width_mm = 0;
    double depth_mm = 0;
    double thickness_mm = 1.6;
    double height_mm = 0;
};

struct PixelBounds {
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
    bool valid = false;
};

BoardEnvelope parse_board_envelope(const std::filesystem::path& pcb);
PixelBounds detect_render_bounds(const std::vector<unsigned char>& rgba, int w, int h);
double estimate_view_height_mm(const std::filesystem::path& png_path, double span_mm);
void annotate_3d_png(const std::filesystem::path& png_path, const std::string& view_name, const BoardEnvelope& env);

}
