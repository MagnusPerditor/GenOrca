#include "GenOrcaRegions.hpp"

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Emboss.hpp"
#include "libslic3r/MeshBoolean.hpp"

#include <boost/log/trivial.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <memory>
#include <stdexcept>

namespace Slic3r::GUI::genorca {

namespace {

constexpr float  UP_FLAT     = 0.95f; // a face this close to straight up is part of a flat top
constexpr float  UP_SLOPE    = 0.30f; // up to here a face still counts as an upper (sloped or curved) surface
constexpr float  SMOOTH_DOT  = 0.866f; // neighbouring sloped faces within 30° belong together
constexpr double SAME_HEIGHT = 0.02;  // flat faces this close in height are one level, mm

coord_t to_scaled(double mm) { return coord_t(std::llround(mm / SCALING_FACTOR)); }

Point project(const Vec3f& v) { return Point(to_scaled(v.x()), to_scaled(v.y())); }

// The footprint of a set of faces, seen from above.
ExPolygons footprint_of(const indexed_triangle_set& its, const std::vector<int>& faces)
{
    Polygons polys;
    polys.reserve(faces.size());
    for (int f : faces) {
        const Vec3i32& t = its.indices[f];
        Polygon        p({project(its.vertices[t[0]]), project(its.vertices[t[1]]), project(its.vertices[t[2]])});
        const double   a = p.area();
        if (std::abs(a) < 1.) // degenerate seen from above (a wall)
            continue;
        if (a < 0)
            p.reverse();
        polys.emplace_back(std::move(p));
    }
    return union_ex(polys);
}

ExPolygons footprint_of(const indexed_triangle_set& its)
{
    std::vector<int> all(its.indices.size());
    for (size_t i = 0; i < all.size(); ++i)
        all[i] = int(i);
    return footprint_of(its, all);
}

void measure(Region& r)
{
    double a = 0, cx = 0, cy = 0;
    for (const ExPolygon& ex : r.footprint) {
        const double ea = ex.area();
        const Point  c  = ex.contour.centroid();
        a += ea;
        cx += ea * double(c.x());
        cy += ea * double(c.y());
    }
    r.area = a * SCALING_FACTOR * SCALING_FACTOR;
    if (a > 0)
        r.centroid = Vec2d(cx / a * SCALING_FACTOR, cy / a * SCALING_FACTOR);
}

std::string fmt(const char* f, double a, double b = 0, double c = 0)
{
    char buf[160];
    std::snprintf(buf, sizeof(buf), f, a, b, c);
    return buf;
}

// A solid: the footprint extruded from z0 up to z1.
TriangleMesh extrude(const ExPolygons& footprint, double z0, double z1)
{
    Emboss::ProjectScale projection(std::make_unique<Emboss::ProjectZ>((z1 - z0) / SCALING_FACTOR), SCALING_FACTOR);
    indexed_triangle_set its = Emboss::polygons2model(footprint, projection);
    for (Vec3f& v : its.vertices)
        v.z() += float(z0);
    if (its_volume(its) < 0)
        its_flip_triangles(its);
    return TriangleMesh(std::move(its));
}

// Cut `tool` out of `rest` and return the piece inside it. CGAL first; where it gives up (it uses inexact
// constructions, which trip over faces that nearly coincide), mcut, as Orca's own Mesh boolean tool does.
TriangleMesh cut_out(TriangleMesh& rest, const TriangleMesh& tool)
{
    try {
        TriangleMesh inside = rest;
        TriangleMesh outside = rest;
        MeshBoolean::cgal::intersect(inside, tool);
        MeshBoolean::cgal::minus(outside, tool);
        rest = std::move(outside);
        return inside;
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(info) << "GenOrca: CGAL could not cut a region (" << ex.what() << "), trying mcut";
    }
    auto merged = [](std::vector<TriangleMesh>& meshes) {
        indexed_triangle_set its;
        for (const TriangleMesh& m : meshes)
            its_merge(its, m.its);
        return TriangleMesh(std::move(its));
    };
    std::vector<TriangleMesh> inside, outside;
    MeshBoolean::mcut::make_boolean(rest, tool, inside, "INTERSECTION");
    MeshBoolean::mcut::make_boolean(rest, tool, outside, "A_NOT_B");
    if (inside.empty() && outside.empty())
        throw std::runtime_error("mesh boolean failed");
    rest = merged(outside);
    return merged(inside);
}

} // namespace

std::vector<Region> find_regions(const indexed_triangle_set& its, const RegionOptions& options)
{
    std::vector<Region> out;
    if (its.indices.empty())
        return out;

    float zmin = std::numeric_limits<float>::max(), zmax = std::numeric_limits<float>::lowest();
    for (const Vec3f& v : its.vertices) {
        zmin = std::min(zmin, v.z());
        zmax = std::max(zmax, v.z());
    }
    const std::vector<Vec3f>   normals   = its_face_normals(its);
    const std::vector<Vec3i32> neighbors = its_face_neighbors(its);
    auto face_z = [&](int f) {
        const Vec3i32& t = its.indices[f];
        return (its.vertices[t[0]].z() + its.vertices[t[1]].z() + its.vertices[t[2]].z()) / 3.f;
    };

    // Flat tops: up-facing faces connected at one height. Sloped tops: upper faces joined by gentle bends.
    std::vector<char> seen(its.indices.size(), 0);
    for (int seed = 0; seed < int(its.indices.size()); ++seed) {
        const float nz = normals[seed].z();
        if (seen[seed] || nz <= UP_SLOPE)
            continue;
        const bool       flat = nz > UP_FLAT;
        const float      z0   = face_z(seed);
        std::vector<int> group;
        std::deque<int>  queue{seed};
        seen[seed] = 1;
        while (!queue.empty()) {
            const int f = queue.front();
            queue.pop_front();
            group.push_back(f);
            for (int k = 0; k < 3; ++k) {
                const int n = neighbors[f][k];
                if (n < 0 || seen[n])
                    continue;
                const float nnz = normals[n].z();
                const bool  ok  = flat ? (nnz > UP_FLAT && std::abs(face_z(n) - z0) < SAME_HEIGHT)
                                       : (nnz > UP_SLOPE && nnz <= UP_FLAT && normals[n].dot(normals[f]) > SMOOTH_DOT);
                if (ok) {
                    seen[n] = 1;
                    queue.push_back(n);
                }
            }
        }
        Region r;
        r.kind      = flat ? Region::Kind::Top : Region::Kind::Slope;
        r.footprint = footprint_of(its, group);
        measure(r);
        if (r.area < options.min_area)
            continue;
        float lo = std::numeric_limits<float>::max(), hi = std::numeric_limits<float>::lowest();
        for (int f : group)
            for (int k = 0; k < 3; ++k) {
                lo = std::min(lo, its.vertices[its.indices[f][k]].z());
                hi = std::max(hi, its.vertices[its.indices[f][k]].z());
            }
        r.z_top    = hi;
        r.z_bottom = flat ? hi : lo;
        r.label    = flat ? fmt("Flat top at %.2f mm (%.0f mm\xC2\xB2)", r.z_top, r.area)
                          : fmt("Sloped top, %.2f to %.2f mm (%.0f mm\xC2\xB2)", r.z_bottom, r.z_top, r.area);
        out.emplace_back(std::move(r));
    }
    // Highest first: that is the order they win in, and usually what you colour first.
    std::stable_sort(out.begin(), out.end(), [](const Region& a, const Region& b) {
        return a.z_top != b.z_top ? a.z_top > b.z_top : a.area > b.area;
    });

    // Separate bodies.
    std::vector<indexed_triangle_set> bodies = its_split(its);
    if (bodies.size() > 1)
        for (size_t i = 0; i < bodies.size(); ++i) {
            Region r;
            r.kind      = Region::Kind::Body;
            r.footprint = footprint_of(bodies[i]);
            measure(r);
            float lo = std::numeric_limits<float>::max(), hi = std::numeric_limits<float>::lowest();
            for (const Vec3f& v : bodies[i].vertices) {
                lo = std::min(lo, v.z());
                hi = std::max(hi, v.z());
            }
            r.z_top    = hi;
            r.z_bottom = lo;
            r.label    = fmt("Separate body %.0f (%.2f to %.2f mm)", double(i + 1), lo, hi);
            r.body     = std::move(bodies[i]);
            out.emplace_back(std::move(r));
        }

    // Height bands.
    std::vector<double> cuts;
    for (double c : options.band_cuts)
        if (c > zmin + 0.01 && c < zmax - 0.01)
            cuts.push_back(c);
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    if (!cuts.empty()) {
        BoundingBox bb;
        for (const Vec3f& v : its.vertices)
            bb.merge(project(v));
        bb.offset(to_scaled(1.));
        std::vector<double> edges{zmin};
        edges.insert(edges.end(), cuts.begin(), cuts.end());
        edges.push_back(zmax);
        for (size_t i = 0; i + 1 < edges.size(); ++i) {
            Region r;
            r.kind = Region::Kind::Band;
            r.footprint.emplace_back(ExPolygon(Polygon({bb.min, Point(bb.max.x(), bb.min.y()), bb.max, Point(bb.min.x(), bb.max.y())})));
            measure(r);
            r.z_bottom = edges[i];
            r.z_top    = edges[i + 1];
            r.label    = fmt("Height band %.2f to %.2f mm", r.z_bottom, r.z_top);
            out.emplace_back(std::move(r));
        }
    }

    for (size_t i = 0; i < out.size(); ++i)
        out[i].id = int(i + 1);
    return out;
}

std::vector<ColoredPart> make_parts(const indexed_triangle_set&      its,
                                    const std::vector<Region>&       regions,
                                    const std::vector<RegionChoice>& choices,
                                    TriangleMesh&                    rest)
{
    float zmin = std::numeric_limits<float>::max(), zmax = std::numeric_limits<float>::lowest();
    for (const Vec3f& v : its.vertices) {
        zmin = std::min(zmin, v.z());
        zmax = std::max(zmax, v.z());
    }

    // Bodies first, then surfaces from the highest down, then bands, so higher regions win overlaps.
    struct Job { const Region* region; const RegionChoice* choice; int order; };
    std::vector<Job> jobs;
    for (const RegionChoice& c : choices) {
        if (c.filament <= 0)
            continue;
        auto it = std::find_if(regions.begin(), regions.end(), [&](const Region& r) { return r.id == c.region; });
        if (it == regions.end())
            continue;
        const int order = it->kind == Region::Kind::Body ? 0 : it->kind == Region::Kind::Band ? 2 : 1;
        jobs.push_back({&*it, &c, order});
    }
    std::stable_sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) {
        return a.order != b.order ? a.order < b.order : a.region->z_top > b.region->z_top;
    });

    std::vector<ColoredPart> parts;
    // Separate bodies need no cutting: a chosen body becomes a part as it is, the others stay together.
    bool any_body = false;
    for (const Job& job : jobs)
        any_body |= job.region->kind == Region::Kind::Body;
    if (any_body) {
        indexed_triangle_set kept;
        for (const Region& r : regions) {
            if (r.kind != Region::Kind::Body)
                continue;
            auto job = std::find_if(jobs.begin(), jobs.end(), [&](const Job& j) { return j.region == &r; });
            if (job != jobs.end())
                parts.push_back({r.label, job->choice->filament, TriangleMesh(r.body)});
            else
                its_merge(kept, r.body);
        }
        rest = TriangleMesh(std::move(kept));
    } else
        rest = TriangleMesh(its);

    // Cutting shapes stay clear of the model's own faces (a hair outside a region's walls, beyond the bottom and the
    // top), so the boolean never meets faces lying exactly on each other.
    const double clear = 0.02;
    try {
        for (const Job& job : jobs) {
            const Region& r = *job.region;
            if (r.kind == Region::Kind::Body)
                continue;
            if (rest.empty())
                break;
            TriangleMesh tool;
            if (r.kind == Region::Kind::Band) {
                const double z0 = r.z_bottom <= zmin + 1e-3 ? double(zmin) - 1. : r.z_bottom;
                const double z1 = r.z_top >= zmax - 1e-3 ? double(zmax) + 1. : r.z_top;
                tool            = extrude(r.footprint, z0, z1);
            } else {
                // Straight down through the model, or a set depth below the region's own surface.
                const double z0 = job.choice->depth > 0 ? r.z_bottom - job.choice->depth : double(zmin) - 1.;
                tool            = extrude(offset_ex(r.footprint, float(clear / SCALING_FACTOR)), z0, r.z_top + 0.05);
            }
            if (tool.empty())
                continue;
            TriangleMesh part = cut_out(rest, tool);
            if (part.empty() || part.its.indices.size() < 4)
                continue;
            parts.push_back({r.label, job.choice->filament, std::move(part)});
        }
    } catch (const std::exception& ex) {
        throw std::runtime_error(std::string("The model could not be cut into parts (it may not be closed, or it intersects "
                                             "itself; try Fix model first). ") + ex.what());
    }
    return parts;
}

} // namespace Slic3r::GUI::genorca
