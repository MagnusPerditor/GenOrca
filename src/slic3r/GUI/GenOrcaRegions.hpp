#pragma once

#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <string>
#include <vector>

namespace Slic3r::GUI::genorca {

// GenOrca "Color by region": regions found from a model's shape, which can be turned into solid parts.
//
// Orca's colour painting marks surface triangles only; while slicing the colour reaches inward just a short
// way, so a raised area painted on top (a bow on a plaque, a letter on a sign) is coloured only near the
// surface. Here a region becomes a real part: its footprint is extruded straight down through the model
// (or to a chosen depth below its top) and cut out of the mesh, so the colour goes all the way through.
//
// All coordinates are world millimetres with Z up (the mesh is passed already placed on the bed).
struct Region
{
    enum class Kind { Top, Slope, Body, Band };

    int         id{0};
    Kind        kind{Kind::Top};
    std::string label;
    ExPolygons  footprint;      // seen from above, scaled coordinates
    double      z_top{0};       // top of the region
    double      z_bottom{0};    // lowest point of the region's own surface (Top: same as z_top)
    double      area{0};        // footprint area, mm²
    Vec2d       centroid{0, 0}; // footprint centre, mm
    indexed_triangle_set body;  // Kind::Body only: the separate body itself
};

struct RegionOptions
{
    std::vector<double> band_cuts;   // heights to split the model into bands at (none: no bands)
    double              min_area{1}; // smaller areas are left out, mm²
};

std::vector<Region> find_regions(const indexed_triangle_set& mesh, const RegionOptions& options);

struct RegionChoice
{
    int    region{0};   // Region::id
    int    filament{0}; // 1-based; 0 keeps the base filament (the region is not cut out)
    double depth{0};    // 0: all the way down; otherwise how far below the region's surface the colour goes, mm
};

struct ColoredPart
{
    std::string  name;
    int          filament{1};
    TriangleMesh mesh;
};

// Cuts the chosen regions out of the mesh. Higher regions win where they overlap. Returns the parts, and
// in `rest` what is left for the base filament (empty when nothing is left). Throws std::runtime_error with a
// message for the user when the mesh cannot be cut (it is not closed, or it intersects itself).
std::vector<ColoredPart> make_parts(const indexed_triangle_set&      mesh,
                                    const std::vector<Region>&       regions,
                                    const std::vector<RegionChoice>& choices,
                                    TriangleMesh&                    rest);

} // namespace Slic3r::GUI::genorca
