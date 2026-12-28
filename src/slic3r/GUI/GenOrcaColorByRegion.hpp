#pragma once

namespace Slic3r::GUI::genorca {

// GenOrca: opens "Color by region" for the selected object or part. The model is split into regions by its
// shape (flat tops at each height, sloped tops, separate bodies, optional height bands); each region can be
// given a filament, all the way through or only near its surface, and becomes a part of that filament.
// Optionally Claude suggests the filaments from a description in words.
void open_color_by_region();

} // namespace Slic3r::GUI::genorca
